#include "ui/edit_box.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

#include "core/log.h"
#include "hle/android_ndk.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"

namespace m72::ui::editbox {

namespace {
using clock = std::chrono::steady_clock;

struct State {
    bool open = false;          // what the game sees (IsOpenEditBox)
    bool input_on = false;      // SDL text input running (main thread)
    int x = 0, y = 0, w = 0, h = 0;
    std::string font, kind;
    int px = 0, max_chars = 0;
    std::vector<std::uint32_t> text, initial;
    std::size_t caret = 0;
    std::string composition;
    std::string result;
    bool dirty = false, caret_on = true;
    clock::time_point blink{};
    std::uint64_t version = 0;
} g;
std::mutex g_mu;

// Text height inside the box (game pixels): the game's size, keeping a little padding.
int text_px() { return g.px > 0 ? std::min(g.px, g.h * 85 / 100) : g.h * 6 / 10; }

bool accepts(std::uint32_t cp) {
    if (cp < 0x20 || cp == 0x7F) return false;
    if (g.kind == "num") return cp >= '0' && cp <= '9';
    return true;
}

void close_locked(bool accept) {
    g.result = java::utf8_encode(accept ? g.text : g.initial);
    g.open = false;
    g.composition.clear();
    gles::clear_overlay(gles::kLayerEditBox);
    LOG_I("text box closed (%s): \"%s\"", accept ? "OK" : "cancelled", g.result.c_str());
}

void render_locked() {
    if (!g.open) return;
    const window::Rect lb = window::letterbox_pixels();
    // Draw at window resolution so the text stays sharp in large windows.
    const float s = std::clamp(lb.h / 1280.0f, 1.0f, 4.0f);
    const int iw = std::max(8, static_cast<int>(static_cast<float>(g.w) * s));
    const int ih = std::max(8, static_cast<int>(static_cast<float>(g.h) * s));
    auto img = std::make_shared<std::vector<std::uint8_t>>(static_cast<std::size_t>(iw) * static_cast<std::size_t>(ih) * 4, 255);
    auto& px = *img;
    auto fill = [&](int x0, int y0, int x1, int y1, std::uint32_t rgb) {
        for (int yy = std::max(0, y0); yy < std::min(ih, y1); ++yy)
            for (int xx = std::max(0, x0); xx < std::min(iw, x1); ++xx) {
                std::uint8_t* d = &px[(static_cast<std::size_t>(yy) * static_cast<std::size_t>(iw) + static_cast<std::size_t>(xx)) * 4];
                d[0] = static_cast<std::uint8_t>(rgb >> 16);
                d[1] = static_cast<std::uint8_t>(rgb >> 8);
                d[2] = static_cast<std::uint8_t>(rgb);
                d[3] = 255;
            }
    };
    const int border = std::max(1, static_cast<int>(2 * s));
    fill(0, 0, iw, border, 0x808080);
    fill(0, ih - border, iw, ih, 0x808080);
    fill(0, 0, border, ih, 0x808080);
    fill(iw - border, 0, iw, ih, 0x808080);

    const int font_px = std::max(8, static_cast<int>(static_cast<float>(text_px()) * s));
    const float pad = 10 * s, top = static_cast<float>(ih - font_px) / 2;
    // Text with the IME composition shown at the caret.
    std::vector<std::uint32_t> shown(g.text.begin(), g.text.begin() + static_cast<std::ptrdiff_t>(g.caret));
    const auto comp = java::utf8_decode(g.composition);
    shown.insert(shown.end(), comp.begin(), comp.end());
    shown.insert(shown.end(), g.text.begin() + static_cast<std::ptrdiff_t>(g.caret), g.text.end());
    // Measure first (throwaway canvas) to scroll the caret into view.
    std::vector<std::uint8_t> scratch(4, 0);
    const auto stops = java::draw_text(scratch, 1, 1, 0, 0, font_px, g.font, shown, 0);
    const std::size_t caret_i = g.caret + comp.size();
    const float caret_x = stops[std::min(caret_i, stops.size() - 1)];
    const float avail = static_cast<float>(iw) - 2 * pad;
    const float scroll = std::max(0.0f, caret_x - avail);
    java::draw_text(px, iw, ih, pad - scroll, top, font_px, g.font, shown, 0x000000);
    if (!comp.empty()) {   // underline the composition
        const float cx0 = stops[g.caret] + pad - scroll, cx1 = stops[caret_i] + pad - scroll;
        const int uy = static_cast<int>(top) + font_px + static_cast<int>(2 * s);
        fill(static_cast<int>(cx0), uy, static_cast<int>(cx1), uy + std::max(1, static_cast<int>(2 * s)), 0x2050C0);
    }
    if (g.caret_on) {
        const int cx = static_cast<int>(caret_x + pad - scroll);
        fill(cx, static_cast<int>(top), cx + std::max(1, static_cast<int>(2 * s)), static_cast<int>(top) + font_px, 0x000000);
    }
    gles::OverlayImage o;
    o.rgba = img;
    o.w = iw;
    o.h = ih;
    o.version = ++g.version;
    o.x = static_cast<float>(g.x);
    o.y = static_cast<float>(g.y);
    o.dw = static_cast<float>(g.w);
    o.dh = static_cast<float>(g.h);
    gles::set_overlay(gles::kLayerEditBox, o);
}

void touch_changed() {
    g.dirty = true;
    g.caret_on = true;
    g.blink = clock::now();
}
}  // namespace

void open(int x, int y, int w, int h, const std::string& text, const std::string& font, int font_px,
          const std::string& kind, int max_chars) {
    std::lock_guard lk(g_mu);
    // Fall back to a sensible box if the requested one is off-screen or empty.
    const int dw = ndk::design_width();
    if (w < 40 || h < 20 || x < -w || y < -h || x > dw || y > 1280) {
        w = 576;
        h = 100;
        x = (dw - w) / 2;
        y = (1280 - h) / 2;
    }
    g.x = x;
    g.y = y;
    g.w = w;
    g.h = h;
    g.font = font;
    g.px = font_px;
    g.kind = kind;
    g.max_chars = max_chars;
    g.initial = java::utf8_decode(text);
    g.text = g.initial;
    g.caret = g.text.size();
    g.composition.clear();
    g.result = text;
    g.open = true;
    touch_changed();
    LOG_I("text box opened at (%d,%d %dx%d) font \"%s\" %dpx, type %s, max %d: \"%s\"", x, y, w, h, font.c_str(),
          font_px, kind.c_str(), max_chars, text.c_str());
}

bool is_open() {
    std::lock_guard lk(g_mu);
    return g.open;
}

std::string text() {
    std::lock_guard lk(g_mu);
    return g.result;
}

void tick() {
    std::lock_guard lk(g_mu);
    if (g.open && !g.input_on) {
        window::start_text_input({static_cast<float>(g.x), static_cast<float>(g.y), static_cast<float>(g.w),
                                  static_cast<float>(g.h)});
        g.input_on = true;
    } else if (!g.open && g.input_on) {
        window::stop_text_input();
        g.input_on = false;
    }
    if (!g.open) return;
    if (clock::now() - g.blink > std::chrono::milliseconds(530)) {
        g.blink = clock::now();
        g.caret_on = !g.caret_on;
        g.dirty = true;
    }
    if (g.dirty) {
        g.dirty = false;
        render_locked();
    }
}

void on_text(const std::string& utf8) {
    std::lock_guard lk(g_mu);
    if (!g.open) return;
    g.composition.clear();
    for (std::uint32_t cp : java::utf8_decode(utf8)) {
        if (!accepts(cp)) continue;
        if (g.max_chars > 0 && static_cast<int>(g.text.size()) >= g.max_chars) break;
        g.text.insert(g.text.begin() + static_cast<std::ptrdiff_t>(g.caret), cp);
        ++g.caret;
    }
    touch_changed();
}

void on_composition(const std::string& utf8) {
    std::lock_guard lk(g_mu);
    if (!g.open) return;
    g.composition = utf8;
    touch_changed();
}

void on_edit_key(window::EditKey key) {
    std::lock_guard lk(g_mu);
    if (!g.open) return;
    if (!g.composition.empty()) return;   // the IME is using these keys
    switch (key) {
    case window::kEditEnter: close_locked(true); return;
    case window::kEditCancel: close_locked(false); return;
    case window::kEditBackspace:
        if (g.caret > 0) {
            g.text.erase(g.text.begin() + static_cast<std::ptrdiff_t>(g.caret) - 1);
            --g.caret;
        }
        break;
    case window::kEditDelete:
        if (g.caret < g.text.size()) g.text.erase(g.text.begin() + static_cast<std::ptrdiff_t>(g.caret));
        break;
    case window::kEditLeft: if (g.caret > 0) --g.caret; break;
    case window::kEditRight: if (g.caret < g.text.size()) ++g.caret; break;
    case window::kEditHome: g.caret = 0; break;
    case window::kEditEnd: g.caret = g.text.size(); break;
    }
    touch_changed();
}

void on_touch(int action, float gx, float gy) {
    std::lock_guard lk(g_mu);
    if (!g.open || action != 1) return;
    const bool inside = gx >= static_cast<float>(g.x) && gx < static_cast<float>(g.x + g.w) &&
                        gy >= static_cast<float>(g.y) && gy < static_cast<float>(g.y + g.h);
    if (!inside) {
        close_locked(true);   // like tapping outside on the phone: keep what was typed
        return;
    }
    // Click inside: move the caret to the nearest character boundary.
    const int font_px = text_px();
    std::vector<std::uint8_t> scratch(4, 0);
    const auto stops = java::draw_text(scratch, 1, 1, 0, 0, font_px, g.font, g.text, 0);
    const float rel = gx - static_cast<float>(g.x) - 10;
    std::size_t best = 0;
    for (std::size_t i = 1; i < stops.size(); ++i)
        if (std::fabs(stops[i] - rel) < std::fabs(stops[best] - rel)) best = i;
    g.caret = best;
    touch_changed();
}

void on_back() {
    std::lock_guard lk(g_mu);
    if (g.open) close_locked(true);
}

}  // namespace m72::ui::editbox
