#include "ui/toast.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "hle/android_ndk.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "platform/window.h"

namespace m72::ui::toast {

namespace {
using clock = std::chrono::steady_clock;
struct Item { std::string text; int seconds; };
std::mutex g_mu;
std::deque<Item> g_queue;
bool g_showing = false;
clock::time_point g_until;
std::uint64_t g_version = 0;

void render(const std::string& text) {
    const window::Rect lb = window::letterbox_pixels();
    const float s = std::clamp(lb.h / 1280.0f, 1.0f, 4.0f);   // draw at window resolution (sharp)
    const int px = static_cast<int>(26 * s), pad = static_cast<int>(18 * s), border = std::max(1, static_cast<int>(2 * s));
    const auto cps = java::utf8_decode(text);
    std::vector<std::uint8_t> scratch(4, 0);
    const float tw = java::draw_text(scratch, 1, 1, 0, 0, px, "TT_Skip-E.ttf", cps, 0).back();
    const int w = std::min(static_cast<int>(700 * s), static_cast<int>(tw) + 2 * pad), h = px + 2 * pad;
    auto img = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    auto& d = *img;
    for (int y = 0; y < h; ++y)
        for (int x = 0; x < w; ++x) {
            const bool edge = x < border || y < border || x >= w - border || y >= h - border;
            std::uint8_t* p = &d[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4];
            p[0] = edge ? 0xB0 : 0x14;
            p[1] = edge ? 0x8D : 0x10;
            p[2] = edge ? 0x57 : 0x1C;
            p[3] = 255;
        }
    java::draw_text(d, w, h, static_cast<float>(pad), static_cast<float>(pad), px, "TT_Skip-E.ttf", cps, 0xFFFFFF);
    gles::OverlayImage o;
    o.rgba = img;
    o.w = w;
    o.h = h;
    o.version = ++g_version;
    o.dw = static_cast<float>(w) / s;   // design-space size
    o.dh = static_cast<float>(h) / s;
    o.x = (static_cast<float>(ndk::design_width()) - o.dw) / 2;
    o.y = 24;
    gles::set_overlay(gles::kLayerToast, o);
}
}  // namespace

void show(const std::string& text, int seconds) {
    std::lock_guard lk(g_mu);
    g_queue.push_back({text, std::clamp(seconds, 1, 10)});
    LOG_I("toast: %s", text.c_str());
}

void tick() {
    std::lock_guard lk(g_mu);
    const auto now = clock::now();
    if (g_showing && now < g_until) return;
    if (g_showing) {
        gles::clear_overlay(gles::kLayerToast);
        g_showing = false;
        g_until = now + std::chrono::milliseconds(300);   // short gap between toasts
        return;
    }
    if (g_queue.empty() || now < g_until) return;
    const Item it = g_queue.front();
    g_queue.pop_front();
    render(it.text);
    g_showing = true;
    g_until = now + std::chrono::seconds(it.seconds);
}

}  // namespace m72::ui::toast
