#include "ui/launcher.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>

#include "app/lang.h"
#include "core/log.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "platform/platform.h"
#include "platform/window.h"
#include "ui/settings_menu.h"

namespace m72::ui::launcher {

namespace {
using Img = std::vector<std::uint8_t>;
using app::lang::tr;
using app::lang::trf;
using app::slots::Slot;

constexpr std::uint32_t kTop = 0x21173A, kBottom = 0x0A0710, kGold = 0xB08D57, kTitle = 0xE8C98A, kText = 0xC8BDD8,
                        kTextOn = 0xFFF4DC, kDim = 0x8A7F9C, kButton = 0x1A1226, kLine = 0x3A2C4E, kRed = 0xB05050,
                        kRedText = 0xE8A0A0;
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
    float measure(float size, const std::string& s) const {
        Img scratch(4, 0);
        return java::draw_text(scratch, 1, 1, 0, 0, static_cast<int>(size * k), java::kUiFont, java::utf8_decode(s), 0).back() / k;
    }
    void text(float x, float y, float size, const std::string& s, std::uint32_t rgb) {
        java::draw_text(px, w, h, x * k, y * k, static_cast<int>(size * k), java::kUiFont, java::utf8_decode(s), rgb);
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
    // Lines of `s` no wider than `width` ("\n" breaks; "" entries = paragraph gaps). Breaks at spaces,
    // or anywhere in text without spaces (Japanese, long paths).
    std::vector<std::string> wrap(float size, const std::string& s, float width) const {
        std::vector<std::string> out;
        std::size_t p = 0;
        while (p <= s.size()) {
            const std::size_t e = std::min(s.find('\n', p), s.size());
            const std::string para = s.substr(p, e - p);
            p = e + 1;
            if (para.empty()) {
                out.emplace_back();
                continue;
            }
            const auto cps = java::utf8_decode(para);
            std::size_t start = 0;
            while (start < cps.size()) {
                std::size_t end = start, last_space = std::string::npos;
                while (end < cps.size()) {
                    if (cps[end] == ' ') last_space = end;
                    const std::vector<std::uint32_t> piece(cps.begin() + static_cast<std::ptrdiff_t>(start),
                                                           cps.begin() + static_cast<std::ptrdiff_t>(end + 1));
                    if (measure(size, java::utf8_encode(piece)) > width && end > start) break;
                    ++end;
                }
                std::size_t cut = end;
                if (end < cps.size() && last_space != std::string::npos && last_space > start) {
                    cut = last_space;
                } else {   // between characters: closing punctuation stays on the line (、。」 etc.)
                    static const std::u32string kClosing = U"、。，．・：；？！ー"
                                                           U"」』）】〉》ぁぃぅぇ"
                                                           U"ぉっゃゅょァィゥェォ"
                                                           U"ッャュョ…,.:;!?)";
                    while (cut < cps.size() && kClosing.find(static_cast<char32_t>(cps[cut])) != std::u32string::npos) ++cut;
                }
                out.push_back(java::utf8_encode(std::vector<std::uint32_t>(cps.begin() + static_cast<std::ptrdiff_t>(start),
                                                                           cps.begin() + static_cast<std::ptrdiff_t>(cut))));
                start = cut;
                while (start < cps.size() && cps[start] == ' ') ++start;
            }
        }
        return out;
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

// The game's name at the top of every screen.
void draw_title(Canvas& c, float y = 150) {
    c.center(360, y, 92, kGameTitle, kTitle);
    c.center(360, y + 120, 26, tr("Megido 72 for PC"), kDim);
    c.fill(200, y + 180, 520, y + 182, kGold);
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

// ---- input shared by all screens: taps (design space), Back / Enter, the Settings menu, scripts
struct Hit { float x0, y0, x1, y1; int act; int arg; };

std::vector<std::string> g_script;
std::size_t g_step = 0;
int g_wait = 0;

// Runs one frame of a screen: events, scripted steps, redraw when needed, present. `on_tap` gets
// design-space taps, `on_key` Android key codes (4 back, 66 enter). Returns false once the window
// was closed.
bool frame(bool& dirty, const std::function<void()>& draw, const std::function<void(float, float)>& on_tap,
           const std::function<void(int)>& on_key, const std::function<bool()>& done) {
    static window::Rect last{};
    static bool pressed = false;   // press and release may come in different frames
    window::Handlers handlers;
    handlers.touch = [&](int action, float x, float y) {
        if (action == 0) {
            pressed = true;
        } else if (action == 1 && pressed) {
            on_tap(x, y);
            pressed = false;
        }
    };
    handlers.key = [&](int code, bool down) {
        if (down) on_key(code);
    };
    handlers.frame_click = ui::settings_menu::on_click;
    handlers.menu_key = ui::settings_menu::toggle;
    handlers.display_changed = ui::settings_menu::on_display_changed;
    handlers.menu_nav = ui::settings_menu::on_nav;
    if (!window::pump(handlers, 10)) return false;
    std::string shot;
    if (g_wait > 0) --g_wait;
    while (g_wait == 0 && g_step < g_script.size() && !done()) {
        const std::string& s = g_script[g_step++];
        float x = 0, y = 0;
        int n = 0;
        if (std::sscanf(s.c_str(), "wait:%d", &n) == 1) g_wait = n;
        else if (std::sscanf(s.c_str(), "tap:%f:%f", &x, &y) == 2) {
            LOG_I("launcher: scripted tap at (%.0f, %.0f)", x, y);
            if (dirty) draw();
            on_tap(x, y);
        } else if (s == "key:back") on_key(4);
        else if (s == "key:enter") on_key(66);
        else if (s == "menu") ui::settings_menu::toggle();
        else if (std::sscanf(s.c_str(), "mouse:%f:%f", &x, &y) == 2) window::set_test_mouse(x, y);   // window pixels
        else if (std::sscanf(s.c_str(), "click:%f:%f", &x, &y) == 2) {   // window pixels (Settings menu)
            ui::settings_menu::on_click(0, x, y);
            ui::settings_menu::on_click(1, x, y);
        }
        else if (s.rfind("shot:", 0) == 0) {
            shot = s.substr(5);
            break;   // capture this frame before the next step changes it
        }
    }
    const window::Rect lb = window::letterbox_pixels();
    static unsigned lang = app::lang::generation();
    if (lb.w != last.w || lb.h != last.h || app::lang::generation() != lang) {
        last = lb;
        lang = app::lang::generation();
        dirty = true;
    }
    if (dirty && !done()) draw();
    ui::settings_menu::tick();
    gles::present_host(shot);
    return true;
}

int hit_at(const std::vector<Hit>& hits, float x, float y) {
    for (int i = static_cast<int>(hits.size()) - 1; i >= 0; --i) {   // later hits win
        const Hit& h = hits[static_cast<std::size_t>(i)];
        if (x >= h.x0 && x < h.x1 && y >= h.y0 && y < h.y1) return i;
    }
    return -1;
}

// ---- the launcher
enum class Screen { Home, Select };
enum Act { kNone, kNew, kSelect, kQuit, kBack, kPlay, kDelete, kPrev, kNext };
constexpr int kPerPage = 5;

struct State {
    Options opt;
    Screen screen = Screen::Home;
    int page = 0;
    std::vector<Slot> slots;
    unsigned generation = 0;
    std::vector<Hit> hits;
    bool dirty = true;
    Result result;
    bool done = false;
};

void reload(State& st) {
    st.generation = app::slots::generation();
    st.slots = app::slots::list(st.opt.saves_root);
    const int rows = static_cast<int>(st.slots.size());
    st.page = std::clamp(st.page, 0, std::max(0, (rows - 1) / kPerPage));
    if (rows == 0) st.screen = Screen::Home;
    st.dirty = true;
}

void button(Canvas& c, std::vector<Hit>& hits, float x0, float y0, float x1, float y1, const std::string& label,
            const std::string& sub, int act, bool enabled = true, int arg = 0, std::uint32_t border = kGold,
            std::uint32_t text = kTextOn) {
    c.box(x0, y0, x1, y1, enabled ? border : kLine, kButton, 2);
    const float ls = 34, ss = 22;
    const float total = sub.empty() ? ls : ls + 10 + ss;
    const float top = y0 + (y1 - y0 - total) / 2;
    c.center((x0 + x1) / 2, top, ls, c.fit(ls, label, x1 - x0 - 30), enabled ? text : kDim);
    if (!sub.empty()) c.center((x0 + x1) / 2, top + ls + 10, ss, sub, kDim);
    if (enabled) hits.push_back({x0, y0, x1, y1, act, arg});
}

void render_home(Canvas& c, State& st) {
    draw_title(c);
    const int n = static_cast<int>(st.slots.size());
    button(c, st.hits, 100, 500, 620, 630, tr("Start new save"), tr("A new game from the prologue"), kNew);
    std::string sub = n == 0 ? tr("No saves yet") : n == 1 ? tr("1 save") : trf("{0} saves", {std::to_string(n)});
    if (!st.slots.empty()) sub = trf("{0}  \xC2\xB7  last: {1}", {sub, app::slots::shown_label(st.slots.front().label)});
    button(c, st.hits, 100, 670, 620, 800, tr("Select existing save"), sub, kSelect, n > 0);
    button(c, st.hits, 230, 1060, 490, 1140, tr("Quit"), "", kQuit);
    c.center(360, 1200, 20, tr("F1: Settings (import save data)     F11: Fullscreen"), kDim);
}

void render_select(Canvas& c, State& st) {
    c.center(360, 50, 44, tr("Select a save"), kTitle);
    const int rows = static_cast<int>(st.slots.size());
    const int pages = std::max(1, (rows + kPerPage - 1) / kPerPage);
    for (int i = 0; i < kPerPage; ++i) {
        const int idx = st.page * kPerPage + i;
        if (idx >= rows) break;
        const float y0 = 130 + static_cast<float>(i) * 176, y1 = y0 + 162;
        const Slot& s = st.slots[static_cast<std::size_t>(idx)];
        c.box(40, y0, 680, y1, kGold, kButton, 2);
        const std::string label = app::slots::shown_label(s.label);
        c.text(64, y0 + 18, 32, c.fit(32, label, 330), kTextOn);
        c.text(64 + std::min(330.0f, c.measure(32, label)) + 16, y0 + 26, 22, tr(s.imported ? "from phone" : "new game"), kDim);
        std::string who = s.player.empty() ? tr("No progress recorded yet") : s.player;
        if (s.rank > 0) who = trf("{0}    Rank {1}", {who, std::to_string(s.rank)});
        c.text(64, y0 + 66, 26, c.fit(26, who, 470), kText);
        c.text(64, y0 + 112, 22, trf("Last played {0}", {app::slots::format_time(s.last_played)}), kDim);
        st.hits.push_back({40, y0, 680, y1, kPlay, idx});
        // delete button (later hits win over the row)
        const float bx0 = 552, bx1 = 664, by0 = y0 + 50, by1 = y0 + 112;
        c.box(bx0, by0, bx1, by1, kRed, kButton, 2);
        c.center((bx0 + bx1) / 2, by0 + 17, 24, tr("Delete"), kRedText);
        st.hits.push_back({bx0, by0, bx1, by1, kDelete, idx});
    }
    if (pages > 1) {
        const float y0 = 1018, y1 = 1084;
        if (st.page > 0) button(c, st.hits, 40, y0, 220, y1, tr("< Prev"), "", kPrev);
        if (st.page + 1 < pages) button(c, st.hits, 500, y0, 680, y1, tr("Next >"), "", kNext);
        c.center(360, y0 + 20, 26, trf("Page {0} / {1}", {std::to_string(st.page + 1), std::to_string(pages)}), kText);
    }
    button(c, st.hits, 230, 1120, 490, 1200, tr("Back"), "", kBack);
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
    if (!s.player.empty())
        who = s.rank > 0 ? trf(" ({0}, Rank {1})", {s.player, std::to_string(s.rank)}) : trf(" ({0})", {s.player});
    const std::string label = app::slots::shown_label(s.label);
    Dialog d;
    d.heading = tr("Delete save");
    d.text = trf("Delete \"{0}\"{1}?\n\nThe save folder is moved to the {2}.", {label, who, tr(kTrash)});
    d.buttons = {tr("Delete"), tr("Cancel")};
    d.danger = true;
    if (ask(d) != 0) {
        st.dirty = true;
        return;
    }
    if (!app::slots::remove(s, false)) {
        d.text = trf("\"{0}\" could not be moved to the {1}.\n\nDelete it permanently?", {label, tr(kTrash)});
        d.buttons = {tr("Delete permanently"), tr("Cancel")};
        if (ask(d) == 0 && !app::slots::remove(s, true))
            ask({tr("Delete save"), tr("The save could not be deleted."), {}, {tr("OK")}});
    }
    reload(st);
}

void activate(State& st, const Hit& h) {
    switch (h.act) {
    case kNew:
        LOG_I("launcher: start new save");
        choose(st, app::slots::create(st.opt.saves_root, false));
        break;
    case kSelect:
        st.screen = Screen::Select;
        st.page = 0;
        reload(st);
        break;
    case kQuit:
        st.result.quit = true;
        st.done = true;
        break;
    case kBack:
        st.screen = Screen::Home;
        st.dirty = true;
        break;
    case kPlay:
        if (h.arg >= 0 && h.arg < static_cast<int>(st.slots.size())) {
            LOG_I("launcher: continue %s", st.slots[static_cast<std::size_t>(h.arg)].id.c_str());
            choose(st, st.slots[static_cast<std::size_t>(h.arg)]);
        }
        break;
    case kDelete:
        confirm_delete(st, h.arg);
        break;
    case kPrev:
        st.page = std::max(0, st.page - 1);
        st.dirty = true;
        break;
    case kNext:
        ++st.page;
        st.dirty = true;
        break;
    default:
        break;
    }
}
}  // namespace

void set_script(const std::vector<std::string>& steps) {
    g_script = steps;
    g_step = 0;
    g_wait = 0;
}

Result run(const Options& o) {
    State st;
    st.opt = o;
    reload(st);
    window::set_title(kGameTitle);
    auto draw = [&] { render(st); };
    auto tap = [&](float x, float y) {
        const int i = hit_at(st.hits, x, y);
        if (i >= 0) activate(st, st.hits[static_cast<std::size_t>(i)]);
    };
    auto key = [&](int code) {
        if (code == 4 && st.screen == Screen::Select) {
            st.screen = Screen::Home;
            st.dirty = true;
        }
    };
    while (!st.done) {
        if (app::slots::generation() != st.generation) reload(st);   // e.g. a save imported in the Settings menu
        if (!frame(st.dirty, draw, tap, key, [&] { return st.done; })) {
            st.result.quit = true;
            break;
        }
    }
    close();
    return st.result;
}

int ask(const Dialog& d) {
    return ask([&] { return d; });
}

int ask(const std::function<Dialog()>& make) {
    Dialog d = make();
    unsigned lang = app::lang::generation();
    std::vector<Hit> hits;
    bool dirty = true;
    int chosen = -2;
    const int n = static_cast<int>(d.buttons.size());
    auto draw = [&] {
        if (app::lang::generation() != lang) {   // the language was changed in the Settings menu
            lang = app::lang::generation();
            Dialog again = make();
            if (again.buttons.size() == d.buttons.size()) d = std::move(again);
        }
        Canvas c = make_canvas();
        hits.clear();
        draw_title(c);
        float y = 410;
        if (!d.heading.empty()) {
            c.center(360, y, 40, d.heading, kTitle);
            y += 78;
        }
        for (const std::string& line : c.wrap(30, d.text, 600)) {
            if (line.empty()) {
                y += 22;
                continue;
            }
            c.center(360, y, 30, line, kText);
            y += 46;
        }
        if (!d.steps.empty()) {
            y += 30;
            float widest = 0;
            for (const auto& [label, done] : d.steps) widest = std::max(widest, c.measure(30, "\xE2\x9C\x93  " + label));
            for (const auto& [label, done] : d.steps) {
                c.text(360 - widest / 2, y, 30, (done ? "\xE2\x9C\x93  " : "\xE2\x97\x8B  ") + label, done ? kTitle : kDim);
                y += 50;
            }
        }
        // buttons: below the text, kept on screen
        const float bh = 100, gap = 28, total = static_cast<float>(n) * bh + static_cast<float>(std::max(0, n - 1)) * gap;
        float by = std::max(y + 70, 700.0f);
        if (by + total > 1180) by = 1180 - total;
        for (int i = 0; i < n; ++i) {
            const bool secondary = i > 0;   // the first button is the main action
            const bool red = d.danger && i == 0;
            button(c, hits, 100, by, 620, by + bh, d.buttons[static_cast<std::size_t>(i)], "", i, true, 0,
                   red ? kRed : secondary ? kLine : kGold, red ? kRedText : secondary ? kText : kTextOn);
            by += bh + gap;
        }
        publish(c);
        dirty = false;
    };
    // (not at once: the second click of a double-click on what opened the dialog must not answer it)
    const std::int64_t opened = platform::now_ns();
    auto tap = [&](float x, float y) {
        if (platform::now_ns() - opened < 450'000'000) return;
        const int i = hit_at(hits, x, y);
        if (i >= 0) chosen = hits[static_cast<std::size_t>(i)].act;
    };
    auto key = [&](int code) {
        if (n == 0) return;
        if (code == 4) chosen = n - 1;
        else if (code == 66) chosen = 0;
    };
    LOG_I("dialog: %s", (d.heading.empty() ? d.text.substr(0, d.text.find('\n')) : d.heading).c_str());
    while (chosen == -2)
        if (!frame(dirty, draw, tap, key, [&] { return chosen != -2; })) return -1;
    LOG_I("dialog: \"%s\"", d.buttons[static_cast<std::size_t>(chosen)].c_str());
    return chosen;
}

bool progress(const std::string& title, const std::string& detail, float fraction) {
    Canvas c = make_canvas();
    draw_title(c, 380);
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
