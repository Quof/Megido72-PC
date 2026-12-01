#include "app/frame_rate.h"

#include <atomic>
#include <cstdint>

#include "core/cpu.h"
#include "core/elf_loader.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "platform/platform.h"
#include "platform/window.h"

namespace m72::app::framerate {

namespace {
std::atomic<int> g_target{60};          // player's choice (0 = display refresh)
std::atomic<int> g_refresh{60};
gaddr g_real_set_target = 0, g_real_set_fps = 0;
std::atomic<int> g_game_fps{30};
std::atomic<bool> g_game_fix{false};
std::atomic<int> g_game_calls{0};

bool original() { return g_target.load() == 30; }
// What the engine is told: the real target, so code that reads GetTargetFPS sees a true value.
int engine_fps() {
    const int t = g_target.load();
    return t == 0 ? g_refresh.load() : t;
}

// RenderContext::SetTargetFPS(this, fps, fixFrameRate)
HLE_NAMED(m72_set_target_fps, "m72::SetTargetFPS") {
    const int fps = static_cast<int>(c.x(1));
    const bool fix = (c.x(2) & 0xFF) != 0;
    g_game_fps = fps;
    g_game_fix = fix;
    if (g_game_calls++ < 8) LOG_I("frame rate: the game asks for %d fps (%s time step)", fps, fix ? "fixed" : "measured");
    if (original()) guest_call(g_real_set_target, {c.x(0), static_cast<std::uint64_t>(fps), fix ? 1u : 0u});
    else guest_call(g_real_set_target, {c.x(0), static_cast<std::uint64_t>(engine_fps()), 0});
}
// SetFPS(fps): the main loop's limiter target only
HLE_NAMED(m72_set_fps, "m72::SetFPS") {
    const int fps = original() ? static_cast<int>(c.x(0)) : engine_fps();
    guest_call(g_real_set_fps, {static_cast<std::uint64_t>(fps)});
}

void apply() {
    if (!g_real_set_target) return;
    if (original()) guest_call(g_real_set_target, {0, static_cast<std::uint64_t>(g_game_fps.load()), g_game_fix ? 1u : 0u});
    else guest_call(g_real_set_target, {0, static_cast<std::uint64_t>(engine_fps()), 0});
    LOG_I("frame rate: %d fps%s", engine_fps(), g_target.load() == 0 ? " (display refresh, vsync)" : "");
}

std::int64_t g_next = 0;
int g_vsync = -1;   // swap interval currently set on the GL thread
}  // namespace

bool install(Runtime& r) {
    GuestLib* gk = r.lib("libgk.so");
    g_real_set_target = gk->export_addr("_ZN4MVGL4Draw13RenderContext12SetTargetFPSEib");
    g_real_set_fps = gk->export_addr("_Z6SetFPSi");
    if (!g_real_set_target || !g_real_set_fps) {
        LOG_W("frame rate: engine functions not found; the game keeps its own 30 fps");
        return false;
    }
    const int a = gk->redirect_plt(r.mem, "_ZN4MVGL4Draw13RenderContext12SetTargetFPSEib", r.thunk("m72::SetTargetFPS"));
    const int b = gk->redirect_plt(r.mem, "_Z6SetFPSi", r.thunk("m72::SetFPS"));
    if (!a || !b) LOG_W("frame rate: engine calls not hooked (%d/%d)", a, b);
    return a && b;
}

void set_target(int fps) {
    g_target = fps;
    apply();
}
void set_display_refresh(int hz) {
    if (hz >= 30) g_refresh = hz;
}
int target() { return g_target.load(); }

void pace() {
    const int t = g_target.load();
    // Vsync only when following the display; otherwise it would round frame times to refresh ticks.
    const int want = t == 0 ? 1 : 0;
    if (want != g_vsync) {
        window::set_swap_interval(want);
        g_vsync = want;
        g_next = 0;
    }
    if (t == 0) {
        // Vsync paces these frames. Where it does not hold the swap back (switched off in the graphics
        // driver, a minimised window, a refused swap interval) the game loop would run flat out: never
        // more than a quarter above the display's rate. (Up to 60 Hz the engine's own limiter does it.)
        const int hz = g_refresh.load();
        if (hz <= 60) return;
        const std::int64_t shortest = 1000000000ll * 4 / (5ll * hz);
        std::int64_t now = platform::now_ns();
        if (g_next && now < g_next) {
            platform::sleep_ns(g_next - now);
            now = g_next;
        }
        g_next = now + shortest;
        return;
    }
    if (t <= 60) return;   // the engine paces 30/60 itself (now with precise sleeps)
    const std::int64_t period = 1000000000 / t;
    std::int64_t now = platform::now_ns();
    if (g_next && now < g_next) {
        platform::sleep_ns(g_next - now);
        now = g_next;
    }
    g_next = (g_next && now - g_next < period) ? g_next + period : now + period;
}

}  // namespace m72::app::framerate
