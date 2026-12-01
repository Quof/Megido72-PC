#include "app/android_app.h"
#include "app/frame_rate.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <vector>

#include <thread>

#include "core/cpu.h"
#include "core/log.h"
#include "core/profiler.h"
#include "hle/android_ndk.h"
#include "hle/egl_gles.h"
#include "hle/jni.h"
#include "media/movie.h"
#include "platform/window.h"
#include "ui/settings_menu.h"
#include "ui/toast.h"

#include <SDL3/SDL_messagebox.h>
#include "ui/edit_box.h"

namespace m72::app {

namespace {
// ANativeActivityCallbacks slots
enum Cb { kOnStart = 0, kOnResume = 1, kOnWindowFocusChanged = 6, kOnNativeWindowCreated = 7, kOnInputQueueCreated = 11 };

gaddr build_activity(Runtime& r) {
    auto& mem = r.mem;
    auto& J = jni::Jni::get();
    const std::string pkg = "com.dena.a12021245";
    const gaddr callbacks = mem.alloc_data(16 * 8);
    const gaddr act = mem.alloc_data(80);
    mem.w64(act + 0, callbacks);
    mem.w64(act + 8, J.vm());
    mem.w64(act + 16, J.env());
    mem.w64(act + 24, J.handle_of(J.activity));                                     // clazz
    mem.w64(act + 32, mem.new_cstr("/data/user/0/" + pkg + "/files"));              // internalDataPath
    mem.w64(act + 40, mem.new_cstr("/storage/emulated/0/Android/data/" + pkg + "/files"));
    mem.w32(act + 48, 28);                                                           // sdkVersion (Android 9)
    mem.w64(act + 56, 0);
    mem.w64(act + 64, mem.alloc_data(16));                                           // AAssetManager*
    mem.w64(act + 72, mem.new_cstr("/storage/emulated/0/Android/obb/" + pkg));
    return act;
}

void callback(Runtime& r, gaddr act, int slot, std::initializer_list<std::uint64_t> extra = {}) {
    const gaddr fn = r.mem.r64(r.mem.r64(act) + 8ull * static_cast<unsigned>(slot));
    if (!fn) return;
    if (extra.size() == 0) guest_call(fn, {act});
    else guest_call(fn, {act, *extra.begin()});
}

// Host-side coordinates are the game's design space (720x1280, or W x 1280 in widescreen: ndk's
// design size); the game's screen may be larger.
constexpr int kVirtualW = 720, kVirtualH = 1280;
std::atomic<bool> g_req_quit{false}, g_req_confirm{false}, g_req_minimize{false};

// "Quit the game?" like the phone's AppFinishDialog. True = quit.
bool confirm_quit() {
    const SDL_MessageBoxButtonData buttons[] = {
        {SDL_MESSAGEBOX_BUTTON_ESCAPEKEY_DEFAULT, 0, "\xE3\x82\xAD\xE3\x83\xA3\xE3\x83\xB3\xE3\x82\xBB\xE3\x83\xAB"},   // キャンセル
        {SDL_MESSAGEBOX_BUTTON_RETURNKEY_DEFAULT, 1, "\xE7\xB5\x82\xE4\xBA\x86\xE3\x81\x99\xE3\x82\x8B"},             // 終了する
    };
    SDL_MessageBoxData box{};
    box.flags = SDL_MESSAGEBOX_INFORMATION;
    box.title = "\xE3\x83\xA1\xE3\x82\xAE\xE3\x83\x89\xEF\xBC\x97\xEF\xBC\x92";                     // メギド７２
    box.message = "\xE3\x82\xB2\xE3\x83\xBC\xE3\x83\xA0\xE3\x82\x92\xE7\xB5\x82\xE4\xBA\x86\xE3\x81\x97\xE3\x81\xBE\xE3\x81\x99\xE3\x81\x8B\xEF\xBC\x9F";   // ゲームを終了しますか？
    box.numbuttons = 2;
    box.buttons = buttons;
    int id = 0;
    return SDL_ShowMessageBox(&box, &id) && id == 1;
}

void touch(int action, float x, float y) {
    const float k = ndk::screen_per_design();
    ndk::push_input({2, action, x * k, y * k, 0});
}
void key(int keycode, bool down) { ndk::push_input({1, down ? 0 : 1, 0, 0, keycode}); }

// Screen shapes other than the phone's portrait 720x1280 (Graphics > Screen shape):
// Tablet (default): 3:4 (960x1280). The game has its own layout for tablets (menus and backgrounds as wide as
// the screen, uiutl.calcFitOffsetX).
// Widescreen (beta): a landscape screen of the window's shape. The game has its own layout for wide
// screens (uiutl.isFakeLandscape: its menus in the same 3:4 column as a tablet's, 3D cameras and the
// UI camera's width follow the screen's shape); the game patch fills in the rest.
// Design space: 1280 high, as wide as the shape. The render resolution keeps the pixel count of the
// portrait one at the same scale (3x: 3840x2160 at 16:9, 2494x3326 at 3:4), or matches the window.
void setup_screen(app::Screen shape, float render_scale) {
    float a = 3.0f / 4.0f;
    if (shape == app::Screen::Widescreen) {
        int pw = 0, ph = 0;
        window::drawable_size(&pw, &ph);
        a = std::clamp(ph > 0 ? static_cast<float>(pw) / static_cast<float>(ph) : 16.0f / 9.0f, 4.0f / 3.0f, 2.4f);
    }
    const int dw = static_cast<int>(std::lround(1280.0f * a)) & ~1, dh = 1280;
    ndk::set_design_size(dw, dh);
    window::set_game_size(dw, dh);
    int sw = 0, sh = 0;
    if (render_scale <= 0) {
        const window::Rect lr = window::letterbox_pixels();
        sh = std::max(360, static_cast<int>(lr.h)) & ~1;
        sw = static_cast<int>(std::lround(static_cast<float>(sh) * static_cast<float>(dw) / dh)) & ~1;
    } else {
        const float h = render_scale * std::sqrt(720.0f * 1280.0f / a);
        sh = static_cast<int>(h + 0.5f) & ~1;
        sw = static_cast<int>(std::lround(h * static_cast<float>(dw) / dh)) & ~1;
    }
    ndk::set_screen_size(sw, sh);
    if (shape == app::Screen::Widescreen) gles::set_void_fill(true);
    LOG_I("%s: design space %dx%d, render resolution %dx%d", shape == app::Screen::Widescreen ? "widescreen" : "tablet",
          dw, dh, sw, sh);
}
}  // namespace

bool open_window(const BootOptions& opt) {
    if (window::available()) return true;
    window::WindowOptions wo;
    wo.width = opt.display.window_w;
    wo.height = opt.display.window_h;
    wo.fullscreen = opt.display.fullscreen;
    wo.native_scale = opt.display.native_scale;
    wo.background = opt.background_window;
    // window title: メギド７２ (Megido 72)
    if (!window::create(kVirtualW, kVirtualH, "\xE3\x83\xA1\xE3\x82\xAE\xE3\x83\x89\xEF\xBC\x97\xEF\xBC\x92", wo)) {
        LOG_E("could not open the game window");
        return false;
    }
    ui::settings_menu::init(opt.settings_path, opt.display, opt.saved_display, opt.default_background);
    gles::set_background(ui::settings_menu::background_path(opt.display.background));
    return true;
}

int run(Runtime& r, const BootOptions& opt) {
    using clock = std::chrono::steady_clock;
    const auto t0 = clock::now();
    if (opt.window) {
        if (!open_window(opt)) return 1;
        ui::settings_menu::game_started();
        if (opt.display.screen != app::Screen::Phone) {
            setup_screen(opt.display.screen, opt.display.render_scale);
        } else if (opt.display.render_scale <= 0) {
            // "Match window": the game draws at exactly the size it is shown (1:1, sharpest text).
            const window::Rect lr = window::letterbox_pixels();
            ndk::set_screen_size(std::max(360, static_cast<int>(lr.w)), std::max(640, static_cast<int>(lr.h)));
            LOG_I("render resolution %dx%d (matches the window)", ndk::screen_width(), ndk::screen_height());
        }
        framerate::set_display_refresh(window::refresh_rate());
        gles::set_frame_pacer(framerate::pace);
    }
    framerate::set_target(opt.display.fps);
    gles::set_msaa(opt.window ? opt.display.msaa : 0);
    gles::set_game_resolution(ndk::screen_width(), ndk::screen_height(), ndk::design_width(), ndk::design_height());
    for (auto& [f, path] : opt.screenshots) gles::request_screenshot(f, path);

    const gaddr act = build_activity(r);
    const gaddr on_create = r.lib("libgk.so")->export_addr("ANativeActivity_onCreate");
    LOG_I("lifecycle: ANativeActivity_onCreate");
    guest_call(on_create, {act, 0, 0});
    if (r.fatal()) return 1;
    callback(r, act, kOnStart);
    callback(r, act, kOnResume);
    callback(r, act, kOnInputQueueCreated, {ndk::input_queue_ptr()});
    callback(r, act, kOnNativeWindowCreated, {ndk::native_window_ptr()});
    callback(r, act, kOnWindowFocusChanged, {1});
    LOG_I("lifecycle delivered in %.2f s; game running on its own threads",
          std::chrono::duration<double>(clock::now() - t0).count());

    // Input goes to whatever is on top: the text box, a movie, or the game.
    window::Handlers handlers;
    handlers.touch = [](int action, float x, float y) {
        if (ui::editbox::is_open()) return ui::editbox::on_touch(action, x, y);
        if (media::movie_active()) return media::movie_touch(action, x, y);
        touch(action, x, y);
    };
    handlers.key = [](int code, bool down) {
        if (ui::editbox::is_open()) {
            if (down && code == 4) ui::editbox::on_back();
            return;
        }
        if (media::movie_active()) {
            if (down && (code == 4 || code == 66 || code == 62 || code == 108)) media::movie_skip();
            return;
        }
        if (code == 4) key(code, down);   // the game only handles Back
    };
    handlers.text = ui::editbox::on_text;
    handlers.composition = ui::editbox::on_composition;
    handlers.edit_key = ui::editbox::on_edit_key;
    handlers.frame_click = ui::settings_menu::on_click;
    handlers.menu_key = ui::settings_menu::toggle;
    handlers.display_changed = ui::settings_menu::on_display_changed;
    handlers.menu_nav = ui::settings_menu::on_nav;
    std::size_t next_tap = 0, next_typing = 0, next_click = 0;
    struct PendingUp { std::uint64_t frame; float x, y; };
    std::vector<PendingUp> pending_up;
    auto last_report = clock::now();
    while (!r.fatal()) {
        if (opt.window) {
            if (!window::pump(handlers, 5)) {
                LOG_I("window closed");
                break;
            }
        } else {
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        if (g_req_quit.exchange(false)) {
            LOG_I("the game closed itself");
            break;
        }
        if (g_req_confirm.exchange(false) && opt.window && confirm_quit()) {
            LOG_I("quit confirmed");
            break;
        }
        if (g_req_minimize.exchange(false) && opt.window) window::minimize();
        if (opt.window) {
            ui::toast::tick();
            ui::editbox::tick();
            ui::settings_menu::tick();
            if (ui::settings_menu::restart_requested()) {   // Settings > Saves: another save slot
                LOG_I("closing the game to restart into another save slot");
                break;
            }
        }
        const std::uint64_t frames = gles::frames_swapped();
        const double secs = std::chrono::duration<double>(clock::now() - t0).count();
        // Scripted taps (testing)
        while (next_tap < opt.taps.size() && frames >= opt.taps[next_tap].frame) {
            const auto& t = opt.taps[next_tap++];
            handlers.touch(0, t.x, t.y);   // same routing as a real click
            LOG_I("input: scripted tap at (%.0f, %.0f) on frame %llu", t.x, t.y, (unsigned long long)frames);
            pending_up.push_back({frames + 3, t.x, t.y});
        }
        while (next_click < opt.clicks.size() && frames >= opt.clicks[next_click].frame) {
            const auto& c = opt.clicks[next_click++];
            const bool used = handlers.frame_click(0, c.x, c.y);
            handlers.frame_click(1, c.x, c.y);
            LOG_I("input: scripted window click at (%.0f, %.0f) on frame %llu%s", c.x, c.y,
                  (unsigned long long)frames, used ? "" : " (not on the window UI)");
        }
        while (next_typing < opt.typing.size() && frames >= opt.typing[next_typing].first) {
            const std::string& t = opt.typing[next_typing++].second;
            LOG_I("input: scripted typing \"%s\" on frame %llu", t.c_str(), (unsigned long long)frames);
            if (t == "<enter>") handlers.edit_key(window::kEditEnter);
            else if (t == "<esc>") handlers.edit_key(window::kEditCancel);
            else handlers.text(t);
        }
        for (auto it = pending_up.begin(); it != pending_up.end();) {
            if (frames >= it->frame) {
                handlers.touch(1, it->x, it->y);
                it = pending_up.erase(it);
            } else ++it;
        }
        if (clock::now() - last_report > std::chrono::seconds(10)) {
            last_report = clock::now();
            LOG_I("status: %.0f s, %llu frames, %llu draws/frame, heap %.0f MB, mmap arena %.0f MB, %zu Java refs", secs,
                  (unsigned long long)frames, (unsigned long long)gles::draws_last_frame(), r.mem.heap().live_bytes() / 1e6,
                  r.mem.mmap().live_bytes() / 1e6, jni::Jni::get().live_handles());
        }
        if (opt.stop_after_frames && frames >= opt.stop_after_frames) {
            LOG_I("stopping: reached %llu frames in %.1f s", (unsigned long long)frames, secs);
            break;
        }
        if (opt.stop_after_seconds > 0 && secs >= opt.stop_after_seconds) {
            LOG_I("stopping: time limit (%.0f s) reached at frame %llu", secs, (unsigned long long)frames);
            break;
        }
        if (!opt.window && opt.stop_after_seconds <= 0 && !opt.stop_after_frames && secs >= 120) break;   // headless default
    }
    profiler::stop();
    r.print_stats();
    return r.fatal() ? 1 : 0;
}

void request_quit() { g_req_quit = true; }
void request_quit_confirm() { g_req_confirm = true; }
void request_minimize() { g_req_minimize = true; }

}  // namespace m72::app
