// NDK: ALooper, AInputQueue/events, AAssetManager (APK-backed), AConfiguration, ASensor, ANativeWindow,
// AndroidBitmap.
#include "hle/android_ndk.h"

#include <cstdlib>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <unordered_map>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/apk.h"
#include "hle/jni.h"
#include "hle/vfs.h"
#include "platform/platform.h"

using namespace m72;

namespace {
// ---- looper state (one global lock; event generation counter wakes pollers) -------------------
std::mutex g_mu;
std::condition_variable g_cv;
std::uint64_t g_gen = 0;

struct FdReg { int ident; int events; gaddr callback, data; };
struct QueueReg { int ident; gaddr callback, data; };
struct Looper {
    gaddr ptr = 0;
    std::map<int, FdReg> fds;
    std::map<gaddr, QueueReg> queues;
};
std::unordered_map<std::uint32_t, Looper> g_loopers;      // by guest thread id
std::unordered_map<gaddr, Looper*> g_looper_by_ptr;

std::deque<ndk::InputEvent> g_input;
std::unordered_map<gaddr, ndk::InputEvent> g_dispatched;
gaddr g_queue_ptr = 0, g_window_ptr = 0;
int g_screen_w = 720, g_screen_h = 1280;
int g_design_w = 720, g_design_h = 1280;
}  // namespace

namespace m72::vfs {
void notify_loopers() {
    {
        std::lock_guard lk(g_mu);
        ++g_gen;
    }
    g_cv.notify_all();
}
}  // namespace m72::vfs

namespace m72::ndk {
gaddr input_queue_ptr() {
    if (!g_queue_ptr) g_queue_ptr = rt().mem.alloc_data(64);
    return g_queue_ptr;
}
gaddr native_window_ptr() {
    if (!g_window_ptr) g_window_ptr = rt().mem.alloc_data(64);
    return g_window_ptr;
}
void push_input(const InputEvent& e) {
    {
        std::lock_guard lk(g_mu);
        g_input.push_back(e);
        ++g_gen;
    }
    g_cv.notify_all();
}
void set_screen_size(int w, int h) { g_screen_w = w; g_screen_h = h; }
int screen_width() { return g_screen_w; }
int screen_height() { return g_screen_h; }
void set_design_size(int w, int h) { g_design_w = w; g_design_h = h; }
int design_width() { return g_design_w; }
int design_height() { return g_design_h; }
float screen_per_design() { return static_cast<float>(g_screen_h) / static_cast<float>(g_design_h); }
}  // namespace m72::ndk

// ------------------------------------------------------------------------------ ALooper
HLE_FN(ALooper_prepare) {
    std::lock_guard lk(g_mu);
    auto& lp = g_loopers[this_thread().tid];
    if (!lp.ptr) {
        lp.ptr = c.mem.alloc_data(64);
        g_looper_by_ptr[lp.ptr] = &lp;
    }
    c.ret(lp.ptr);
}
HLE_FN(ALooper_forThread) {
    std::lock_guard lk(g_mu);
    auto it = g_loopers.find(this_thread().tid);
    c.ret(it == g_loopers.end() ? 0 : it->second.ptr);
}
HLE_FN(ALooper_addFd) {
    std::lock_guard lk(g_mu);
    auto it = g_looper_by_ptr.find(c.x(0));
    if (it == g_looper_by_ptr.end()) return c.ret(static_cast<std::uint64_t>(-1));
    it->second->fds[c.i32(1)] = FdReg{c.i32(2), c.i32(3), c.x(4), c.x(5)};
    c.ret(1);
}
HLE_FN(ALooper_removeFd) {
    std::lock_guard lk(g_mu);
    auto it = g_looper_by_ptr.find(c.x(0));
    if (it != g_looper_by_ptr.end()) it->second->fds.erase(c.i32(1));
    c.ret(1);
}
HLE_FN(ALooper_wake) { vfs::notify_loopers(); }

static void looper_poll(CallCtx& c) {
    const int timeout = c.i32(0);
    const gaddr out_fd = c.x(1), out_events = c.x(2), out_data = c.x(3);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout > 0 ? timeout : 0);
    std::unique_lock lk(g_mu);
    auto lit = g_loopers.find(this_thread().tid);
    for (;;) {
        if (lit != g_loopers.end()) {
            for (auto& [fd, reg] : lit->second.fds) {
                auto f = std::dynamic_pointer_cast<vfs::PipeEnd>(vfs::fds().get(fd));
                if (f && f->readable()) {
                    if (out_fd) c.mem.w32(out_fd, static_cast<std::uint32_t>(fd));
                    if (out_events) c.mem.w32(out_events, 1);
                    if (out_data) c.mem.w64(out_data, reg.data);
                    return c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(reg.ident)));
                }
            }
            if (!g_input.empty())
                for (auto& [q, reg] : lit->second.queues) {
                    if (out_data) c.mem.w64(out_data, reg.data);
                    return c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(reg.ident)));
                }
        }
        if (timeout == 0) return c.ret(static_cast<std::uint64_t>(-3));   // ALOOPER_POLL_TIMEOUT
        const std::uint64_t gen = g_gen;
        if (timeout < 0) g_cv.wait(lk, [&] { return g_gen != gen; });
        else if (!g_cv.wait_until(lk, deadline, [&] { return g_gen != gen; }))
            return c.ret(static_cast<std::uint64_t>(-3));
        lit = g_loopers.find(this_thread().tid);
    }
}
HLE_FN(ALooper_pollAll) { looper_poll(c); }
HLE_FN(ALooper_pollOnce) { looper_poll(c); }

// ------------------------------------------------------------------------------ AInputQueue / events
HLE_FN(AInputQueue_attachLooper) {
    std::lock_guard lk(g_mu);
    auto it = g_looper_by_ptr.find(c.x(1));
    if (it != g_looper_by_ptr.end()) it->second->queues[c.x(0)] = QueueReg{c.i32(2), c.x(3), c.x(4)};
}
HLE_FN(AInputQueue_detachLooper) {
    std::lock_guard lk(g_mu);
    for (auto& [tid, lp] : g_loopers) lp.queues.erase(c.x(0));
}
HLE_FN(AInputQueue_getEvent) {
    std::lock_guard lk(g_mu);
    if (g_input.empty()) return c.ret(static_cast<std::uint64_t>(-1));
    const gaddr ev = c.mem.heap().alloc(32);
    g_dispatched[ev] = g_input.front();
    g_input.pop_front();
    c.mem.w64(c.x(1), ev);
    c.ret(0);
}
HLE_FN(AInputQueue_preDispatchEvent) { c.ret(0); }
HLE_FN(AInputQueue_finishEvent) {
    std::lock_guard lk(g_mu);
    g_dispatched.erase(c.x(1));
    c.mem.heap().free(c.x(1));
}
static ndk::InputEvent event_of(gaddr p) {
    std::lock_guard lk(g_mu);
    auto it = g_dispatched.find(p);
    return it == g_dispatched.end() ? ndk::InputEvent{} : it->second;
}
HLE_FN(AInputEvent_getType) { c.ret(static_cast<std::uint64_t>(event_of(c.x(0)).type)); }
HLE_FN(AKeyEvent_getKeyCode) { c.ret(static_cast<std::uint64_t>(event_of(c.x(0)).keycode)); }
HLE_FN(AKeyEvent_getFlags) { c.ret(0); }
HLE_FN(AKeyEvent_getRepeatCount) { c.ret(0); }
HLE_FN(AMotionEvent_getAction) { c.ret(static_cast<std::uint64_t>(event_of(c.x(0)).action)); }
HLE_FN(AMotionEvent_getPointerCount) { c.ret(1); }
HLE_FN(AMotionEvent_getPointerId) { c.ret(0); }
HLE_FN(AMotionEvent_getX) { c.ret_f(event_of(c.x(0)).x); }
HLE_FN(AMotionEvent_getY) { c.ret_f(event_of(c.x(0)).y); }

// ------------------------------------------------------------------------------ AAssetManager / AAsset
namespace {
struct AssetHandle { std::string name; };
std::mutex g_asset_mu;
std::unordered_map<gaddr, AssetHandle> g_asset_handles;
std::unordered_map<std::string, gaddr> g_asset_buffers;   // shared read-only buffer per asset
}  // namespace

HLE_FN(AAssetManager_fromJava) {
    static gaddr mgr = 0;
    if (!mgr) mgr = c.mem.alloc_data(16);
    c.ret(mgr);
}
HLE_FN(AAssetManager_open) {
    const std::string name(c.str(1));
    if (!apk::assets().find(name)) {
        LOG_T("AAssetManager_open(%s) -> not found", name.c_str());
        return c.ret(0);
    }
    const gaddr h = c.mem.heap().alloc(32);
    std::lock_guard lk(g_asset_mu);
    g_asset_handles[h] = AssetHandle{name};
    c.ret(h);
}
static const apk::Entry* asset_entry(gaddr h) {
    std::lock_guard lk(g_asset_mu);
    auto it = g_asset_handles.find(h);
    return it == g_asset_handles.end() ? nullptr : apk::assets().find(it->second.name);
}
HLE_FN(AAsset_getLength) {
    const auto* e = asset_entry(c.x(0));
    c.ret(e ? e->size : 0);
}
HLE_FN(AAsset_getLength64) {
    const auto* e = asset_entry(c.x(0));
    c.ret(e ? e->size : 0);
}
HLE_FN(AAsset_getBuffer) {
    std::string name;
    {
        std::lock_guard lk(g_asset_mu);
        auto it = g_asset_handles.find(c.x(0));
        if (it == g_asset_handles.end()) return c.ret(0);
        name = it->second.name;
        auto b = g_asset_buffers.find(name);
        if (b != g_asset_buffers.end()) return c.ret(b->second);
    }
    auto data = apk::assets().read(name);
    const gaddr buf = c.mem.mmap().alloc(data.size() + 1, kPage);
    c.mem.copy_in(buf, data.data(), data.size());
    std::lock_guard lk(g_asset_mu);
    g_asset_buffers[name] = buf;
    c.ret(buf);
}
HLE_FN(AAsset_close) {
    std::lock_guard lk(g_asset_mu);
    g_asset_handles.erase(c.x(0));
    c.mem.heap().free(c.x(0));
}
HLE_FN(AAsset_openFileDescriptor) {
    const auto* e = asset_entry(c.x(0));
    if (!e || !e->stored()) return c.ret(static_cast<std::uint64_t>(-1));
    // the APKs never change: every asset fd reads the one kept-open handle of its APK
    auto h = vfs::instance().keep_open(e->apk_path, true);
    if (!h) return c.ret(static_cast<std::uint64_t>(-1));
    auto hf = std::make_shared<vfs::SharedReadFile>();
    hf->h = std::move(h);
    hf->host_path = e->apk_path;
    c.mem.w64(c.x(1), e->data_offset);
    c.mem.w64(c.x(2), e->size);
    c.ret(static_cast<std::uint64_t>(vfs::fds().add(hf)));
}

// ------------------------------------------------------------------------------ AConfiguration, sensors, window
HLE_FN(AConfiguration_new) { c.ret(c.mem.heap().alloc(64)); }
HLE_FN(AConfiguration_delete) {}
HLE_FN(AConfiguration_fromAssetManager) {}
HLE_FN(AConfiguration_getLanguage) { std::memcpy(c.mem.ptr(c.x(1)), "ja", 2); }
HLE_FN(AConfiguration_getCountry) { std::memcpy(c.mem.ptr(c.x(1)), "JP", 2); }
HLE_FN(ASensorManager_getInstance) {
    static gaddr p = 0;
    if (!p) p = c.mem.alloc_data(16);
    c.ret(p);
}
HLE_FN(ASensorManager_getSensorList) {
    static gaddr list = 0;
    if (!list) list = c.mem.alloc_data(16);
    c.mem.w64(c.x(1), list);
    c.ret(0);   // no sensors on a PC
}
HLE_FN(ASensorManager_createEventQueue) { c.ret(c.mem.alloc_data(16)); }
HLE_FN(ASensorManager_getDefaultSensor) { c.ret(0); }
HLE_FN(ASensorEventQueue_getEvents) { c.ret(0); }
HLE_FN(ASensorEventQueue_enableSensor) { c.ret(0); }
HLE_FN(ASensorEventQueue_disableSensor) { c.ret(0); }
HLE_FN(ASensorEventQueue_setEventRate) { c.ret(0); }
HLE_FN(ASensor_getType) { c.ret(0); }
HLE_FN(ASensor_getName) {
    static gaddr s = 0;
    if (!s) s = c.mem.new_cstr("none");
    c.ret(s);
}
HLE_FN(ANativeWindow_setBuffersGeometry) {
    LOG_I("ANativeWindow_setBuffersGeometry(%d, %d, format %d)", c.i32(1), c.i32(2), c.i32(3));
    c.ret(0);
}

// ------------------------------------------------------------------------------ AndroidBitmap (jnigraphics)
static ndk::Bitmap* bitmap_of(std::uint64_t handle) {
    auto o = jni::Jni::get().deref(handle);
    return o ? static_cast<ndk::Bitmap*>(o->host.get()) : nullptr;
}
HLE_FN(AndroidBitmap_getInfo) {
    auto* b = bitmap_of(c.x(1));
    if (!b) return c.ret(static_cast<std::uint64_t>(-1));
    const std::uint32_t info[5] = {static_cast<std::uint32_t>(b->width), static_cast<std::uint32_t>(b->height),
                                   static_cast<std::uint32_t>(b->width * b->bpp), static_cast<std::uint32_t>(b->format), 0};
    c.mem.copy_in(c.x(2), info, sizeof info);
    c.ret(0);
}
HLE_FN(AndroidBitmap_lockPixels) {
    auto* b = bitmap_of(c.x(1));
    if (!b) return c.ret(static_cast<std::uint64_t>(-1));
    if (!b->locked) b->locked = c.mem.heap().alloc(b->pixels.empty() ? 4 : b->pixels.size());
    c.mem.copy_in(b->locked, b->pixels.data(), b->pixels.size());
    c.mem.w64(c.x(2), b->locked);
    c.ret(0);
}
// The pixel pointer is only valid while locked, so the guest copy goes back to the heap here. libgk's
// three callers (TextRenderer2::Char2Bitmap, TextRenderer::DrawLine x2) copy the pixels out between
// lock and unlock; keeping every copy filled the 2 GiB guest heap over a long session.
HLE_FN(AndroidBitmap_unlockPixels) {
    auto* b = bitmap_of(c.x(1));
    if (b && b->locked) {
        c.mem.copy_out(b->pixels.data(), b->locked, b->pixels.size());
        c.mem.heap().free(b->locked);
        b->locked = 0;
    }
    c.ret(0);
}
