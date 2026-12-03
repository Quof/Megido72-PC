// OpenSL ES (Android's native audio API) on SDL3 audio.
//
// The game uses two kinds of audio players (both PCM buffer queues; it decodes Ogg itself):
//   * sound effects - Android simple buffer queue, one buffer holding the whole sound, a completion
//     callback, volume + playback rate;
//   * streams (BGM, voices) - standard buffer queue with 3 buffers refilled as they finish.
// Every player is an SDL_AudioStream bound to one shared output device (SDL mixes them). A host
// thread watches how much of each stream the device has consumed, retires finished buffers and runs
// the game's buffer-queue callbacks, like Android's audio thread does. Without an audio device the
// same bookkeeping runs on a clock, so the game behaves the same (silently).
//
// Objects/interfaces are guest cells pointing at vtables of thunks named "SL::<interface>::<method>";
// `self` is the cell address.
#include <SDL3/SDL.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/audio.h"

using namespace m72;

namespace {
using steady = std::chrono::steady_clock;

const std::unordered_map<std::string, std::vector<const char*>>& itf_methods() {
    static const std::unordered_map<std::string, std::vector<const char*>> m = {
        {"OBJECT", {"Realize", "Resume", "GetState", "GetInterface", "RegisterCallback", "AbortAsyncOperation",
                    "Destroy", "SetPriority", "GetPriority", "SetLossOfControlInterfaces"}},
        {"SL_IID_ENGINE", {"CreateLEDDevice", "CreateVibraDevice", "CreateAudioPlayer", "CreateAudioRecorder",
                           "CreateMidiPlayer", "CreateListener", "Create3DGroup", "CreateOutputMix",
                           "CreateMetadataExtractor", "CreateExtensionObject", "QueryNumSupportedInterfaces",
                           "QuerySupportedInterfaces", "QueryNumSupportedExtensions", "QuerySupportedExtension",
                           "IsExtensionSupported"}},
        {"SL_IID_PLAY", {"SetPlayState", "GetPlayState", "GetDuration", "GetPosition", "RegisterCallback",
                         "SetCallbackEventsMask", "GetCallbackEventsMask", "SetMarkerPosition", "ClearMarkerPosition",
                         "GetMarkerPosition", "SetPositionUpdatePeriod", "GetPositionUpdatePeriod"}},
        {"SL_IID_ANDROIDSIMPLEBUFFERQUEUE", {"Enqueue", "Clear", "GetState", "RegisterCallback"}},
        {"SL_IID_BUFFERQUEUE", {"Enqueue", "Clear", "GetState", "RegisterCallback"}},
        {"SL_IID_VOLUME", {"SetVolumeLevel", "GetVolumeLevel", "GetMaxVolumeLevel", "SetMute", "GetMute",
                           "EnableStereoPosition", "IsEnabledStereoPosition", "SetStereoPosition", "GetStereoPosition"}},
        {"SL_IID_PLAYBACKRATE", {"SetRate", "GetRate", "SetPropertyConstraints", "GetProperties",
                                 "GetCapabilitiesOfRate", "GetRateRange"}},
        {"SL_IID_ANDROIDCONFIGURATION", {"SetConfiguration", "GetConfiguration"}},
    };
    return m;
}

constexpr std::uint32_t kStopped = 1, kPlaying = 3;   // (2 = paused)
constexpr std::uint32_t kResultBufferInsufficient = 7, kResultFeatureUnsupported = 12;

struct Player {
    int id = 0;
    SDL_AudioStream* stream = nullptr;
    bool bound = false;
    int channels = 1, rate = 22050, bytes_per_frame = 2;
    std::uint32_t max_buffers = 1;
    std::uint32_t state = kStopped;
    // buffer queue bookkeeping: end offsets (in bytes of everything ever enqueued) of queued buffers
    std::deque<std::uint64_t> pending;
    std::uint64_t put = 0;          // bytes given to the stream since the last Clear
    std::uint64_t consumed_base = 0;   // clock mode: bytes consumed before the current play period
    steady::time_point play_since{};
    std::uint32_t play_index = 0;
    gaddr bq_cell = 0, cb = 0, cb_ctx = 0;
    std::int16_t millibel = 0;
    bool mute = false;
    std::int16_t rate_permille = 1000;
    std::uint64_t played_bytes = 0;    // for GetPosition
    std::uint64_t gen = 0;             // bumped by Clear / stop: callbacks collected before are dropped
    bool in_callback = false;          // the game's buffer callback for this player is running
    // debug (M72_SL_TRACE / M72_SL_DUMP)
    std::atomic<bool> pull_logged{false};   // the output's first pull since the last Clear was logged
    std::FILE* dump = nullptr;              // this play's PCM as the game queued it
    int dump_seq = 0;
};

struct Object {
    std::string kind;   // "engine", "mix", "player"
    std::unordered_map<std::string, gaddr> itfs;
    std::shared_ptr<Player> player;
};

std::recursive_mutex g_mu;          // all state; callbacks run without it (see callback_thread)
std::condition_variable_any g_cb_cv;   // a player's callback returned (in_callback is false again)
thread_local bool t_callback_thread = false;
std::unordered_map<std::string, gaddr> g_vtables;
std::unordered_map<gaddr, std::shared_ptr<Object>> g_objects;   // object cell -> object
std::unordered_map<gaddr, std::pair<gaddr, std::string>> g_cells;   // interface cell -> (object cell, itf)
SDL_AudioDeviceID g_dev = 0;
std::atomic<float> g_master{1.0f};
bool g_dev_tried = false;
int g_next_player = 0;
std::atomic<bool> g_thread_started{false};
const bool g_trace = std::getenv("M72_SL_TRACE") != nullptr;   // debug: log player activity
const char* const g_dump_dir = std::getenv("M72_SL_DUMP");      // debug: <dir>/p<id>_<n>_<rate>hz_<ch>ch.raw per play

// debug: logs when the output first takes data from a player after a Clear (its real start)
void SDLCALL trace_pull(void* ud, SDL_AudioStream* s, int, int total) {
    auto* p = static_cast<Player*>(ud);
    if (total > 0 && SDL_GetAudioStreamQueued(s) > 0 && !p->pull_logged.exchange(true))
        LOG_I("SL player %d: output started", p->id);
}

void dump_close(Player& p) {
    if (p.dump) std::fclose(p.dump);
    p.dump = nullptr;
}

gaddr make_cell(const std::string& kind) {
    auto& mem = rt().mem;
    gaddr vt;
    auto it = g_vtables.find(kind);
    if (it == g_vtables.end()) {
        const auto& fns = itf_methods().at(kind);
        vt = mem.alloc_data(8 * fns.size());
        for (std::size_t i = 0; i < fns.size(); ++i) mem.w64(vt + 8 * i, rt().thunk("SL::" + kind + "::" + fns[i]));
        g_vtables[kind] = vt;
    } else vt = it->second;
    const gaddr cell = mem.heap().alloc(16);
    mem.w64(cell, vt);
    return cell;
}

gaddr new_object(const std::string& kind, std::shared_ptr<Player> p = nullptr) {
    const gaddr cell = make_cell("OBJECT");
    auto o = std::make_shared<Object>();
    o->kind = kind;
    o->player = std::move(p);
    g_objects[cell] = o;
    g_cells[cell] = {cell, "OBJECT"};
    return cell;
}

std::shared_ptr<Player> player_of(gaddr itf_cell) {
    auto it = g_cells.find(itf_cell);
    if (it == g_cells.end()) return nullptr;
    auto o = g_objects.find(it->second.first);
    return o == g_objects.end() ? nullptr : o->second->player;
}

SDL_AudioDeviceID device() {
    if (g_dev_tried) return g_dev;
    g_dev_tried = true;
    if (!SDL_WasInit(SDL_INIT_AUDIO) && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        LOG_W("audio: SDL audio unavailable (%s); game sound is silent", SDL_GetError());
        return 0;
    }
    g_dev = SDL_OpenAudioDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
    if (!g_dev) LOG_W("audio: no output device (%s); game sound is silent", SDL_GetError());
    else {
        // Debug: M72_AUDIO_DUMP=<file> records the final mix (raw float32 at the device format).
        if (const char* dump = std::getenv("M72_AUDIO_DUMP")) {
            static std::FILE* f = std::fopen(dump, "wb");
            if (f) {
                SDL_SetAudioPostmixCallback(g_dev, [](void*, const SDL_AudioSpec*, float* buf, int len) {
                    std::fwrite(buf, 1, static_cast<std::size_t>(len), f);
                }, nullptr);
                LOG_I("audio: recording the mix to %s", dump);
            }
        }
        SDL_SetAudioDeviceGain(g_dev, g_master.load());
        SDL_AudioSpec spec{};
        int frames = 0;
        SDL_GetAudioDeviceFormat(g_dev, &spec, &frames);
        LOG_I("audio: %s, %d Hz, %d ch, %d-frame buffer", SDL_GetAudioDeviceName(g_dev), spec.freq, spec.channels, frames);
    }
    return g_dev;
}

float gain(const Player& p) {
    if (p.mute || p.millibel <= -9600) return 0.0f;
    return std::pow(10.0f, static_cast<float>(p.millibel) / 2000.0f);
}

void bind(Player& p, bool on) {
    if (!p.stream || p.bound == on) return;
    if (!on) SDL_UnbindAudioStream(p.stream);
    else if (!SDL_BindAudioStream(g_dev, p.stream)) {
        LOG_W("audio: player %d cannot start: %s", p.id, SDL_GetError());
        return;   // (not bound: the next start tries again)
    }
    p.bound = on;
}

// Bytes the output has taken from this player since the last Clear.
std::uint64_t consumed(const Player& p) {
    if (p.stream) {
        const int q = SDL_GetAudioStreamQueued(p.stream);
        // While it resamples (a 22 or 44 kHz sound on a 48 kHz device), SDL keeps the last few frames
        // back as look-ahead until more data arrives, so the queue never empties by itself: once the
        // stream has nothing more to hand out, everything the game queued has been played. Without
        // this the last buffer never finished - no "done" callback for effects, no end of a voice.
        if (q > 0 && SDL_GetAudioStreamAvailable(p.stream) <= 0) return p.put;
        return p.put - static_cast<std::uint64_t>(std::max(q, 0));
    }
    std::uint64_t c = p.consumed_base;
    if (p.state == kPlaying) {
        const double secs = std::chrono::duration<double>(steady::now() - p.play_since).count();
        c += static_cast<std::uint64_t>(secs * p.rate * p.bytes_per_frame * p.rate_permille / 1000.0);
    }
    return std::min(c, p.put);
}

void set_state(Player& p, std::uint32_t st) {
    if (!p.stream && p.state == kPlaying && st != kPlaying) p.consumed_base = consumed(p);
    if (!p.stream && st == kPlaying && p.state != kPlaying) p.play_since = steady::now();
    p.state = st;
    bind(p, st == kPlaying);
}

// Like OpenSL: Destroy, stopping and Clear return only once the player's own callback is not running
// (and none starts afterwards: the caller has bumped the player's generation or stopped it). Only the
// player's own: one global wait made every Destroy wait for any other sound's callback, which can be
// blocked on the game's sound lock that the destroying thread holds.
void wait_for_callback(std::unique_lock<std::recursive_mutex>& lk, const std::shared_ptr<Player>& p) {
    if (!p || t_callback_thread) return;   // (a callback may stop or clear its own player)
    g_cb_cv.wait(lk, [&] { return !p->in_callback; });
}

// Retires finished buffers and runs the game's buffer-queue callbacks (Android's audio thread does
// the same). Callbacks run without g_mu held (they usually Enqueue the next buffer). Like OpenSL, no
// callback runs for a buffer the game has cleared or a player it stopped or destroyed - the game
// decodes its next Ogg chunk inside the callback, with no lock of its own, and frees the decoder
// right after stopping a stream (see wait_for_callback).
void callback_thread() {
    t_callback_thread = true;
    attach_guest_thread("OpenSL callbacks", 1 << 20);
    for (;;) {
        std::this_thread::sleep_for(std::chrono::milliseconds(4));
        struct Call { gaddr cb, caller, ctx; std::weak_ptr<Player> p; std::uint64_t gen; };
        std::vector<Call> calls;
        {
            std::lock_guard lk(g_mu);
            for (auto& [cell, o] : g_objects) {
                if (!o->player) continue;
                Player& p = *o->player;
                // like OpenSL: no buffer callbacks for a player that is stopped or paused (the game
                // stops a stream, then frees its decoder; a late callback would decode freed memory)
                if (p.pending.empty() || p.state != kPlaying) continue;
                const std::uint64_t c = consumed(p);
                while (!p.pending.empty() && p.pending.front() <= c) {
                    p.pending.pop_front();
                    ++p.play_index;
                    if (p.cb) calls.push_back({p.cb, p.bq_cell, p.cb_ctx, o->player, p.gen});
                }
            }
        }
        for (auto& c : calls) {
            std::shared_ptr<Player> p;
            {
                std::lock_guard lk(g_mu);
                p = c.p.lock();
                if (!p || p->gen != c.gen || p->state != kPlaying) continue;   // destroyed, cleared or stopped meanwhile
                p->in_callback = true;
                if (g_trace) LOG_I("SL player %d: buffer played (callback; %zu more queued)", p->id, p->pending.size());
            }
            guest_call(c.cb, {c.caller, c.ctx});
            {
                std::lock_guard lk(g_mu);
                p->in_callback = false;
            }
            g_cb_cv.notify_all();
        }
    }
}

void start_thread() {
    if (!g_thread_started.exchange(true)) std::thread(callback_thread).detach();
}

void sl_ok(CallCtx& c) { c.ret(0); }
void sl_void(CallCtx&) {}

// Methods this file does not implement answer SL_RESULT_SUCCESS and do nothing. Each one logs the
// first time the game calls it, so a feature the game relies on (stereo position, markers, ...) does
// not go missing silently. Methods for which doing nothing is right use sl_ok directly.
constexpr std::size_t kMaxStubs = 128;
std::string g_stub_names[kMaxStubs];
std::atomic<bool> g_stub_logged[kMaxStubs];
template <std::size_t I> void sl_stub(CallCtx& c) {
    if (!g_stub_logged[I].exchange(true)) LOG_I("OpenSL: the game calls %s, which does nothing here", g_stub_names[I].c_str());
    c.ret(0);
}
template <std::size_t... I> constexpr std::array<HleFn, sizeof...(I)> make_stubs(std::index_sequence<I...>) {
    return {&sl_stub<I>...};
}

struct RegisterSl {
    RegisterSl() {
        static constexpr auto stubs = make_stubs(std::make_index_sequence<kMaxStubs>{});
        std::size_t n = 0;
        for (auto& [kind, fns] : itf_methods())
            for (const char* f : fns) {
                const std::string name = "SL::" + kind + "::" + f;
                if (n < kMaxStubs) {
                    g_stub_names[n] = name;
                    hle_register(name.c_str(), stubs[n++]);
                } else hle_register(name.c_str(), sl_ok);
            }
        // nothing to do in this implementation: objects are usable as soon as they exist
        for (const char* f : {"SL::OBJECT::Realize", "SL::OBJECT::Resume", "SL::OBJECT::SetPriority",
                              "SL::SL_IID_ANDROIDCONFIGURATION::SetConfiguration"})
            hle_register(f, sl_ok);
        hle_register("SL::OBJECT::AbortAsyncOperation", sl_void);
    }
} g_register_sl;

// Common buffer-queue implementations (Android simple + standard buffer queue are the same here).
void bq_enqueue(CallCtx& c) {
    std::lock_guard lk(g_mu);
    auto p = player_of(c.x(0));
    if (!p) return c.ret(0);
    if (p->pending.size() >= p->max_buffers) return c.ret(kResultBufferInsufficient);
    const std::uint64_t n = c.x(2);
    if (n && p->stream && !SDL_PutAudioStreamData(p->stream, c.mem.ptr(c.x(1)), static_cast<int>(n))) {
        static std::atomic<int> warned{0};
        if (warned++ < 5) LOG_W("audio: player %d dropped %llu bytes: %s", p->id, static_cast<unsigned long long>(n), SDL_GetError());
    }
    if (g_trace) LOG_I("SL player %d: enqueue %llu bytes (%zu queued, state %u)", p->id,
                       static_cast<unsigned long long>(n), p->pending.size(), p->state);
    if (g_dump_dir && n) {
        if (!p->dump) {
            char path[1024];
            std::snprintf(path, sizeof path, "%s/p%d_%03d_%dhz_%dch.raw", g_dump_dir, p->id, p->dump_seq++, p->rate, p->channels);
            p->dump = std::fopen(path, "wb");
        }
        if (p->dump) std::fwrite(c.mem.ptr(c.x(1)), 1, n, p->dump);
    }
    p->put += n;
    p->played_bytes += n;
    p->pending.push_back(p->put);
    c.ret(0);
}
void bq_clear(CallCtx& c) {
    std::unique_lock lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        ++p->gen;                     // callbacks collected for the old buffers are dropped
        wait_for_callback(lk, p);     // one in progress finishes first
        if (p->stream) SDL_ClearAudioStream(p->stream);
        if (g_trace) LOG_I("SL player %d: clear", p->id);
        p->pull_logged = false;
        dump_close(*p);
        p->pending.clear();
        p->play_index = 0;            // like OpenSL: Clear restarts the buffer count
        ++p->gen;
        p->put = p->consumed_base = 0;
        p->play_since = steady::now();
    }
    c.ret(0);
}
void bq_get_state(CallCtx& c) {
    std::lock_guard lk(g_mu);
    std::uint32_t count = 0, index = 0;
    if (auto p = player_of(c.x(0))) {
        count = static_cast<std::uint32_t>(p->pending.size());
        index = p->play_index;
    }
    c.mem.w32(c.x(1), count);
    c.mem.w32(c.x(1) + 4, index);
    c.ret(0);
}
void bq_register(CallCtx& c) {
    std::lock_guard lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        p->cb = c.x(1);
        p->cb_ctx = c.x(2);
        p->bq_cell = c.x(0);
    }
    c.ret(0);
}
struct RegisterBq {
    RegisterBq() {
        for (const char* k : {"SL::SL_IID_ANDROIDSIMPLEBUFFERQUEUE::", "SL::SL_IID_BUFFERQUEUE::"}) {
            hle_register((std::string(k) + "Enqueue").c_str(), bq_enqueue);
            hle_register((std::string(k) + "Clear").c_str(), bq_clear);
            hle_register((std::string(k) + "GetState").c_str(), bq_get_state);
            hle_register((std::string(k) + "RegisterCallback").c_str(), bq_register);
        }
    }
} g_register_bq;
}  // namespace

HLE_FN(slCreateEngine) {
    std::lock_guard lk(g_mu);
    c.mem.w64(c.x(0), new_object("engine"));
    c.ret(0);
}

// ---- objects
HLE_NAMED(sl_obj_GetState, "SL::OBJECT::GetState") { c.mem.w32(c.x(1), 2); c.ret(0); }   // REALIZED
HLE_NAMED(sl_obj_GetInterface, "SL::OBJECT::GetInterface") {
    const std::string name = c.rt.sl_iid_name(c.x(1));
    if (!itf_methods().count(name)) {
        LOG_W("OpenSL GetInterface(%s) unsupported", name.empty() ? "?" : name.c_str());
        return c.ret(kResultFeatureUnsupported);
    }
    std::lock_guard lk(g_mu);
    auto it = g_objects.find(c.x(0));
    if (it == g_objects.end()) return c.ret(kResultFeatureUnsupported);
    gaddr& cell = it->second->itfs[name];
    if (!cell) {
        cell = make_cell(name);
        g_cells[cell] = {c.x(0), name};
    }
    c.mem.w64(c.x(2), cell);
    c.ret(0);
}
HLE_NAMED(sl_obj_Destroy, "SL::OBJECT::Destroy") {
    std::unique_lock lk(g_mu);
    auto it = g_objects.find(c.x(0));
    if (it == g_objects.end()) return;
    if (std::shared_ptr<Player> p = it->second->player) {   // never while one of its callbacks runs
        ++p->gen;
        set_state(*p, kStopped);
        wait_for_callback(lk, p);
        it = g_objects.find(c.x(0));   // (the lock was released while waiting)
        if (it == g_objects.end()) return;
    }
    if (auto& p = it->second->player; p && p->stream) {
        SDL_DestroyAudioStream(p->stream);   // also unbinds
        p->stream = nullptr;
    }
    if (auto& p = it->second->player) dump_close(*p);
    for (auto& [n, cell] : it->second->itfs) g_cells.erase(cell);
    g_cells.erase(c.x(0));
    g_objects.erase(it);
}

// ---- engine
HLE_NAMED(sl_eng_CreateOutputMix, "SL::SL_IID_ENGINE::CreateOutputMix") {
    std::lock_guard lk(g_mu);
    c.mem.w64(c.x(1), new_object("mix"));
    c.ret(0);
}
HLE_NAMED(sl_eng_CreateAudioPlayer, "SL::SL_IID_ENGINE::CreateAudioPlayer") {
    const gaddr src = c.x(2), loc = c.mem.r64(src), fmt = c.mem.r64(src + 8);
    const std::uint32_t loc_type = c.mem.r32(loc);
    auto p = std::make_shared<Player>();
    if (loc_type == 0x800007BDu || loc_type == 6u) p->max_buffers = std::max(1u, c.mem.r32(loc + 4));
    else LOG_W("OpenSL: audio player with data locator %#x is not supported (silent)", loc_type);
    if (c.mem.r32(fmt) == 2) {   // SL_DATAFORMAT_PCM
        p->channels = static_cast<int>(std::clamp(c.mem.r32(fmt + 4), 1u, 2u));
        p->rate = static_cast<int>(c.mem.r32(fmt + 8) / 1000);
        const std::uint32_t bits = c.mem.r32(fmt + 12);
        p->bytes_per_frame = p->channels * (bits == 8 ? 1 : 2);
        std::lock_guard lk(g_mu);
        p->id = ++g_next_player;
        if (device()) {
            const SDL_AudioSpec spec{bits == 8 ? SDL_AUDIO_U8 : SDL_AUDIO_S16LE, p->channels, p->rate};
            // The output end must be set from the start: SDL refuses data for a stream that has no
            // output format yet, and an unbound (stopped) stream only gets one when first bound. The
            // game queues a stream's first buffers before it starts it (voices, music), so without
            // this every new player lost its first 3 buffers (~0.28 s of each voice line). Binding
            // later sets the device's mixing format, which is fine (queued data keeps its own format).
            SDL_AudioSpec out{};
            if (!SDL_GetAudioDeviceFormat(g_dev, &out, nullptr)) out = {SDL_AUDIO_F32, 2, 48000};
            p->stream = SDL_CreateAudioStream(&spec, &out);
            if (!p->stream) LOG_W("audio: stream failed: %s", SDL_GetError());
            else if (g_trace) SDL_SetAudioStreamGetCallback(p->stream, trace_pull, p.get());
        }
    }
    std::lock_guard lk(g_mu);
    c.mem.w64(c.x(1), new_object("player", p));
    if (g_trace) LOG_I("SL player %d: %d Hz, %d ch, %u buffers", p->id, p->rate, p->channels, p->max_buffers);
    start_thread();
    c.ret(0);
}

// ---- play
HLE_NAMED(sl_play_SetPlayState, "SL::SL_IID_PLAY::SetPlayState") {
    std::unique_lock lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        const auto st = static_cast<std::uint32_t>(c.x(1));
        if (g_trace) LOG_I("SL player %d: state %u", p->id, st);
        if (st != kPlaying) ++p->gen;
        set_state(*p, st);
        if (st != kPlaying) wait_for_callback(lk, p);   // stopped: its callback is over when this returns
    }
    c.ret(0);
}
HLE_NAMED(sl_play_GetPlayState, "SL::SL_IID_PLAY::GetPlayState") {
    std::lock_guard lk(g_mu);
    auto p = player_of(c.x(0));
    c.mem.w32(c.x(1), p ? p->state : kStopped);
    c.ret(0);
}
HLE_NAMED(sl_play_GetPosition, "SL::SL_IID_PLAY::GetPosition") {
    std::lock_guard lk(g_mu);
    std::uint32_t ms = 0;
    if (auto p = player_of(c.x(0)))
        ms = static_cast<std::uint32_t>(consumed(*p) * 1000 / static_cast<std::uint64_t>(std::max(1, p->rate * p->bytes_per_frame)));
    c.mem.w32(c.x(1), ms);
    c.ret(0);
}
HLE_NAMED(sl_play_GetDuration, "SL::SL_IID_PLAY::GetDuration") { c.mem.w32(c.x(1), 0xFFFFFFFFu); c.ret(0); }   // unknown
HLE_NAMED(sl_play_RegisterCallback, "SL::SL_IID_PLAY::RegisterCallback") {
    if (c.x(1)) LOG_W("OpenSL: play-event callbacks are not delivered");
    c.ret(0);
}

// ---- volume (millibels)
HLE_NAMED(sl_vol_SetVolumeLevel, "SL::SL_IID_VOLUME::SetVolumeLevel") {
    std::lock_guard lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        p->millibel = static_cast<std::int16_t>(c.x(1));
        if (g_trace) LOG_I("SL player %d: volume %d mB", p->id, p->millibel);
        if (p->stream) SDL_SetAudioStreamGain(p->stream, gain(*p));
    }
    c.ret(0);
}
HLE_NAMED(sl_vol_GetVolumeLevel, "SL::SL_IID_VOLUME::GetVolumeLevel") {
    std::lock_guard lk(g_mu);
    auto p = player_of(c.x(0));
    c.mem.write<std::int16_t>(c.x(1), p ? p->millibel : 0);
    c.ret(0);
}
HLE_NAMED(sl_vol_GetMaxVolumeLevel, "SL::SL_IID_VOLUME::GetMaxVolumeLevel") { c.mem.write<std::int16_t>(c.x(1), 0); c.ret(0); }
HLE_NAMED(sl_vol_SetMute, "SL::SL_IID_VOLUME::SetMute") {
    std::lock_guard lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        p->mute = (c.x(1) & 0xFF) != 0;
        if (p->stream) SDL_SetAudioStreamGain(p->stream, gain(*p));
    }
    c.ret(0);
}
HLE_NAMED(sl_vol_GetMute, "SL::SL_IID_VOLUME::GetMute") {
    std::lock_guard lk(g_mu);
    auto p = player_of(c.x(0));
    c.mem.w32(c.x(1), p && p->mute ? 1 : 0);
    c.ret(0);
}

// ---- playback rate (permille): speed and pitch together, like Android's resampler
HLE_NAMED(sl_rate_SetRate, "SL::SL_IID_PLAYBACKRATE::SetRate") {
    std::lock_guard lk(g_mu);
    if (auto p = player_of(c.x(0))) {
        if (!p->stream && p->state == kPlaying) {   // clock mode: restart the clock at the new rate
            p->consumed_base = consumed(*p);
            p->play_since = steady::now();
        }
        p->rate_permille = static_cast<std::int16_t>(std::clamp<std::int64_t>(static_cast<std::int16_t>(c.x(1)), 100, 8000));
        if (p->stream) SDL_SetAudioStreamFrequencyRatio(p->stream, static_cast<float>(p->rate_permille) / 1000.0f);
    }
    c.ret(0);
}
HLE_NAMED(sl_rate_GetRate, "SL::SL_IID_PLAYBACKRATE::GetRate") {
    std::lock_guard lk(g_mu);
    auto p = player_of(c.x(0));
    c.mem.write<std::int16_t>(c.x(1), p ? p->rate_permille : 1000);
    c.ret(0);
}
HLE_NAMED(sl_rate_GetRateRange, "SL::SL_IID_PLAYBACKRATE::GetRateRange") {
    // (self, index, *minRate, *maxRate, *stepSize, *capabilities)
    c.mem.write<std::int16_t>(c.x(2), 500);
    c.mem.write<std::int16_t>(c.x(3), 2000);
    c.mem.write<std::int16_t>(c.x(4), 1);
    c.mem.w32(c.x(5), 0x1 | 0x2);   // SL_RATEPROP_NOPITCHCORAUDIO | SILENTAUDIO
    c.ret(0);
}

namespace m72::audio {
void set_master_volume(float v) {
    g_master = std::clamp(v, 0.0f, 1.0f);
    std::lock_guard lk(g_mu);
    if (g_dev) SDL_SetAudioDeviceGain(g_dev, g_master.load());
}
float master_volume() { return g_master.load(); }
}  // namespace m72::audio
