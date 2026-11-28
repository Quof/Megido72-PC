#include "ui/settings_menu.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "app/frame_rate.h"
#include "app/game_bridge.h"
#include "app/game_files.h"
#include "app/save_slots.h"
#include "core/log.h"
#include "hle/android_ndk.h"
#include "hle/audio.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "platform/window.h"

namespace m72::ui::settings_menu {

namespace {
struct Preset { int w, h; const char* label; };
const Preset kPresets[] = {
    {1280, 720, "720p"}, {1600, 900, "900p"}, {1920, 1080, "1080p"}, {2560, 1440, "1440p"}, {3840, 2160, "4K"},
};
const float kRenderScales[] = {0.0f, 1.0f, 1.5f, 2.0f, 3.0f};   // 0 = match the window
const int kFpsChoices[] = {30, 60, 120, 0};                     // 0 = display refresh
const int kMsaaChoices[] = {0, 2, 4, 8};
const char* const kTabs[] = {"Gameplay", "Graphics", "Sound", "Controls", "Saves", "Cheats"};
enum Tab { kGameplay, kGraphics, kSound, kControls, kSaves, kCheats, kTabCount };
const float kCursorSpeeds[] = {550.0f, 900.0f, 1400.0f};

enum class Act { None, Window, Picture, Render, Msaa, Fps, Background, Volume, Mute, Unmute, CursorSpeed, ImportSave,
                 NoRandomGacha, InfiniteSt, HardMode, EventOrder, FreeSopia, StoryMode, Widescreen, MaxAll, UnitList, Close };
enum class Kind { Header, Option, Stepper, Note, Button, Segments };
struct Row {
    Kind kind;
    std::string text;
    bool selected = false;
    Act act = Act::None;
    int arg = 0;
    std::vector<std::string> segs;   // Kind::Segments: choices on one line
    int sel = -1;                    // selected segment
};

// Colours
constexpr std::uint32_t kPanel = 0x140E1E, kGold = 0xB08D57, kTitle = 0xE8C98A, kText = 0xC8BDD8,
                        kTextOn = 0xFFF4DC, kDim = 0x7E7390, kHilite = 0x2E2140, kButton = 0x1A1226;

std::mutex g_mu;
std::string g_path, g_default_bg;
app::Settings g_s;
bool g_open = false, g_dirty = true, g_fs = false;
int g_tab = kGraphics;
int g_pw = 0, g_ph = 0;
float g_k = 1;
// layout in window pixels
float g_bx = 0, g_by = 0, g_bw = 0, g_bh = 0;                  // menu button
float g_px = 0, g_py = 0, g_pwid = 0, g_phgt = 0;             // panel
std::vector<std::pair<float, float>> g_tab_x;                  // tab hit ranges (panel-relative)
float g_tab_y0 = 0, g_tab_y1 = 0;
struct HitRow { float y0, y1; Row row; std::vector<std::pair<float, float>> seg_x; };
app::Settings g_saved;        // settings.ini contents (no command-line overrides)
float g_running_render = 0;   // render scale this session started with (changes apply on restart)
bool g_running_wide = false;  // widescreen this session started with (applies on restart too)
std::vector<HitRow> g_hits;
// Saves page: importing a phone save into a new slot (the folder picker runs without blocking).
std::string g_saves_root, g_pick_start;
bool g_game_running = false;
bool g_import_request = false, g_import_busy = false, g_import_done = false;
std::string g_import_folder;                 // from the picker ("" = cancelled)
std::vector<std::string> g_import_status;    // shown under the button
// Cheats page: commands run by the game patch (app::bridge); the unit picker lists the player's Megido.
std::vector<app::bridge::Unit> g_units;
enum class Cmd { None, MaxAll, ListUnits, MaxUnit };
Cmd g_cmd = Cmd::None;                       // the command waiting for the game's answer
int g_cmd_seq = 0, g_cmd_poll = 0;
std::string g_cmd_status;                    // Cheats page: "Maxing ..." / the game's answer
// The unit picker: a dialog over the window (Cheats > Max a unit's level...), 16 units a page.
bool g_unit_dialog = false;
int g_unit_page = 0, g_pending_unit = 0;
std::string g_dlg_status;
constexpr int kGridCols = 4, kGridRows = 4, kUnitsPerPage = kGridCols * kGridRows;
struct DlgHit { float x0, y0, x1, y1; int kind, id; };   // kind: 0 unit, 1 previous page, 2 next page, 3 close
std::vector<DlgHit> g_dlg_hits;
float g_dx = 0, g_dy = 0, g_dw = 0, g_dh = 0;           // dialog rectangle (window pixels)

std::vector<Row> page_rows() {
    std::vector<Row> r;
    switch (g_tab) {
    case kGraphics: {
        auto seg = [&](Act act, std::vector<std::string> segs, int sel) {
            Row row{Kind::Segments, "", false, act};
            row.segs = std::move(segs);
            row.sel = sel;
            r.push_back(row);
        };
        r.push_back({Kind::Header, "Window   (F11 = fullscreen)"});
        int wsel = g_fs ? 5 : -1;
        std::vector<std::string> wl;
        for (int i = 0; i < static_cast<int>(std::size(kPresets)); ++i) {
            wl.push_back(kPresets[i].label);
            if (!g_fs && g_s.window_w == kPresets[i].w && g_s.window_h == kPresets[i].h) wsel = i;
        }
        wl.push_back("Full");
        seg(Act::Window, wl, wsel);
        r.push_back({Kind::Header, "Game picture"});
        seg(Act::Picture, {"Fit window", "Native 720\xC3\x97" "1280"}, g_s.native_scale ? 1 : 0);
        const bool restart = g_s.render_scale != g_running_render;
        const bool rematch = !restart && g_s.render_scale <= 0 &&
                             std::abs(window::letterbox_pixels().h - static_cast<float>(ndk::screen_height())) > 1;
        r.push_back({Kind::Header, restart   ? "Render resolution   (restart to apply)"
                                   : rematch ? "Render resolution   (restart to re-match)"
                                             : "Render resolution"});
        int rsel = 0;
        for (int i = 0; i < static_cast<int>(std::size(kRenderScales)); ++i)
            if (g_s.render_scale == kRenderScales[i]) rsel = i;
        seg(Act::Render, {"Match", "1\xC3\x97", "1.5\xC3\x97", "2\xC3\x97", "3\xC3\x97"}, rsel);
        r.push_back({Kind::Note, "1\xC3\x97 = original 720\xC3\x97" "1280. Higher = supersampling."});
        r.push_back({Kind::Header, "Anti-aliasing (MSAA)"});
        int msel = 0;
        for (int i = 0; i < static_cast<int>(std::size(kMsaaChoices)); ++i)
            if (g_s.msaa == kMsaaChoices[i]) msel = i;
        seg(Act::Msaa, {"Off", "2\xC3\x97", "4\xC3\x97", "8\xC3\x97"}, msel);
        r.push_back({Kind::Header, "Frame rate"});
        const int hz = window::refresh_rate();
        int fsel = 1;
        for (int i = 0; i < static_cast<int>(std::size(kFpsChoices)); ++i)
            if (g_s.fps == kFpsChoices[i]) fsel = i;
        seg(Act::Fps, {"30", "60", "120", hz > 0 ? std::to_string(hz) + " Hz" : "Display"}, fsel);
        r.push_back({Kind::Header, "Background"});
        seg(Act::Background, {"Artwork", "Black"}, g_s.background == "black" ? 1 : 0);
        break;
    }
    case kSound:
        r.push_back({Kind::Header, "Master volume"});
        r.push_back({Kind::Stepper, std::to_string(g_s.volume) + " %", false, Act::Volume});
        r.push_back({Kind::Option, "Sound on", !g_s.mute, Act::Unmute});
        r.push_back({Kind::Option, "Muted", g_s.mute, Act::Mute});
        r.push_back({Kind::Note, "BGM, effect and voice levels are in the"});
        r.push_back({Kind::Note, "game's own Options menu."});
        break;
    case kControls:
        r.push_back({Kind::Header, "Controller cursor speed"});
        r.push_back({Kind::Option, "Slow", g_s.cursor_speed == 0, Act::CursorSpeed, 0});
        r.push_back({Kind::Option, "Normal", g_s.cursor_speed == 1, Act::CursorSpeed, 1});
        r.push_back({Kind::Option, "Fast", g_s.cursor_speed == 2, Act::CursorSpeed, 2});
        r.push_back({Kind::Header, "Mouse & keyboard"});
        r.push_back({Kind::Note, "Left click: tap (hold to drag)"});
        r.push_back({Kind::Note, "Right click / Esc / Backspace: back"});
        r.push_back({Kind::Note, "F1: this menu    F11: fullscreen"});
        r.push_back({Kind::Note, "Text boxes: Enter OK, Esc cancel"});
        r.push_back({Kind::Header, "Controller"});
        r.push_back({Kind::Note, "Left stick / D-pad: cursor    A: tap"});
        r.push_back({Kind::Note, "B: back    Right stick: swipe"});
        r.push_back({Kind::Note, "Start / B: skip movies"});
        break;
    case kGameplay: {
        r.push_back({Kind::Header, "Summoning"});
        Row row{Kind::Segments, "", false, Act::NoRandomGacha};
        row.segs = {"No Random Gacha", "Normal summons"};
        row.sel = g_s.no_random_gacha ? 0 : 1;
        r.push_back(row);
        if (g_s.no_random_gacha) {
            r.push_back({Kind::Note, "Test mode: one banner instead of the two."});
            r.push_back({Kind::Note, "A free 10-pull for every quest map area or"});
            r.push_back({Kind::Note, "event you finish: 3 new Megido + 7 orbs."});
        } else {
            r.push_back({Kind::Note, "The game's own banners and rates."});
        }
        r.push_back({Kind::Note, "Applies the next time you open Summon."});
        r.push_back({Kind::Header, "No Overleveling Bosses (Hard Mode)"});
        Row hard{Kind::Segments, "", false, Act::HardMode};
        hard.segs = {"Hard Mode", "Off"};
        hard.sel = g_s.hard_mode ? 0 : 1;
        r.push_back(hard);
        r.push_back({Kind::Note, "In every quest, units above its recommended"});
        r.push_back({Kind::Note, "level (\xE6\x8E\xA8\xE5\xA5\xA8Lv) fight at that level, with evolution"});
        r.push_back({Kind::Note, "capped to match. Saved units don't change."});
        r.push_back({Kind::Note, "Applies from the next battle."});
        // One note line only: this page is close to the panel's height limit at 720p-1080p.
        r.push_back({Kind::Header, "Event order"});
        Row events{Kind::Segments, "", false, Act::EventOrder};
        events.segs = {"Story order", "Original"};
        events.sel = g_s.story_event_order ? 0 : 1;
        r.push_back(events);
        r.push_back({Kind::Note, g_s.story_event_order ? "Each event opens after its story chapter."
                                                       : "The game's own order (by release)."});
        r.push_back({Kind::Header, g_s.widescreen != g_running_wide ? "Widescreen   (restart to apply)" : "Widescreen"});
        Row wide{Kind::Segments, "", false, Act::Widescreen};
        wide.segs = {"Widescreen", "Off"};
        wide.sel = g_s.widescreen ? 0 : 1;
        r.push_back(wide);
        r.push_back({Kind::Note, "Test mode: the game fills the whole window."});
        r.push_back({Kind::Note, "3D scenes show more; menus stay in the middle,"});
        r.push_back({Kind::Note, "a little wider. Some screens may look odd."});
        break;
    }
    case kSaves:
        r.push_back({Kind::Header, "Import save data"});
        if (g_saves_root.empty()) {
            r.push_back({Kind::Note, "Available once the game files are set up."});
            break;
        }
        r.push_back({Kind::Button, g_import_busy ? "Choosing a folder..." : "Import save data from your phone...", false,
                     g_import_busy ? Act::None : Act::ImportSave});
        if (g_import_status.empty()) {
            r.push_back({Kind::Note, "Choose the folder copied from your phone:"});
            r.push_back({Kind::Note, "Android/data/com.dena.a12021245/files"});
            r.push_back({Kind::Note, "The save becomes a new save slot."});
        }
        for (const std::string& line : g_import_status) r.push_back({Kind::Note, line});
        break;
    case kCheats: {
        r.push_back({Kind::Header, "Stamina"});
        Row ap{Kind::Segments, "", false, Act::InfiniteSt};
        ap.segs = {"Infinite ST", "Normal"};
        ap.sel = g_s.infinite_st ? 0 : 1;
        r.push_back(ap);
        r.push_back({Kind::Header, "\xE3\x82\xBD\xE3\x83\x94\xE3\x82\xA2 shop"});   // ソピア
        Row sopia{Kind::Segments, "", false, Act::FreeSopia};
        sopia.segs = {"Free", "Normal"};
        sopia.sel = g_s.free_sopia_shop ? 0 : 1;
        r.push_back(sopia);
        if (g_s.free_sopia_shop) r.push_back({Kind::Note, "Buy anything there without spending \xE3\x82\xBD\xE3\x83\x94\xE3\x82\xA2."});
        r.push_back({Kind::Header, "Unit levels"});
        if (!g_game_running) {
            r.push_back({Kind::Note, "Available while playing."});
        } else {
            r.push_back({Kind::Button, "Max all unit levels", false, Act::MaxAll});
            r.push_back({Kind::Button, "Max a unit's level...", false, Act::UnitList});
            if (!g_cmd_status.empty()) r.push_back({Kind::Note, g_cmd_status});
        }
        r.push_back({Kind::Header, "Story Mode"});
        r.push_back({Kind::Option, "Enable Story Mode (Skips Gameplay)", g_s.story_mode, Act::StoryMode});
        r.push_back({Kind::Note, "The game's story reader: every main-story"});
        r.push_back({Kind::Note, "chapter, no battles (your save is unchanged)."});
        r.push_back({Kind::Note, "Off: re-read only the story you've played."});
        r.push_back({Kind::Note, "Cheats only change this PC's save."});
        break;
    }
    default:
        break;
    }
    r.push_back({Kind::Button, "Close   (F1)", false, Act::Close});
    return r;
}

using Img = std::vector<std::uint8_t>;
void fill(Img& px, int w, int h, int x0, int y0, int x1, int y1, std::uint32_t rgb) {
    for (int y = std::max(0, y0); y < std::min(h, y1); ++y)
        for (int x = std::max(0, x0); x < std::min(w, x1); ++x) {
            std::uint8_t* d = &px[(static_cast<std::size_t>(y) * static_cast<std::size_t>(w) + static_cast<std::size_t>(x)) * 4];
            d[0] = static_cast<std::uint8_t>(rgb >> 16);
            d[1] = static_cast<std::uint8_t>(rgb >> 8);
            d[2] = static_cast<std::uint8_t>(rgb);
            d[3] = 255;
        }
}
void boxed(Img& px, int w, int h, std::uint32_t bg, std::uint32_t border, int t) {
    fill(px, w, h, 0, 0, w, h, border);
    fill(px, w, h, t, t, w - t, h - t, bg);
}
float text(Img& px, int w, int h, float x, float y, int size, const std::string& s, std::uint32_t rgb) {
    return java::draw_text(px, w, h, x, y, size, java::kUiFont, java::utf8_decode(s), rgb).back();
}
float measure(int size, const std::string& s) {
    Img scratch(4, 0);
    return java::draw_text(scratch, 1, 1, 0, 0, size, java::kUiFont, java::utf8_decode(s), 0).back();
}

void publish(const Img& px, int w, int h, float x, float y) {
    gles::OverlayImage o;
    o.rgba = std::make_shared<const Img>(px);
    o.w = w;
    o.h = h;
    static std::uint64_t ver = 0;
    o.version = ++ver;
    o.x = x;
    o.y = y;
    o.dw = static_cast<float>(w);
    o.dh = static_cast<float>(h);
    o.screen = true;
    gles::set_overlay(gles::kLayerMenu, o);
}

void render_button() {
    const window::Rect game = window::letterbox_pixels();
    g_bw = 68 * g_k;
    g_bh = 58 * g_k;
    g_bx = static_cast<float>(g_pw) - 20 * g_k - g_bw;
    g_by = 20 * g_k;
    // No room right of the game: hide it (F1 still works). Widescreen: over the game's top right
    // corner, outside the game's menus (they stay in a 3:4 column in the middle).
    const bool wide = g_running_wide && g_game_running && game.w > game.h * 1.2f;
    if (!wide && game.x + game.w > g_bx - 10 * g_k) {
        gles::clear_overlay(gles::kLayerMenu);
        g_bw = g_bh = 0;
        return;
    }
    const int w = static_cast<int>(g_bw), h = static_cast<int>(g_bh), t = std::max(1, static_cast<int>(2 * g_k));
    Img px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    boxed(px, w, h, kButton, kGold, t);
    const int bar_w = static_cast<int>(36 * g_k), bar_h = std::max(2, static_cast<int>(5 * g_k)), gap = static_cast<int>(11 * g_k);
    const int x0 = (w - bar_w) / 2, y0 = h / 2 - bar_h / 2 - gap;
    for (int i = 0; i < 3; ++i) fill(px, w, h, x0, y0 + i * gap, x0 + bar_w, y0 + i * gap + bar_h, 0xE8C98A);
    publish(px, w, h, g_bx, g_by);
}

void render_panel() {
    const std::vector<Row> rows = page_rows();
    const int fs = static_cast<int>(28 * g_k), tab_fs = static_cast<int>(27 * g_k), title_fs = static_cast<int>(40 * g_k);
    const float pad = 22 * g_k, row_h = 46 * g_k, note_h = 36 * g_k, header_h = 50 * g_k;
    // width: tabs, rows
    float tabs_w = 0;
    for (const char* t : kTabs) tabs_w += measure(tab_fs, t) + 26 * g_k;
    float widest = tabs_w;
    for (const Row& r : rows) {
        if (r.kind == Kind::Segments) {
            float sw = 0;
            for (const auto& sg : r.segs) sw += measure(fs, sg) + 34 * g_k;
            widest = std::max(widest, sw + 20 * g_k);
        } else {
            widest = std::max(widest, measure(fs, "\xE2\x97\x8B " + r.text) + 30 * g_k);
        }
    }
    g_pwid = std::max(420 * g_k, widest + 2 * pad);
    float height = pad + title_fs + 18 * g_k + tab_fs + 30 * g_k;
    for (const Row& r : rows) height += r.kind == Kind::Header ? header_h : r.kind == Kind::Note ? note_h : row_h;
    g_phgt = height + pad;
    g_px = static_cast<float>(g_pw) - 20 * g_k - g_pwid;
    g_py = 20 * g_k;
    const int w = static_cast<int>(g_pwid), h = static_cast<int>(g_phgt), t = std::max(1, static_cast<int>(2 * g_k));
    Img px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    boxed(px, w, h, kPanel, kGold, t);
    float y = pad;
    text(px, w, h, pad, y, title_fs, "Settings", kTitle);
    y += title_fs + 18 * g_k;
    // tabs
    g_tab_x.clear();
    g_tab_y0 = y - 6 * g_k;
    g_tab_y1 = y + tab_fs + 14 * g_k;
    float x = pad;
    for (int i = 0; i < kTabCount; ++i) {
        const float tw = measure(tab_fs, kTabs[i]);
        if (i == g_tab) fill(px, w, h, static_cast<int>(x - 8 * g_k), static_cast<int>(g_tab_y0), static_cast<int>(x + tw + 8 * g_k),
                             static_cast<int>(g_tab_y1), kHilite);
        text(px, w, h, x, y, tab_fs, kTabs[i], i == g_tab ? kTitle : kText);
        if (i == g_tab) fill(px, w, h, static_cast<int>(x - 8 * g_k), static_cast<int>(g_tab_y1) - t * 2,
                             static_cast<int>(x + tw + 8 * g_k), static_cast<int>(g_tab_y1), kGold);
        g_tab_x.push_back({x - 13 * g_k, x + tw + 13 * g_k});
        x += tw + 26 * g_k;
    }
    y = g_tab_y1;
    fill(px, w, h, t * 2, static_cast<int>(y), w - t * 2, static_cast<int>(y) + t, 0x3A2C4E);
    y += 16 * g_k;
    // rows
    g_hits.clear();
    for (const Row& r : rows) {
        const float rh = r.kind == Kind::Header ? header_h : r.kind == Kind::Note ? note_h : row_h;
        switch (r.kind) {
        case Kind::Header:
            text(px, w, h, pad, y + rh - 30 * g_k, static_cast<int>(25 * g_k), r.text, kGold);
            break;
        case Kind::Note:
            text(px, w, h, pad + 10 * g_k, y + (rh - 24 * g_k) / 2, static_cast<int>(24 * g_k), r.text, kDim);
            break;
        case Kind::Option: {
            if (r.selected) fill(px, w, h, t * 2, static_cast<int>(y + 3 * g_k), w - t * 2, static_cast<int>(y + rh - 3 * g_k), kHilite);
            const std::string mark = r.selected ? "\xE2\x97\x8F " : "\xE2\x97\x8B ";
            text(px, w, h, pad + 10 * g_k, y + (rh - fs) / 2, fs, mark + r.text, r.selected ? kTextOn : kText);
            break;
        }
        case Kind::Stepper: {   // "-   value   +": left half lowers, right half raises
            fill(px, w, h, t * 2, static_cast<int>(y + 3 * g_k), w - t * 2, static_cast<int>(y + rh - 3 * g_k), kHilite);
            text(px, w, h, pad + 10 * g_k, y + (rh - fs) / 2, fs, "\xEF\xBC\x8D", kTitle);   // full-width minus
            const float vw = measure(fs, r.text);
            text(px, w, h, (static_cast<float>(w) - vw) / 2, y + (rh - fs) / 2, fs, r.text, kTextOn);
            const float aw = measure(fs, "\xEF\xBC\x8B");
            text(px, w, h, static_cast<float>(w) - pad - 10 * g_k - aw, y + (rh - fs) / 2, fs, "\xEF\xBC\x8B", kTitle);   // full-width plus
            break;
        }
        case Kind::Button:
            text(px, w, h, pad + 10 * g_k, y + (rh - fs) / 2, fs, r.text, kText);
            break;
        case Kind::Segments:
            break;   // drawn below
        }
        std::vector<std::pair<float, float>> seg_x;
        if (r.kind == Kind::Segments) {   // [ a ][ b ][ c ]: the selected one highlighted
            float sx = pad;
            for (int i = 0; i < static_cast<int>(r.segs.size()); ++i) {
                const float sw = measure(fs, r.segs[static_cast<std::size_t>(i)]) + 26 * g_k;
                const int x0 = static_cast<int>(sx), x1 = static_cast<int>(sx + sw);
                const int y0 = static_cast<int>(y + 4 * g_k), y1 = static_cast<int>(y + rh - 4 * g_k);
                const bool on = i == r.sel;
                fill(px, w, h, x0, y0, x1, y1, on ? kGold : 0x3A2C4E);
                fill(px, w, h, x0 + t, y0 + t, x1 - t, y1 - t, on ? 0x3A2A52 : kPanel);
                text(px, w, h, sx + 13 * g_k, y + (rh - fs) / 2, fs, r.segs[static_cast<std::size_t>(i)], on ? kTextOn : kText);
                seg_x.push_back({sx, sx + sw});
                sx += sw + 8 * g_k;
            }
        }
        g_hits.push_back({y, y + rh, r, seg_x});
        y += rh;
    }
    publish(px, w, h, g_px, g_py);
}

std::string fit_text(int size, const std::string& s, float width) {
    if (measure(size, s) <= width) return s;
    auto cps = java::utf8_decode(s);
    while (!cps.empty()) {
        cps.pop_back();
        const std::string t = java::utf8_encode(cps) + "...";
        if (measure(size, t) <= width) return t;
    }
    return "...";
}

int unit_pages() { return std::max(1, (static_cast<int>(g_units.size()) + kUnitsPerPage - 1) / kUnitsPerPage); }

// A bordered box in an image (window-pixel coordinates inside it).
void frame_box(Img& px, int w, int h, float x0, float y0, float x1, float y1, std::uint32_t border, std::uint32_t inside, int t) {
    fill(px, w, h, static_cast<int>(x0), static_cast<int>(y0), static_cast<int>(x1), static_cast<int>(y1), border);
    fill(px, w, h, static_cast<int>(x0) + t, static_cast<int>(y0) + t, static_cast<int>(x1) - t, static_cast<int>(y1) - t, inside);
}

void render_unit_dialog() {
    const float k = g_k;
    g_dw = std::min(static_cast<float>(g_pw) - 60 * k, 1120 * k);
    g_dh = std::min(static_cast<float>(g_ph) - 60 * k, 780 * k);
    g_dx = (static_cast<float>(g_pw) - g_dw) / 2;
    g_dy = (static_cast<float>(g_ph) - g_dh) / 2;
    const int w = static_cast<int>(g_dw), h = static_cast<int>(g_dh), t = std::max(1, static_cast<int>(2 * k));
    Img px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    boxed(px, w, h, kPanel, kGold, t);
    g_dlg_hits.clear();
    const float pad = 26 * k;
    const int title_fs = static_cast<int>(36 * k), name_fs = static_cast<int>(24 * k), fs = static_cast<int>(22 * k);
    text(px, w, h, pad, pad, title_fs, "Max a unit's level", kTitle);
    // close (x)
    const float cs = 52 * k, cx0 = static_cast<float>(w) - pad - cs, cy0 = pad - 8 * k;
    frame_box(px, w, h, cx0, cy0, cx0 + cs, cy0 + cs, 0x3A2C4E, kButton, t);
    const float xw = measure(static_cast<int>(34 * k), "\xC3\x97");
    text(px, w, h, cx0 + (cs - xw) / 2, cy0 + (cs - 34 * k) / 2 - 2 * k, static_cast<int>(34 * k), "\xC3\x97", kText);
    g_dlg_hits.push_back({cx0, cy0, cx0 + cs, cy0 + cs, 3, 0});
    float y = pad + title_fs + 12 * k;
    std::string sub = "Click a unit to raise it to its highest evolution and Lv 80.";
    if (!g_units.empty()) sub = std::to_string(g_units.size()) + " units.   " + sub;
    text(px, w, h, pad, y, fs, sub, kDim);
    y += fs + 22 * k;
    // the grid
    const float footer = 64 * k, status_h = 40 * k, gap = 12 * k;
    const float gy1 = static_cast<float>(h) - pad - footer - status_h;
    const float cw = (static_cast<float>(w) - 2 * pad - (kGridCols - 1) * gap) / kGridCols;
    const float ch = (gy1 - y - (kGridRows - 1) * gap) / kGridRows;
    const int pages = unit_pages();
    g_unit_page = std::clamp(g_unit_page, 0, pages - 1);
    if (g_units.empty()) {
        const std::string msg = g_dlg_status.empty() ? "No units." : g_dlg_status;
        text(px, w, h, (static_cast<float>(w) - measure(fs, msg)) / 2, (y + gy1) / 2 - fs / 2.0f, fs, msg, kText);
    }
    static const std::string kRe = "\xEF\xBC\x88Re\xEF\xBC\x89";   // "(Re)" the game patch adds to Regenerate versions
    for (int i = 0; i < kUnitsPerPage; ++i) {
        const int idx = g_unit_page * kUnitsPerPage + i;
        if (idx >= static_cast<int>(g_units.size())) break;
        const app::bridge::Unit& u = g_units[static_cast<std::size_t>(idx)];
        const float x0 = pad + static_cast<float>(i % kGridCols) * (cw + gap);
        const float y0 = y + static_cast<float>(i / kGridCols) * (ch + gap);
        const bool maxed = u.level >= 80, pending = u.id == g_pending_unit;
        frame_box(px, w, h, x0, y0, x0 + cw, y0 + ch, pending ? kTitle : maxed ? kGold : 0x3A2C4E, pending ? kHilite : kButton, t);
        std::string name = u.name, tag;
        if (name.size() > kRe.size() && name.compare(name.size() - kRe.size(), kRe.size(), kRe) == 0) {
            name.resize(name.size() - kRe.size());
            tag = "Re   ";
        }
        const float tx = x0 + 14 * k, ty = y0 + (ch - name_fs - fs - 10 * k) / 2;
        text(px, w, h, tx, ty, name_fs, fit_text(name_fs, name, cw - 28 * k), kTextOn);
        std::string line = pending ? "Maxing..." : maxed ? "Lv 80   MAX" : "Lv " + std::to_string(u.level) + " / " + std::to_string(u.max_level);
        text(px, w, h, tx, ty + name_fs + 10 * k, fs, tag + line, maxed && !pending ? kGold : kDim);
        g_dlg_hits.push_back({x0, y0, x0 + cw, y0 + ch, 0, u.id});
    }
    // status line, then  [<]  Page n / m  [>]
    if (!g_dlg_status.empty() && !g_units.empty())
        text(px, w, h, pad, gy1 + 10 * k, fs, fit_text(fs, g_dlg_status, static_cast<float>(w) - 2 * pad), kText);
    const float fy0 = static_cast<float>(h) - pad - footer + 8 * k, fy1 = static_cast<float>(h) - pad;
    const float bw = 150 * k;
    const bool can_prev = g_unit_page > 0, can_next = g_unit_page + 1 < pages;
    const int arrow_fs = static_cast<int>(26 * k);
    auto nav_button = [&](float x0, const std::string& label, bool enabled, int kind) {
        frame_box(px, w, h, x0, fy0, x0 + bw, fy1, enabled ? kGold : 0x3A2C4E, kButton, t);
        const float lw = measure(arrow_fs, label);
        text(px, w, h, x0 + (bw - lw) / 2, fy0 + (fy1 - fy0 - arrow_fs) / 2, arrow_fs, label, enabled ? kTextOn : kDim);
        if (enabled) g_dlg_hits.push_back({x0, fy0, x0 + bw, fy1, kind, 0});
    };
    nav_button(pad, "\xE2\x97\x80  Prev", can_prev, 1);
    nav_button(static_cast<float>(w) - pad - bw, "Next  \xE2\x96\xB6", can_next, 2);
    const std::string page = "Page " + std::to_string(g_unit_page + 1) + " / " + std::to_string(pages);
    text(px, w, h, (static_cast<float>(w) - measure(fs, page)) / 2, fy0 + (fy1 - fy0 - fs) / 2, fs, page, kText);
    publish(px, w, h, g_dx, g_dy);
}

void close_unit_dialog() {
    g_unit_dialog = false;
    g_pending_unit = 0;
    g_dlg_status.clear();
    g_dirty = true;
}

void render_locked() {
    window::drawable_size(&g_pw, &g_ph);
    g_fs = window::fullscreen();
    g_k = std::clamp(static_cast<float>(g_ph) / 1080.0f, 0.7f, 2.5f);
    if (g_open && g_unit_dialog) render_unit_dialog();
    else if (g_open) render_panel();
    else render_button();
}

// Writes settings.ini: the file's values, with every field the player has changed this session.
app::Settings g_session_start;
void save_changes() {
    app::Settings out = g_saved;
    const app::Settings& b = g_session_start;
    if (g_s.window_w != b.window_w || g_s.window_h != b.window_h) {
        out.window_w = g_s.window_w;
        out.window_h = g_s.window_h;
    }
    if (g_s.fullscreen != b.fullscreen) out.fullscreen = g_s.fullscreen;
    if (g_s.native_scale != b.native_scale) out.native_scale = g_s.native_scale;
    if (g_s.background != b.background) out.background = g_s.background;
    if (g_s.volume != b.volume) out.volume = g_s.volume;
    if (g_s.mute != b.mute) out.mute = g_s.mute;
    if (g_s.cursor_speed != b.cursor_speed) out.cursor_speed = g_s.cursor_speed;
    if (g_s.msaa != b.msaa) out.msaa = g_s.msaa;
    if (g_s.fps != b.fps) out.fps = g_s.fps;
    if (g_s.render_scale != b.render_scale) out.render_scale = g_s.render_scale;
    if (g_s.no_random_gacha != b.no_random_gacha) out.no_random_gacha = g_s.no_random_gacha;
    if (g_s.infinite_st != b.infinite_st) out.infinite_st = g_s.infinite_st;
    if (g_s.hard_mode != b.hard_mode) out.hard_mode = g_s.hard_mode;
    if (g_s.story_event_order != b.story_event_order) out.story_event_order = g_s.story_event_order;
    if (g_s.story_mode != b.story_mode) out.story_mode = g_s.story_mode;
    if (g_s.free_sopia_shop != b.free_sopia_shop) out.free_sopia_shop = g_s.free_sopia_shop;
    if (g_s.widescreen != b.widescreen) out.widescreen = g_s.widescreen;
    app::save_settings(g_path, out);
}

void apply_volume() { audio::set_master_volume(g_s.mute ? 0.0f : static_cast<float>(g_s.volume) / 100.0f); }

void apply_locked(const Row& r, float rel_x, int seg) {
    switch (r.act) {
    case Act::Window:
        if (seg < 0) return;
        if (seg >= static_cast<int>(std::size(kPresets))) {
            g_s.fullscreen = true;
            window::set_fullscreen(true);
        } else {
            g_s.fullscreen = false;
            g_s.window_w = kPresets[seg].w;
            g_s.window_h = kPresets[seg].h;
            window::set_window_size(g_s.window_w, g_s.window_h);
        }
        break;
    case Act::Picture:
        if (seg < 0) return;
        g_s.native_scale = seg == 1;
        window::set_native_scale(g_s.native_scale);
        break;
    case Act::Render:
        if (seg < 0) return;
        g_s.render_scale = kRenderScales[seg];
        break;
    case Act::Msaa:
        if (seg < 0) return;
        g_s.msaa = kMsaaChoices[seg];
        gles::set_msaa(g_s.msaa);
        break;
    case Act::Fps:
        if (seg < 0) return;
        g_s.fps = kFpsChoices[seg];
        app::framerate::set_target(g_s.fps);
        break;
    case Act::Background:
        if (seg < 0) return;
        g_s.background = seg == 1 ? "black" : "default";
        gles::set_background(background_path(g_s.background));
        break;
    case Act::Volume:
        g_s.volume = std::clamp(g_s.volume + (rel_x < 0.5f ? -10 : 10), 0, 100);
        apply_volume();
        break;
    case Act::Mute:
    case Act::Unmute:
        g_s.mute = r.act == Act::Mute;
        apply_volume();
        break;
    case Act::CursorSpeed:
        g_s.cursor_speed = r.arg;
        window::set_cursor_speed(kCursorSpeeds[r.arg]);
        break;
    case Act::NoRandomGacha:
    case Act::InfiniteSt:
    case Act::HardMode:
        if (seg < 0) return;
        (r.act == Act::NoRandomGacha ? g_s.no_random_gacha : r.act == Act::InfiniteSt ? g_s.infinite_st : g_s.hard_mode) = seg == 0;
        app::bridge::write_options(g_s);
        LOG_I("settings: %s %s", r.act == Act::NoRandomGacha ? "no random gacha" : r.act == Act::InfiniteSt ? "infinite ST" : "hard mode",
              seg == 0 ? "on" : "off");
        break;
    case Act::EventOrder:   // the game patch re-reads it; the event list is rebuilt each time it opens
        if (seg < 0) return;
        g_s.story_event_order = seg == 0;
        app::bridge::write_options(g_s);
        LOG_I("settings: event order %s", g_s.story_event_order ? "story" : "original");
        break;
    case Act::FreeSopia:   // the game patch re-reads it about once a second
        if (seg < 0) return;
        g_s.free_sopia_shop = seg == 0;
        app::bridge::write_options(g_s);
        LOG_I("settings: free sopia shop %s", g_s.free_sopia_shop ? "on" : "off");
        break;
    case Act::Widescreen:   // the game's screen shape is fixed while it runs: applies at the next start
        if (seg < 0) return;
        g_s.widescreen = seg == 0;
        LOG_I("settings: widescreen %s (from the next start)", g_s.widescreen ? "on" : "off");
        break;
    case Act::StoryMode:   // a check box: each click flips it
        g_s.story_mode = !g_s.story_mode;
        app::bridge::write_options(g_s);
        LOG_I("settings: story mode %s", g_s.story_mode ? "on" : "off");
        break;
    case Act::MaxAll:
        if (g_cmd_seq > 0) return;   // one command at a time
        g_cmd_seq = app::bridge::send("max_all");
        g_cmd = Cmd::MaxAll;
        g_cmd_status = g_cmd_seq ? "Maxing every unit..." : "";
        g_dirty = true;
        return;
    case Act::UnitList:   // opens the unit picker; the game writes a fresh list, loaded when it answers (tick)
        g_units = app::bridge::units();
        g_unit_dialog = true;
        g_unit_page = 0;
        g_pending_unit = 0;
        g_dlg_status = "Loading your units...";
        if (g_cmd_seq == 0) {
            g_cmd_seq = app::bridge::send("list_units");
            g_cmd = Cmd::ListUnits;
        }
        LOG_I("settings: unit picker opened");
        g_dirty = true;
        return;
    case Act::ImportSave:
        g_import_request = true;   // the picker is opened by tick(), outside this lock
        g_import_status.clear();
        g_dirty = true;
        return;
    case Act::Close:
        g_open = false;
        close_unit_dialog();
        return;
    default:
        return;
    }
    save_changes();
    g_dirty = true;
}
}  // namespace

void init(const std::string& settings_path, const app::Settings& s, const app::Settings& saved,
          const std::string& default_background) {
    std::lock_guard lk(g_mu);
    g_path = settings_path;
    g_s = s;
    g_saved = saved;
    g_session_start = s;
    g_default_bg = default_background;
    g_s.cursor_speed = std::clamp(g_s.cursor_speed, 0, 2);
    g_running_render = s.render_scale;
    g_running_wide = s.widescreen;
    window::set_cursor_speed(kCursorSpeeds[g_s.cursor_speed]);
    apply_volume();
    g_dirty = true;
}

std::string background_path(const std::string& setting) {
    if (setting == "black") return "";
    if (setting.empty() || setting == "default") return g_default_bg;
    return setting;
}

namespace {
// The folder picker's answer: copy the save into a new slot.
void finish_import_locked() {
    g_import_done = false;
    g_import_busy = false;
    g_dirty = true;
    if (g_import_folder.empty()) return;   // cancelled
    std::string files;
    std::string why = app::gamefiles::check_save(g_import_folder, &files);
    app::slots::Slot slot;
    if (why.empty()) why = app::slots::import_save(g_saves_root, files, &slot);
    if (!why.empty()) {
        LOG_W("settings: save import from %s: %s", g_import_folder.c_str(), why.c_str());
        g_import_status = {"No Megido 72 save was found there.", "Choose the files folder from your phone",
                           "(it contains _xxx_user_data)."};
        return;
    }
    g_import_status = {"Imported as \"" + slot.label + "\"."};
    if (g_game_running) {
        g_import_status.push_back("To play it, restart the game and choose it");
        g_import_status.push_back("in Select existing save.");
    } else {
        g_import_status.push_back("It is in Select existing save.");
    }
}
}  // namespace

void set_saves(const std::string& saves_root, const std::string& pick_start) {
    std::lock_guard lk(g_mu);
    g_saves_root = saves_root;
    g_pick_start = pick_start;
    g_dirty = true;
}

namespace {
void start_import_picker() {
    std::string start;
    {
        std::lock_guard lk(g_mu);
        if (!g_import_request || g_import_busy) {
            g_import_request = false;
            return;
        }
        g_import_request = false;
        g_import_busy = true;
        start = g_pick_start;
    }
    LOG_I("settings: import save data - choosing a folder");
    window::pick_folder_async("Select your save data (com.dena.a12021245/files from your phone)", start, [](const std::string& folder) {
        std::lock_guard lk(g_mu);
        g_import_folder = folder;
        g_import_done = true;
    });
}
}  // namespace

void tick() {
    start_import_picker();
    std::lock_guard lk(g_mu);
    if (g_import_done) finish_import_locked();
    // the game's answer to a Cheats command (checked a few times a second)
    if (g_cmd_seq > 0 && ++g_cmd_poll >= 15) {
        g_cmd_poll = 0;
        const std::string answer = app::bridge::result(g_cmd_seq);
        if (!answer.empty()) {
            if (g_cmd == Cmd::MaxAll) {
                g_cmd_status = answer;
            } else {   // the unit picker's list / max: reload the list the game rewrote
                g_units = app::bridge::units();
                g_dlg_status = g_cmd == Cmd::MaxUnit ? answer : "";
                g_pending_unit = 0;
            }
            g_cmd_seq = 0;
            g_cmd = Cmd::None;
            g_dirty = true;
        }
    }
    int pw = 0, ph = 0;
    window::drawable_size(&pw, &ph);
    if (pw != g_pw || ph != g_ph || window::fullscreen() != g_fs) g_dirty = true;
    if (!g_dirty) return;
    g_dirty = false;
    render_locked();
}

bool on_click(int action, float px, float py) {
    std::lock_guard lk(g_mu);
    if (!g_open) {
        const bool on_button = g_bw > 0 && px >= g_bx && px < g_bx + g_bw && py >= g_by && py < g_by + g_bh;
        if (on_button && action == 1) {
            g_open = true;
            g_dirty = true;
            LOG_I("settings: menu opened (%s page)", kTabs[g_tab]);
        }
        return on_button;
    }
    if (action != 1) return true;   // the menu is modal: presses go nowhere else
    if (g_unit_dialog) {
        if (px < g_dx || px >= g_dx + g_dw || py < g_dy || py >= g_dy + g_dh) {
            close_unit_dialog();   // a click outside: back to the Cheats page
            return true;
        }
        const float rx = px - g_dx, ry = py - g_dy;
        for (const DlgHit& h : g_dlg_hits) {
            if (rx < h.x0 || rx >= h.x1 || ry < h.y0 || ry >= h.y1) continue;
            if (h.kind == 3) {
                close_unit_dialog();
            } else if (h.kind == 1 || h.kind == 2) {
                g_unit_page = std::clamp(g_unit_page + (h.kind == 1 ? -1 : 1), 0, unit_pages() - 1);
                g_dirty = true;
            } else if (g_cmd_seq == 0) {   // a unit: max it (one at a time)
                std::string name;
                for (const auto& u : g_units)
                    if (u.id == h.id) name = u.name;
                g_cmd_seq = app::bridge::send("max_unit " + std::to_string(h.id));
                g_cmd = Cmd::MaxUnit;
                g_pending_unit = g_cmd_seq ? h.id : 0;
                g_dlg_status = g_cmd_seq ? "Maxing " + name + "..." : "";
                g_dirty = true;
            }
            break;
        }
        return true;
    }
    const bool inside = px >= g_px && px < g_px + g_pwid && py >= g_py && py < g_py + g_phgt;
    if (!inside) {
        g_open = false;
        g_dirty = true;
        return true;
    }
    const float rx = px - g_px, ry = py - g_py;
    if (ry >= g_tab_y0 && ry < g_tab_y1) {
        for (int i = 0; i < static_cast<int>(g_tab_x.size()); ++i)
            if (rx >= g_tab_x[static_cast<std::size_t>(i)].first && rx < g_tab_x[static_cast<std::size_t>(i)].second) {
                g_tab = i;
                g_dirty = true;
                LOG_I("settings: %s page", kTabs[i]);
            }
        return true;
    }
    for (const HitRow& h : g_hits)
        if (ry >= h.y0 && ry < h.y1) {
            int seg = -1;
            for (int i = 0; i < static_cast<int>(h.seg_x.size()); ++i)
                if (rx >= h.seg_x[static_cast<std::size_t>(i)].first && rx < h.seg_x[static_cast<std::size_t>(i)].second) seg = i;
            apply_locked(h.row, rx / g_pwid, seg);
            break;
        }
    return true;
}

void toggle() {
    std::lock_guard lk(g_mu);
    g_open = !g_open;
    if (!g_open) close_unit_dialog();
    g_dirty = true;
}

bool on_nav(int what) {
    std::lock_guard lk(g_mu);
    if (!g_open || !g_unit_dialog) return false;
    if (what == 0) close_unit_dialog();
    else g_unit_page = std::clamp(g_unit_page + what, 0, unit_pages() - 1);
    g_dirty = true;
    return true;
}

void on_display_changed() {
    std::lock_guard lk(g_mu);
    g_s.fullscreen = window::fullscreen();
    save_changes();
    g_dirty = true;
}

app::Settings current() {
    std::lock_guard lk(g_mu);
    return g_s;
}

void remember_game_files(const std::string& package, const std::string& data) {
    std::lock_guard lk(g_mu);
    g_saved.game_package = g_s.game_package = g_session_start.game_package = package;
    g_saved.game_data = g_s.game_data = g_session_start.game_data = data;
    save_changes();
}

void game_started() {
    std::lock_guard lk(g_mu);
    g_game_running = true;
    g_running_render = g_s.render_scale;
    g_running_wide = g_s.widescreen;
    g_dirty = true;
}

}  // namespace m72::ui::settings_menu
