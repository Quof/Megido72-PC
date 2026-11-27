#include "ui/launcher.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <memory>

#include "core/log.h"
#include "hle/apk.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "platform/window.h"
#include "ui/settings_menu.h"

namespace m72::ui::launcher {

namespace {
using Img = std::vector<std::uint8_t>;
using app::slots::Slot;

constexpr std::uint32_t kTop = 0x21173A, kBottom = 0x0A0710, kGold = 0xB08D57, kTitle = 0xE8C98A, kText = 0xC8BDD8,
                        kTextOn = 0xFFF4DC, kDim = 0x8A7F9C, kButton = 0x1A1226, kLine = 0x3A2C4E, kRed = 0xB05050;
#ifdef _WIN32
const char kTrash[] = "Recycle Bin";
#else
const char kTrash[] = "Trash";
#endif
const char kGameTitle[] = "\xE3\x83\xA1\xE3\x82\xAE\xE3\x83\x89\xEF\xBC\x97\xEF\xBC\x92";   // メギド７２

// Drawing in the game's 720x1280 design space, rendered at the window's pixel size (sharp).
struct Canvas {
    Img px;
    int w = 1, h = 1;
    float k = 1;   // pixels per design unit

    void fill(float x0, float y0, float x1, float y1, std::uint32_t rgb) {
        const int a = std::max(0, static_cast<int>(x0 * k)), b = std::min(w, static_cast<int>(x1 * k));
        const int c = std::max(0, static_cast<int>(y0 * k)), d = std::min(h, static_cast<int>(y1 * k));
        for (int y = c; y < d; ++y)
            for (int x = a; x < b; ++x) {
                std::uint8_t* p = &px[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4];
                p[0] = static_cast<std::uint8_t>(rgb >> 16);
                p[1] = static_cast<std::uint8_t>(rgb >> 8);
                p[2] = static_cast<std::uint8_t>(rgb);
                p[3] = 255;
            }
    }
    void box(float x0, float y0, float x1, float y1, std::uint32_t border, std::uint32_t inside, float t = 2) {
        const float tt = std::max(t, 1.0f / k);
        fill(x0, y0, x1, y1, border);
        fill(x0 + tt, y0 + tt, x1 - tt, y1 - tt, inside);
    }
    static bool fonts() { return apk::assets().size() > 0; }   // the game's fonts come from its APK
    float measure(float size, const std::string& s) const {
        if (!fonts()) return 0;
        Img scratch(4, 0);
        return java::draw_text(scratch, 1, 1, 0, 0, static_cast<int>(size * k), "", java::utf8_decode(s), 0).back() / k;
    }
    void text(float x, float y, float size, const std::string& s, std::uint32_t rgb) {
        if (fonts()) java::draw_text(px, w, h, x * k, y * k, static_cast<int>(size * k), "", java::utf8_decode(s), rgb);
    }
    void center(float cx, float y, float size, const std::string& s, std::uint32_t rgb) { text(cx - measure(size, s) / 2, y, size, s, rgb); }
    // Shortens s with "..." to fit `width`.
    std::string fit(float size, std::string s, float width) const {
        if (measure(size, s) <= width) return s;
        auto cps = java::utf8_decode(s);
        while (!cps.empty()) {
            cps.pop_back();
            std::string t = java::utf8_encode(cps) + "...";
            if (measure(size, t) <= width) return t;
        }
        return "...";
    }
};

// Background panel: dark gradient with a thin gold double frame (the game window's look).
Canvas make_canvas() {
    const window::Rect lb = window::letterbox_pixels();
    Canvas c;
    c.w = std::max(1, static_cast<int>(lb.w));
    c.h = std::max(1, static_cast<int>(lb.h));
    c.k = static_cast<float>(c.w) / 720.0f;
    c.px.assign(static_cast<std::size_t>(c.w) * static_cast<std::size_t>(c.h) * 4, 255);
    for (int y = 0; y < c.h; ++y) {
        const float t = static_cast<float>(y) / static_cast<float>(c.h);
        auto mix = [&](int sh) {
            const float a = static_cast<float>((kTop >> sh) & 0xFF), b = static_cast<float>((kBottom >> sh) & 0xFF);
            return static_cast<std::uint8_t>(a + (b - a) * t);
        };
        const std::uint8_t r = mix(16), g = mix(8), b = mix(0);
        std::uint8_t* row = &c.px[static_cast<std::size_t>(y) * static_cast<std::size_t>(c.w) * 4];
        for (int x = 0; x < c.w; ++x) {
            row[x * 4 + 0] = r;
            row[x * 4 + 1] = g;
            row[x * 4 + 2] = b;
        }
    }
    auto outline = [&](float m, float t, std::uint32_t col) {
        c.fill(m, m, 720 - m, m + t, col);
        c.fill(m, 1280 - m - t, 720 - m, 1280 - m, col);
        c.fill(m, m, m + t, 1280 - m, col);
        c.fill(720 - m - t, m, 720 - m, 1280 - m, col);
    };
    outline(14, 2, kGold);
    outline(22, 1, 0x5A4630);
    return c;
}

std::uint64_t g_version = 0;
void publish(const Canvas& c) {
    gles::OverlayImage o;
    o.rgba = std::make_shared<const Img>(c.px);
    o.w = c.w;
    o.h = c.h;
    o.version = ++g_version;
    o.x = 0;
    o.y = 0;
    o.dw = 720;
    o.dh = 1280;
    gles::set_overlay(gles::kLayerLauncher, o);
}

enum class Screen { Home, Select };
enum class Act { None, New, Select, Quit, Back, Play, Phone, Delete, Prev, Next };
struct Hit { float x0, y0, x1, y1; Act act; int arg; };
constexpr int kPerPage = 5;

struct State {
    Options opt;
    Screen screen = Screen::Home;
    int page = 0;
    std::vector<Slot> slots;
    bool phone_row = false;   // offer the phone save (no slot continues it yet)
    std::vector<Hit> hits;
    bool dirty = true;
    Result result;
    bool done = false;
};

void reload(State& st) {
    st.slots = app::slots::list(st.opt.saves_root);
    st.phone_row = st.opt.phone_save && std::none_of(st.slots.begin(), st.slots.end(), [](const Slot& s) { return s.imported; });
    const int rows = static_cast<int>(st.slots.size()) + (st.phone_row ? 1 : 0);
    st.page = std::clamp(st.page, 0, std::max(0, (rows - 1) / kPerPage));
    st.dirty = true;
}

void button(Canvas& c, State& st, float x0, float y0, float x1, float y1, const std::string& label, const std::string& sub,
            Act act, bool enabled = true, int arg = 0) {
    c.box(x0, y0, x1, y1, enabled ? kGold : kLine, kButton, 2);
    const float ls = 34, ss = 22;
    const float total = sub.empty() ? ls : ls + 10 + ss;
    const float top = y0 + (y1 - y0 - total) / 2;
    c.center((x0 + x1) / 2, top, ls, label, enabled ? kTextOn : kDim);
    if (!sub.empty()) c.center((x0 + x1) / 2, top + ls + 10, ss, sub, kDim);
    if (enabled) st.hits.push_back({x0, y0, x1, y1, act, arg});
}

void render_home(Canvas& c, State& st) {
    c.center(360, 150, 92, kGameTitle, kTitle);
    c.center(360, 270, 26, "Megido 72 for PC", kDim);
    c.fill(200, 330, 520, 332, kGold);
    const int n = static_cast<int>(st.slots.size()) + (st.phone_row ? 1 : 0);
    button(c, st, 100, 500, 620, 630, "Start new save", "A new game from the prologue", Act::New);
    std::string sub = n == 0 ? "No saves yet" : n == 1 ? "1 save" : std::to_string(n) + " saves";
    if (!st.slots.empty()) sub += "  \xC2\xB7  last: " + st.slots.front().label;
    button(c, st, 100, 670, 620, 800, "Select existing save", sub, Act::Select, n > 0);
    button(c, st, 230, 1060, 490, 1140, "Quit", "", Act::Quit);
    c.center(360, 1200, 20, "F1: Settings     F11: Fullscreen", kDim);
}

void render_select(Canvas& c, State& st) {
    c.center(360, 50, 44, "Select a save", kTitle);
    struct RowInfo { const Slot* slot; };
    std::vector<RowInfo> rows;
    if (st.phone_row) rows.push_back({nullptr});
    for (const Slot& s : st.slots) rows.push_back({&s});
    const int pages = std::max(1, (static_cast<int>(rows.size()) + kPerPage - 1) / kPerPage);
    for (int i = 0; i < kPerPage; ++i) {
        const int idx = st.page * kPerPage + i;
        if (idx >= static_cast<int>(rows.size())) break;
        const float y0 = 130 + static_cast<float>(i) * 176, y1 = y0 + 162;
        const Slot* s = rows[static_cast<std::size_t>(idx)].slot;
        c.box(40, y0, 680, y1, kGold, kButton, 2);
        if (!s) {
            c.text(64, y0 + 18, 32, "Phone save", kTextOn);
            c.text(64, y0 + 66, 26, "Continue the save in your game data folder", kText);
            c.text(64, y0 + 112, 22, "Not played on this PC yet", kDim);
            st.hits.push_back({40, y0, 680, y1, Act::Phone, 0});
            continue;
        }
        const int slot_index = static_cast<int>(s - st.slots.data());
        c.text(64, y0 + 18, 32, c.fit(32, s->label, 330), kTextOn);
        const std::string kind = s->imported ? "from phone" : "new game";
        c.text(64 + std::min(330.0f, c.measure(32, s->label)) + 16, y0 + 26, 22, kind, kDim);
        std::string who = s->player.empty() ? "No progress recorded yet" : s->player;
        if (s->rank > 0) who += "    Rank " + std::to_string(s->rank);
        c.text(64, y0 + 66, 26, c.fit(26, who, 470), kText);
        c.text(64, y0 + 112, 22, "Last played " + app::slots::format_time(s->last_played), kDim);
        st.hits.push_back({40, y0, 680, y1, Act::Play, slot_index});
        // delete button (checked before the row: later hits win)
        const float bx0 = 552, bx1 = 664, by0 = y0 + 50, by1 = y0 + 112;
        c.box(bx0, by0, bx1, by1, kRed, kButton, 2);
        c.center((bx0 + bx1) / 2, by0 + 17, 24, "Delete", 0xE8A0A0);
        st.hits.push_back({bx0, by0, bx1, by1, Act::Delete, slot_index});
    }
    if (pages > 1) {
        const float y0 = 1018, y1 = 1084;
        if (st.page > 0) button(c, st, 40, y0, 220, y1, "< Prev", "", Act::Prev);
        if (st.page + 1 < pages) button(c, st, 500, y0, 680, y1, "Next >", "", Act::Next);
        c.center(360, y0 + 20, 26, "Page " + std::to_string(st.page + 1) + " / " + std::to_string(pages), kText);
    }
    button(c, st, 230, 1120, 490, 1200, "Back", "", Act::Back);
}

void render(State& st) {
    Canvas c = make_canvas();
    st.hits.clear();
    if (st.screen == Screen::Home) render_home(c, st);
    else render_select(c, st);
    publish(c);
    st.dirty = false;
}

void choose(State& st, const Slot& s) {
    st.result.quit = false;
    st.result.slot = s;
    st.done = true;
}

void confirm_delete(State& st, int index) {
    if (index < 0 || index >= static_cast<int>(st.slots.size())) return;
    const Slot s = st.slots[static_cast<std::size_t>(index)];
    std::string who;
    if (!s.player.empty()) who = " (" + s.player + (s.rank > 0 ? ", Rank " + std::to_string(s.rank) : "") + ")";
    const std::string msg = "Delete \"" + s.label + "\"" + who + "?\n\nThe save folder is moved to the " + kTrash +
                            ".\nYour original game data folder is not affected.";
    if (window::message_box("Delete save", msg, {"Delete", "Cancel"}, true, 1) != 0) return;
    if (!app::slots::remove(s, false)) {
        const std::string again = "\"" + s.label + "\" could not be moved to the " + kTrash + ".\n\nDelete it permanently?";
        if (window::message_box("Delete save", again, {"Delete permanently", "Cancel"}, true, 1) != 0) return;
        if (!app::slots::remove(s, true)) window::message_box("Delete save", "The save could not be deleted.", {"OK"}, true);
    }
    reload(st);
}

void activate(State& st, const Hit& h) {
    switch (h.act) {
    case Act::New:
        LOG_I("launcher: start new save");
        choose(st, app::slots::create(st.opt.saves_root, false));
        break;
    case Act::Select:
        st.screen = Screen::Select;
        st.page = 0;
        reload(st);
        break;
    case Act::Quit:
        st.result.quit = true;
        st.done = true;
        break;
    case Act::Back:
        st.screen = Screen::Home;
        st.dirty = true;
        break;
    case Act::Play:
        if (h.arg >= 0 && h.arg < static_cast<int>(st.slots.size())) {
            LOG_I("launcher: continue %s", st.slots[static_cast<std::size_t>(h.arg)].id.c_str());
            choose(st, st.slots[static_cast<std::size_t>(h.arg)]);
        }
        break;
    case Act::Phone: {
        LOG_I("launcher: continue the phone save");
        choose(st, app::slots::create(st.opt.saves_root, true, "Phone save"));
        break;
    }
    case Act::Delete:
        confirm_delete(st, h.arg);
        break;
    case Act::Prev:
        st.page = std::max(0, st.page - 1);
        st.dirty = true;
        break;
    case Act::Next:
        ++st.page;
        st.dirty = true;
        break;
    default:
        break;
    }
}

void click(State& st, float x, float y) {
    for (auto it = st.hits.rbegin(); it != st.hits.rend(); ++it)
        if (x >= it->x0 && x < it->x1 && y >= it->y0 && y < it->y1) {
            const Hit h = *it;
            activate(st, h);
            return;
        }
}
}  // namespace

Result run(const Options& o) {
    State st;
    st.opt = o;
    reload(st);
    window::set_title(kGameTitle);

    window::Handlers handlers;
    float down_x = -1, down_y = -1;
    handlers.touch = [&](int action, float x, float y) {
        if (action == 0) {
            down_x = x;
            down_y = y;
        } else if (action == 1 && down_x >= 0) {
            click(st, x, y);
            down_x = down_y = -1;
        }
    };
    handlers.key = [&](int code, bool down) {
        if (code == 4 && down && st.screen == Screen::Select) {
            st.screen = Screen::Home;
            st.dirty = true;
        }
    };
    handlers.frame_click = ui::settings_menu::on_click;
    handlers.menu_key = ui::settings_menu::toggle;
    handlers.display_changed = ui::settings_menu::on_display_changed;

    window::Rect last{};
    std::size_t step = 0;
    int wait = 0;
    std::string shot;
    while (!st.done) {
        if (!window::pump(handlers, 10)) {
            st.result.quit = true;
            break;
        }
        // scripted input (testing)
        if (wait > 0) --wait;
        while (wait == 0 && step < o.script.size() && !st.done) {
            const std::string& s = o.script[step++];
            float x = 0, y = 0;
            int n = 0;
            if (std::sscanf(s.c_str(), "wait:%d", &n) == 1) wait = n;
            else if (std::sscanf(s.c_str(), "tap:%f:%f", &x, &y) == 2) {
                LOG_I("launcher: scripted tap at (%.0f, %.0f)", x, y);
                if (st.dirty) render(st);
                click(st, x, y);
            } else if (s == "key:back") handlers.key(4, true);
            else if (s.rfind("shot:", 0) == 0) {
                shot = s.substr(5);
                break;   // capture this frame before the next step changes it
            }
        }
        const window::Rect lb = window::letterbox_pixels();
        if (lb.w != last.w || lb.h != last.h) {
            last = lb;
            st.dirty = true;
        }
        if (st.dirty && !st.done) render(st);
        ui::settings_menu::tick();
        gles::present_host(shot);
        shot.clear();
    }
    close();
    return st.result;
}

bool progress(const std::string& title, const std::string& detail, float fraction) {
    Canvas c = make_canvas();
    c.center(360, 380, 92, kGameTitle, kTitle);
    c.fill(200, 510, 520, 512, kGold);
    c.center(360, 590, 32, title, kTextOn);
    if (!detail.empty()) c.center(360, 650, 24, c.fit(24, detail, 600), kDim);
    if (fraction >= 0) {
        const float f = std::clamp(fraction, 0.0f, 1.0f);
        c.box(110, 720, 610, 752, kGold, kButton, 2);
        if (f > 0) c.fill(114, 724, 114 + 492 * f, 748, kTitle);
        char pct[16];
        std::snprintf(pct, sizeof pct, "%d %%", static_cast<int>(f * 100 + 0.5f));
        c.center(360, 772, 24, pct, kText);
    }
    publish(c);
    window::Handlers h;
    h.frame_click = ui::settings_menu::on_click;
    h.menu_key = ui::settings_menu::toggle;
    h.display_changed = ui::settings_menu::on_display_changed;
    const bool open = window::pump(h, 0);
    ui::settings_menu::tick();
    gles::present_host();
    return open;
}

void close() { gles::clear_overlay(gles::kLayerLauncher); }

}  // namespace m72::ui::launcher
