#include "ui/settings_menu.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "app/frame_rate.h"
#include "app/game_art.h"
#include "app/game_bridge.h"
#include "app/game_files.h"
#include "app/lang.h"
#include "app/save_slots.h"
#include "core/log.h"
#include "hle/android_ndk.h"
#include "hle/audio.h"
#include "hle/egl_gles.h"
#include "hle/java_android.h"
#include "platform/platform.h"
#include "platform/window.h"

namespace m72::ui::settings_menu {

namespace {
using app::lang::tr;
using app::lang::trf;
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
                 NoRandomGacha, InfiniteSt, HardMode, EventOrder, NoGachaPopups, FreeSopia, StoryMode, Screen, Language, HideButton,
                 MaxAll, UnitList,
                 Slot, SlotPage, NewSave, Close };
// Graphics > Screen shape: segment order
const app::Screen kScreens[] = {app::Screen::Widescreen, app::Screen::Tablet, app::Screen::Phone};
// Slot: a save slot (text = its label, segs = {details, id}; selected = the one being played), with a
// Delete button at its right end unless it is the one being played.
enum class Kind { Header, Option, Stepper, Note, Button, Segments, Slot };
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
                        kTextOn = 0xFFF4DC, kDim = 0x7E7390, kHilite = 0x2E2140, kButton = 0x1A1226,
                        kRed = 0xB05050, kRedText = 0xE8A0A0;
#ifdef _WIN32
const char kTrash[] = "Recycle Bin";
#else
const char kTrash[] = "Trash";
#endif

std::mutex g_mu;
std::string g_path;
std::string g_art_dir;           // the game files the artwork was read from
app::game_art::Image g_art;       // the window background "default" stands for (none: black)
app::Settings g_s;
bool g_open = false, g_dirty = true, g_fs = false;
int g_tab = kGraphics;
int g_pw = 0, g_ph = 0;
float g_k = 1;
// layout in window pixels
float g_bx = 0, g_by = 0, g_bw = 0, g_bh = 0;                  // menu button
// Gameplay > Hide settings menu button by default: the button shows only while the mouse is in the
// window's top right corner around it (tick checks; a click there still opens the menu).
bool g_button_hover = false;
bool button_area(float px, float py) {
    return px >= static_cast<float>(g_pw) - 20 * g_k - 68 * g_k - 160 * g_k && py <= 20 * g_k + 58 * g_k + 140 * g_k;
}
float g_px = 0, g_py = 0, g_pwid = 0, g_phgt = 0;             // panel
std::vector<std::pair<float, float>> g_tab_x;                  // tab hit ranges (panel-relative)
float g_tab_y0 = 0, g_tab_y1 = 0;
struct HitRow { float y0, y1; Row row; std::vector<std::pair<float, float>> seg_x; };
app::Settings g_saved;        // settings.ini contents (no command-line overrides)
float g_running_render = 0;   // render scale this session started with (changes apply on restart)
app::Screen g_running_screen = app::Screen::Tablet;   // screen shape this session started with (applies on restart too)
std::vector<HitRow> g_hits;
// Saves page: importing a phone save into a new slot (the folder picker runs without blocking).
std::string g_saves_root, g_pick_start;
bool g_game_running = false;
bool g_import_request = false, g_import_busy = false, g_import_done = false;
std::string g_import_folder;                 // from the picker ("" = cancelled)
std::vector<std::string> g_import_status;    // shown under the button
// Saves page, while playing: the save slots. Another slot, or a new save, becomes the save in use
// and the program restarts into it (the caller polls restart_requested).
std::vector<app::slots::Slot> g_slots;
unsigned g_slots_gen = 0;                    // app::slots::generation() of g_slots
std::string g_playing_slot;                  // this run's slot ("" = a test profile)
int g_slot_page = 0;
std::string g_slot_status;                   // shown under the list
std::atomic<bool> g_restart{false};
constexpr int kSlotsPerPage = 5;
constexpr float kSlotLabelW = 280, kSlotDetailW = 300;   // widest label / details (x g_k)
// Cheats page: commands run by the game patch (app::bridge); the unit picker lists the player's Megido.
std::vector<app::bridge::Unit> g_units;
enum class Cmd { None, MaxAll, ListUnits, MaxUnit };
Cmd g_cmd = Cmd::None;                       // the command waiting for the game's answer
int g_cmd_seq = 0, g_cmd_poll = 0;
std::string g_cmd_status;                    // Cheats page: "Maxing ..." / the game's answer
bool g_max_all = false;                      // this save's "Max all unit levels" switch (kept by the game patch)
// The unit picker: a dialog over the window (Cheats > Max a unit's level...), 16 units a page. Each
// unit is a switch: a click maxes it, another click gives it back the level it had.
bool g_unit_dialog = false;
int g_unit_page = 0, g_pending_unit = 0;
bool g_pending_off = false;                  // the pending unit is being put back (not maxed)
std::string g_dlg_status;
constexpr int kGridCols = 4, kGridRows = 4, kUnitsPerPage = kGridCols * kGridRows;
// kind: 0 unit, 1 previous page, 2 next page, 3 close, 4 / 5 the question's Yes / Cancel
struct DlgHit { float x0, y0, x1, y1; int kind, id; };
// "Are you sure?" before a max switch is turned on: for Max all unit levels, and for the first unit
// maxed each time the unit picker is opened. The same box asks before the Saves page changes to
// another slot, starts a new save or deletes one (permanently when the Recycle Bin did not take it).
enum class Confirm { None, MaxAll, MaxUnit, SwitchSlot, NewSave, DeleteSlot, DeleteSlotForever };
Confirm g_confirm = Confirm::None;
// A question's buttons wake up a moment after it appears (tick), so the second click of a
// double-click on whatever opened it - or on the question before it - does not answer it.
Confirm g_confirm_seen = Confirm::None;
std::int64_t g_confirm_since = 0;
constexpr std::int64_t kQuestionDelayNs = 450'000'000;
int g_confirm_unit = 0;
std::string g_confirm_slot;                  // the slot a Saves question is about (its id)
bool g_unit_confirmed = false;
std::vector<DlgHit> g_dlg_hits;
float g_dx = 0, g_dy = 0, g_dw = 0, g_dh = 0;           // dialog rectangle (window pixels)
std::vector<DlgHit> g_q_hits;                           // the question box (its own layer, over the page or the picker)
float g_qx = 0, g_qy = 0, g_qw = 0, g_qh = 0;

std::vector<Row> page_rows() {
    std::vector<Row> r;
    auto seg = [&](Act act, std::vector<std::string> segs, int sel) {
        Row row{Kind::Segments, "", false, act};
        row.segs = std::move(segs);
        row.sel = sel;
        r.push_back(row);
    };
    auto header = [&](const char* en) { r.push_back({Kind::Header, tr(en)}); };
    auto note = [&](const std::string& text) { r.push_back({Kind::Note, text}); };
    switch (g_tab) {
    case kGraphics: {
        header("Window   (F11 = fullscreen)");
        int wsel = g_fs ? 5 : -1;
        std::vector<std::string> wl;
        for (int i = 0; i < static_cast<int>(std::size(kPresets)); ++i) {
            wl.push_back(kPresets[i].label);
            if (!g_fs && g_s.window_w == kPresets[i].w && g_s.window_h == kPresets[i].h) wsel = i;
        }
        wl.push_back(tr("Full"));
        seg(Act::Window, wl, wsel);
        header(g_s.screen != g_running_screen ? "Screen shape   (restart to apply)" : "Screen shape");
        int ssel = 1;
        for (int i = 0; i < static_cast<int>(std::size(kScreens)); ++i)
            if (g_s.screen == kScreens[i]) ssel = i;
        seg(Act::Screen, {tr("Widescreen"), tr("Tablet"), tr("Phone")}, ssel);
        if (g_s.screen == app::Screen::Widescreen)
            note(tr("This is a beta feature NOT present in the original game. There WILL be graphical glitches due to the "
                    "original game not being designed to show more than a phone slice."));
        header("Game picture");
        // 1:1 size of the shape this session runs with (widescreen: the window's shape)
        seg(Act::Picture, {tr("Fit window"), trf("Native {0}", {g_running_screen == app::Screen::Phone    ? "720\xC3\x97" "1280"
                                                                : g_running_screen == app::Screen::Tablet ? "960\xC3\x97" "1280"
                                                                                                          : "1:1"})},
            g_s.native_scale ? 1 : 0);
        const bool restart = g_s.render_scale != g_running_render;
        const bool rematch = !restart && g_s.render_scale <= 0 &&
                             std::abs(window::letterbox_pixels().h - static_cast<float>(ndk::screen_height())) > 1;
        header(restart   ? "Render resolution   (restart to apply)"
               : rematch ? "Render resolution   (restart to re-match)"
                         : "Render resolution");
        int rsel = 0;
        for (int i = 0; i < static_cast<int>(std::size(kRenderScales)); ++i)
            if (g_s.render_scale == kRenderScales[i]) rsel = i;
        seg(Act::Render, {tr("Match"), "1\xC3\x97", "1.5\xC3\x97", "2\xC3\x97", "3\xC3\x97"}, rsel);
        note(tr("1\xC3\x97 = original 720\xC3\x97" "1280. Higher = supersampling."));
        header("Anti-aliasing (MSAA)");
        int msel = 0;
        for (int i = 0; i < static_cast<int>(std::size(kMsaaChoices)); ++i)
            if (g_s.msaa == kMsaaChoices[i]) msel = i;
        seg(Act::Msaa, {tr("Off"), "2\xC3\x97", "4\xC3\x97", "8\xC3\x97"}, msel);
        header("Frame rate");
        const int hz = window::refresh_rate();
        int fsel = 1;
        for (int i = 0; i < static_cast<int>(std::size(kFpsChoices)); ++i)
            if (g_s.fps == kFpsChoices[i]) fsel = i;
        seg(Act::Fps, {"30", "60", "120", hz > 0 ? std::to_string(hz) + " Hz" : tr("Display")}, fsel);
        header("Background");
        seg(Act::Background, {tr("Artwork"), tr("Black")}, g_s.background == "black" ? 1 : 0);
        break;
    }
    case kSound:
        header("Master volume");
        r.push_back({Kind::Stepper, std::to_string(g_s.volume) + " %", false, Act::Volume});
        r.push_back({Kind::Option, tr("Sound on"), !g_s.mute, Act::Unmute});
        r.push_back({Kind::Option, tr("Muted"), g_s.mute, Act::Mute});
        note(tr("BGM, effect and voice levels are in the game's own Options menu."));
        break;
    case kControls:
        header("Controller cursor speed");
        r.push_back({Kind::Option, tr("Slow"), g_s.cursor_speed == 0, Act::CursorSpeed, 0});
        r.push_back({Kind::Option, tr("Normal"), g_s.cursor_speed == 1, Act::CursorSpeed, 1});
        r.push_back({Kind::Option, tr("Fast"), g_s.cursor_speed == 2, Act::CursorSpeed, 2});
        header("Mouse & keyboard");
        note(tr("Left click: tap (hold to drag)"));
        note(tr("Right click / Esc / Backspace: back"));
        note(tr("F1: this menu    F11: fullscreen"));
        note(tr("Text boxes: Enter OK, Esc cancel"));
        header("Controller");
        note(tr("Left stick / D-pad: cursor    A: tap"));
        note(tr("B: back    Right stick: swipe"));
        note(tr("Start / B: skip movies"));
        break;
    case kGameplay:
        // each language's name in itself, so either can be found from the other
        header("Language / \xE8\xA8\x80\xE8\xAA\x9E");   // 言語
        seg(Act::Language, {"English", "\xE6\x97\xA5\xE6\x9C\xAC\xE8\xAA\x9E"}, app::lang::japanese() ? 1 : 0);   // 日本語
        header("Summoning");
        seg(Act::NoRandomGacha, {tr("No Random Gacha"), tr("Normal summons")}, g_s.no_random_gacha ? 0 : 1);
        header("No Overleveling Bosses (Hard Mode)");
        seg(Act::HardMode, {tr("Hard Mode"), tr("Off")}, g_s.hard_mode ? 0 : 1);
        header("Event order");
        seg(Act::EventOrder, {tr("Story order"), tr("Original")}, g_s.story_event_order ? 0 : 1);
        header("No Gacha Popups");
        seg(Act::NoGachaPopups, {tr("On"), tr("Off")}, g_s.no_gacha_popups ? 0 : 1);
        header("Hide settings menu button by default");
        seg(Act::HideButton, {tr("On"), tr("Off")}, g_s.hide_menu_button ? 0 : 1);
        break;
    case kSaves:
        if (g_saves_root.empty()) {
            header("Import save data");
            note(tr("Available once the game files are set up."));
            break;
        }
        if (g_game_running) {   // the slots: the one being played is marked; a click changes to another
            const int n = static_cast<int>(g_slots.size()), pages = std::max(1, (n + kSlotsPerPage - 1) / kSlotsPerPage);
            g_slot_page = std::clamp(g_slot_page, 0, pages - 1);
            r.push_back({Kind::Header, pages > 1 ? trf("Save slots   (page {0} / {1})",
                                                       {std::to_string(g_slot_page + 1), std::to_string(pages)})
                                                 : tr("Save slots")});
            for (int i = g_slot_page * kSlotsPerPage; i < std::min(n, (g_slot_page + 1) * kSlotsPerPage); ++i) {
                const app::slots::Slot& s = g_slots[static_cast<std::size_t>(i)];
                Row row{Kind::Slot, app::slots::shown_label(s.label), s.id == g_playing_slot, Act::Slot};
                row.segs = {s.player.empty() ? tr(s.imported ? "from phone" : "new game")
                            : s.rank > 0     ? trf("{0}   Rank {1}", {s.player, std::to_string(s.rank)})
                                             : s.player,
                            s.id};
                r.push_back(row);
            }
            if (pages > 1) seg(Act::SlotPage, {tr("\xE2\x97\x80  Prev"), tr("Next  \xE2\x96\xB6")}, -1);
            r.push_back({Kind::Button, tr("Start a new save..."), false, Act::NewSave});
            note(g_slot_status.empty() ? tr("Changing the save restarts the game.") : g_slot_status);
        }
        header("Import save data");
        r.push_back({Kind::Button, g_import_busy ? tr("Choosing a folder...") : tr("Import save data from your phone..."), false,
                     g_import_busy ? Act::None : Act::ImportSave});
        if (g_import_status.empty()) {
            note(tr("Choose the folder copied from your phone:"));
            note("Android/data/com.dena.a12021245/files");
            note(tr("The save becomes a new save slot."));
        }
        for (const std::string& line : g_import_status) note(line);
        break;
    case kCheats:
        header("Stamina");
        seg(Act::InfiniteSt, {tr("Infinite ST"), tr("Normal")}, g_s.infinite_st ? 0 : 1);
        header("\xE3\x82\xBD\xE3\x83\x94\xE3\x82\xA2 shop");   // ソピア
        seg(Act::FreeSopia, {tr("Free"), tr("Normal")}, g_s.free_sopia_shop ? 0 : 1);
        if (g_s.free_sopia_shop) note(tr("Buy anything there without spending \xE3\x82\xBD\xE3\x83\x94\xE3\x82\xA2."));
        header("Unit levels");
        if (!g_game_running) {
            note(tr("Available while playing."));
        } else {
            seg(Act::MaxAll, {tr("Max all unit levels"), tr("Normal")}, g_max_all ? 0 : 1);
            r.push_back({Kind::Button, tr("Max a unit's level..."), false, Act::UnitList});
            if (!g_cmd_status.empty()) note(app::lang::tr_message(g_cmd_status));
        }
        header("Story Viewer");
        r.push_back({Kind::Option, tr("Unlock Story Viewer"), g_s.story_mode, Act::StoryMode});
        note(tr("Unlocks the entire story for reading via the in-game story reader."));
        break;
    default:
        break;
    }
    r.push_back({Kind::Button, tr("Close   (F1)"), false, Act::Close});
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

void publish(const Img& px, int w, int h, float x, float y, int layer = gles::kLayerMenu) {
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
    gles::set_overlay(layer, o);
}

void render_button() {
    const window::Rect game = window::letterbox_pixels();
    g_bw = 68 * g_k;
    g_bh = 58 * g_k;
    g_bx = static_cast<float>(g_pw) - 20 * g_k - g_bw;
    g_by = 20 * g_k;
    // No room right of the game: hide it (F1 still works). Widescreen: over the game's top right
    // corner, outside the game's menus (they stay in a 3:4 column in the middle).
    const bool wide = g_running_screen == app::Screen::Widescreen && g_game_running && game.w > game.h * 1.2f;
    if (!wide && game.x + game.w > g_bx - 10 * g_k) {
        gles::clear_overlay(gles::kLayerMenu);
        g_bw = g_bh = 0;
        return;
    }
    if (g_s.hide_menu_button && !g_button_hover) {   // hidden until the mouse comes near (its spot still opens the menu)
        gles::clear_overlay(gles::kLayerMenu);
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

std::string fit_text(int size, const std::string& s, float width);
std::vector<std::string> wrap_text(int size, const std::string& s, float width);
void frame_box(Img& px, int w, int h, float x0, float y0, float x1, float y1, std::uint32_t border, std::uint32_t inside, int t);

void render_panel() {
    std::vector<Row> rows = page_rows();
    const int fs = static_cast<int>(28 * g_k), tab_fs = static_cast<int>(27 * g_k), title_fs = static_cast<int>(40 * g_k);
    const float pad = 22 * g_k, row_h = 46 * g_k, note_h = 36 * g_k, header_h = 50 * g_k;
    // a save slot's row: "o label   details ..... [Delete]"
    const int slot_fs = static_cast<int>(23 * g_k), del_fs = static_cast<int>(22 * g_k);
    const std::string del_label = tr("Delete"), playing = tr("playing");
    const float del_w = measure(del_fs, del_label) + 24 * g_k;
    auto slot_label = [&](const Row& r) {
        return (r.selected ? "\xE2\x97\x8F " : "\xE2\x97\x8B ") + fit_text(fs, r.text, kSlotLabelW * g_k);
    };
    auto slot_detail = [&](const Row& r) { return fit_text(slot_fs, r.segs.empty() ? "" : r.segs[0], kSlotDetailW * g_k); };
    // width: tabs, rows (notes are wrapped to it)
    float tabs_w = 0;
    for (const char* t : kTabs) tabs_w += measure(tab_fs, tr(t)) + 26 * g_k;
    float widest = tabs_w;
    for (const Row& r : rows) {
        if (r.kind == Kind::Note) {
            continue;
        } else if (r.kind == Kind::Segments) {
            float sw = 0;
            for (const auto& sg : r.segs) sw += measure(fs, sg) + 34 * g_k;
            widest = std::max(widest, sw + 20 * g_k);
        } else if (r.kind == Kind::Slot) {
            widest = std::max(widest, 10 * g_k + measure(fs, slot_label(r)) + 16 * g_k + measure(slot_fs, slot_detail(r)) +
                                          28 * g_k + del_w);
        } else {
            widest = std::max(widest, measure(fs, "\xE2\x97\x8B " + r.text) + 30 * g_k);
        }
    }
    g_pwid = std::max(420 * g_k, widest + 2 * pad);
    {
        const float note_w = g_pwid - 2 * pad - 10 * g_k;
        std::vector<Row> laid;
        for (Row& r : rows) {
            if (r.kind != Kind::Note) {
                laid.push_back(std::move(r));
                continue;
            }
            for (std::string& line : wrap_text(static_cast<int>(24 * g_k), r.text, note_w)) laid.push_back({Kind::Note, std::move(line)});
        }
        rows = std::move(laid);
    }
    float height = pad + title_fs + 18 * g_k + tab_fs + 30 * g_k;
    for (const Row& r : rows) height += r.kind == Kind::Header ? header_h : r.kind == Kind::Note ? note_h : row_h;
    g_phgt = height + pad;
    g_px = static_cast<float>(g_pw) - 20 * g_k - g_pwid;
    g_py = 20 * g_k;
    const int w = static_cast<int>(g_pwid), h = static_cast<int>(g_phgt), t = std::max(1, static_cast<int>(2 * g_k));
    Img px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    boxed(px, w, h, kPanel, kGold, t);
    float y = pad;
    text(px, w, h, pad, y, title_fs, tr("Settings"), kTitle);
    y += title_fs + 18 * g_k;
    // tabs
    g_tab_x.clear();
    g_tab_y0 = y - 6 * g_k;
    g_tab_y1 = y + tab_fs + 14 * g_k;
    float x = pad;
    for (int i = 0; i < kTabCount; ++i) {
        const std::string tab = tr(kTabs[i]);
        const float tw = measure(tab_fs, tab);
        if (i == g_tab) fill(px, w, h, static_cast<int>(x - 8 * g_k), static_cast<int>(g_tab_y0), static_cast<int>(x + tw + 8 * g_k),
                             static_cast<int>(g_tab_y1), kHilite);
        text(px, w, h, x, y, tab_fs, tab, i == g_tab ? kTitle : kText);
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
        case Kind::Slot:
            break;   // drawn below
        }
        std::vector<std::pair<float, float>> seg_x;
        if (r.kind == Kind::Slot) {   // seg_x: its Delete button (the slot being played has none)
            if (r.selected) fill(px, w, h, t * 2, static_cast<int>(y + 3 * g_k), w - t * 2, static_cast<int>(y + rh - 3 * g_k), kHilite);
            const std::string label = slot_label(r);
            text(px, w, h, pad + 10 * g_k, y + (rh - fs) / 2, fs, label, r.selected ? kTextOn : kText);
            text(px, w, h, pad + 10 * g_k + measure(fs, label) + 16 * g_k, y + (rh - static_cast<float>(slot_fs)) / 2, slot_fs,
                 slot_detail(r), kDim);
            const float x1 = static_cast<float>(w) - pad, ty = y + (rh - static_cast<float>(del_fs)) / 2;
            if (r.selected) {
                text(px, w, h, x1 - measure(del_fs, playing), ty, del_fs, playing, kGold);
            } else {
                frame_box(px, w, h, x1 - del_w, y + 6 * g_k, x1, y + rh - 6 * g_k, kRed, kButton, t);
                text(px, w, h, x1 - del_w + 12 * g_k, ty, del_fs, del_label, kRedText);
                seg_x.push_back({x1 - del_w, x1});
            }
        }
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
    text(px, w, h, pad, pad, title_fs, tr("Max a unit's level"), kTitle);
    // close (x)
    const float cs = 52 * k, cx0 = static_cast<float>(w) - pad - cs, cy0 = pad - 8 * k;
    frame_box(px, w, h, cx0, cy0, cx0 + cs, cy0 + cs, 0x3A2C4E, kButton, t);
    const float xw = measure(static_cast<int>(34 * k), "\xC3\x97");
    text(px, w, h, cx0 + (cs - xw) / 2, cy0 + (cs - 34 * k) / 2 - 2 * k, static_cast<int>(34 * k), "\xC3\x97", kText);
    g_dlg_hits.push_back({cx0, cy0, cx0 + cs, cy0 + cs, 3, 0});
    float y = pad + title_fs + 12 * k;
    std::string sub = tr(g_max_all ? "Max all unit levels is on: every unit is maxed."
                                   : "Click a unit to max it (highest evolution, Lv 80); click it again to put it back.");
    if (!g_units.empty()) sub = trf("{0} units.", {std::to_string(g_units.size())}) + "   " + sub;
    const std::string status = app::lang::tr_message(g_dlg_status);   // kept in English (also the game's answers)
    sub = fit_text(fs, sub, static_cast<float>(w) - 2 * pad);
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
        const std::string msg = g_dlg_status.empty() ? tr("No units.") : status;
        text(px, w, h, (static_cast<float>(w) - measure(fs, msg)) / 2, (y + gy1) / 2 - fs / 2.0f, fs, msg, kText);
    }
    static const std::string kRe = "\xEF\xBC\x88Re\xEF\xBC\x89";   // "(Re)" the game patch adds to Regenerate versions
    for (int i = 0; i < kUnitsPerPage; ++i) {
        const int idx = g_unit_page * kUnitsPerPage + i;
        if (idx >= static_cast<int>(g_units.size())) break;
        const app::bridge::Unit& u = g_units[static_cast<std::size_t>(idx)];
        const float x0 = pad + static_cast<float>(i % kGridCols) * (cw + gap);
        const float y0 = y + static_cast<float>(i / kGridCols) * (ch + gap);
        // on: a switch keeps it maxed; natural: it is at its max by itself (nothing to switch)
        const bool natural = u.own_level >= 80, on = (u.switches & 2) != 0 && !natural, pending = u.id == g_pending_unit;
        frame_box(px, w, h, x0, y0, x0 + cw, y0 + ch, pending ? kTitle : on ? kGold : 0x3A2C4E,
                  pending ? kHilite : on ? 0x3A2A52 : kButton, t);
        std::string name = u.name, tag;
        if (name.size() > kRe.size() && name.compare(name.size() - kRe.size(), kRe.size(), kRe) == 0) {
            name.resize(name.size() - kRe.size());
            tag = "Re   ";
        }
        const float tx = x0 + 14 * k, ty = y0 + (ch - name_fs - fs - 10 * k) / 2;
        text(px, w, h, tx, ty, name_fs, fit_text(name_fs, name, cw - 28 * k), kTextOn);
        const std::string line = pending   ? tr(g_pending_off ? "Putting back..." : "Maxing...")
                                 : natural ? std::string("Lv 80   MAX")
                                 : on      ? trf("ON   (was Lv {0})", {std::to_string(u.own_level)})
                                           : "Lv " + std::to_string(u.level) + " / " + std::to_string(u.max_level);
        text(px, w, h, tx, ty + name_fs + 10 * k, fs, fit_text(fs, tag + line, cw - 28 * k), (on || natural) && !pending ? kGold : kDim);
        g_dlg_hits.push_back({x0, y0, x0 + cw, y0 + ch, 0, u.id});
    }
    // status line, then  [<]  Page n / m  [>]
    if (!g_dlg_status.empty() && !g_units.empty())
        text(px, w, h, pad, gy1 + 10 * k, fs, fit_text(fs, status, static_cast<float>(w) - 2 * pad), kText);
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
    nav_button(pad, tr("\xE2\x97\x80  Prev"), can_prev, 1);
    nav_button(static_cast<float>(w) - pad - bw, tr("Next  \xE2\x96\xB6"), can_next, 2);
    const std::string page = trf("Page {0} / {1}", {std::to_string(g_unit_page + 1), std::to_string(pages)});
    text(px, w, h, (static_cast<float>(w) - measure(fs, page)) / 2, fy0 + (fy1 - fy0 - fs) / 2, fs, page, kText);
    publish(px, w, h, g_dx, g_dy);
}

// Lines of `s` no wider than `width`: broken at spaces, or between characters in text without spaces
// (Japanese; a line does not start with closing punctuation such as 、。」).
std::vector<std::string> wrap_text(int size, const std::string& s, float width) {
    auto closing = [](std::uint32_t c) {
        static const std::u32string k = U"、。，．・：；？！ー」』）】〉》ぁぃぅぇぉっゃゅょァィゥェォッャュョ…,.:;!?)";
        return k.find(static_cast<char32_t>(c)) != std::u32string::npos;
    };
    std::vector<std::string> lines;
    const std::vector<std::uint32_t> cps = java::utf8_decode(s);
    std::size_t start = 0;
    while (start < cps.size()) {
        // the longest piece that fits (at least one character)
        std::size_t end = start + 1;
        while (end < cps.size() &&
               measure(size, java::utf8_encode(std::vector<std::uint32_t>(cps.begin() + static_cast<std::ptrdiff_t>(start),
                                                                          cps.begin() + static_cast<std::ptrdiff_t>(end + 1)))) <= width)
            ++end;
        std::size_t cut = end;
        if (end < cps.size()) {
            std::size_t sp = end;
            while (sp > start && cps[sp] != ' ') --sp;
            if (sp > start) {
                cut = sp;   // at the last space
            } else {
                while (cut < cps.size() && closing(cps[cut])) ++cut;   // punctuation stays on the line
            }
        }
        std::size_t e = cut;
        while (e > start && cps[e - 1] == ' ') --e;
        lines.push_back(java::utf8_encode(std::vector<std::uint32_t>(cps.begin() + static_cast<std::ptrdiff_t>(start),
                                                                     cps.begin() + static_cast<std::ptrdiff_t>(e))));
        start = cut;
        while (start < cps.size() && cps[start] == ' ') ++start;
    }
    return lines;
}

// What the question box asks: its subject (small, on top), the question, what happens, the button
// that goes ahead (red when it deletes something).
struct Question {
    std::string what, title, body, yes;
    bool danger = false;
};

Question question_locked() {
    if (g_confirm == Confirm::MaxAll || g_confirm == Confirm::MaxUnit) {
        Question q{tr("Max all unit levels"), tr("Are you sure?"),
                   tr("This will break the game's intended flow and balance significantly."), tr("Yes")};
        if (g_confirm == Confirm::MaxUnit) {
            q.what = tr("Max a unit's level");
            for (const auto& u : g_units)
                if (u.id == g_confirm_unit) q.what += ":   " + u.name;
        }
        return q;
    }
    if (g_confirm == Confirm::NewSave)
        return {tr("Save slots"), tr("Start a new save?"),
                tr("The game restarts with a new game from the prologue, in a new save slot. The save you are playing now is kept."),
                tr("Start")};
    std::string name = g_confirm_slot, who;
    for (const auto& s : g_slots) {
        if (s.id != g_confirm_slot) continue;
        name = app::slots::shown_label(s.label);
        if (!s.player.empty())
            who = s.rank > 0 ? trf("{0}, Rank {1}. ", {s.player, std::to_string(s.rank)}) : trf("{0}. ", {s.player});
    }
    if (g_confirm == Confirm::SwitchSlot)
        return {tr("Save slots"), trf("Change to \"{0}\"?", {name}),
                tr("The game restarts and opens that save. The save you are playing now is kept."), tr("Change")};
    if (g_confirm == Confirm::DeleteSlot)
        return {tr("Save slots"), trf("Delete \"{0}\"?", {name}), who + trf("The save is moved to the {0}.", {tr(kTrash)}),
                tr("Delete"), true};
    return {tr("Save slots"), trf("Delete \"{0}\" permanently?", {name}), trf("It could not be moved to the {0}.", {tr(kTrash)}),
            tr("Delete"), true};
}

// The question before a max switch is turned on, or before the Saves page changes, starts or deletes
// a save: a box in the middle of the window, over the page or the unit picker.
void render_confirm() {
    const float k = g_k, pad = 30 * k;
    const int head_fs = static_cast<int>(24 * k), title_fs = static_cast<int>(38 * k), fs = static_cast<int>(26 * k);
    const int t = std::max(1, static_cast<int>(2 * k));
    const float room = std::min(static_cast<float>(g_pw) - 60 * k, 1000 * k) - 2 * pad;
    const Question q = question_locked();
    const std::string what = fit_text(head_fs, q.what, room);
    const std::string title = fit_text(title_fs, q.title, room);
    const std::vector<std::string> body = wrap_text(fs, q.body, std::min(room, 760 * k));
    const float bw = 190 * k, bh = 58 * k, gap = 20 * k, line_h = static_cast<float>(fs) + 10 * k;
    float inner = std::max({measure(head_fs, what), measure(title_fs, title), 2 * bw + gap});
    for (const std::string& l : body) inner = std::max(inner, measure(fs, l));
    g_qw = inner + 2 * pad;
    g_qh = pad + static_cast<float>(head_fs) + 16 * k + static_cast<float>(title_fs) + 20 * k +
           static_cast<float>(body.size()) * line_h + 24 * k + bh + pad;
    g_qx = (static_cast<float>(g_pw) - g_qw) / 2;
    g_qy = (static_cast<float>(g_ph) - g_qh) / 2;
    const int w = static_cast<int>(g_qw), h = static_cast<int>(g_qh);
    Img px(static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4);
    boxed(px, w, h, kPanel, kGold, t * 2);
    float y = pad;
    text(px, w, h, pad, y, head_fs, what, kGold);
    y += static_cast<float>(head_fs) + 16 * k;
    text(px, w, h, pad, y, title_fs, title, kTitle);
    y += static_cast<float>(title_fs) + 20 * k;
    for (const std::string& l : body) {
        text(px, w, h, pad, y, fs, l, kTextOn);
        y += line_h;
    }
    y += 24 * k - 10 * k;
    g_q_hits.clear();
    auto button = [&](float x0, const std::string& label, bool primary, int kind) {
        const bool red = primary && q.danger;
        frame_box(px, w, h, x0, y, x0 + bw, y + bh, red ? kRed : primary ? kGold : 0x3A2C4E, kButton, t);
        text(px, w, h, x0 + (bw - measure(fs, label)) / 2, y + (bh - static_cast<float>(fs)) / 2, fs, label,
             red ? kRedText : primary ? kTextOn : kText);
        g_q_hits.push_back({x0, y, x0 + bw, y + bh, kind, 0});
    };
    button(static_cast<float>(w) - pad - 2 * bw - gap, q.yes, true, 4);
    button(static_cast<float>(w) - pad - bw, tr("Cancel"), false, 5);
    publish(px, w, h, g_qx, g_qy, gles::kLayerMenuDialog);
}

void close_confirm() {
    if (g_confirm == Confirm::None) return;
    g_confirm = Confirm::None;
    g_confirm_unit = 0;
    g_confirm_slot.clear();
    g_dirty = true;
}

void close_unit_dialog() {
    close_confirm();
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
    if (g_open && g_confirm != Confirm::None) render_confirm();
    else gles::clear_overlay(gles::kLayerMenuDialog);
}

// The max switches: sent to the game patch, which answers once it has changed the units (tick).
void send_max_all_locked(bool on) {
    g_cmd_seq = app::bridge::send(on ? "max_all on" : "max_all off");
    g_cmd = Cmd::MaxAll;
    g_cmd_status = !g_cmd_seq ? "" : on ? "Maxing every unit..." : "Putting the units back...";
    g_dirty = true;
}

void send_max_unit_locked(int id, bool on) {
    std::string name;
    for (const auto& u : g_units)
        if (u.id == id) name = u.name;
    g_cmd_seq = app::bridge::send("max_unit " + std::to_string(id) + (on ? " on" : " off"));
    g_cmd = Cmd::MaxUnit;
    g_pending_unit = g_cmd_seq ? id : 0;
    g_pending_off = !on;
    g_dlg_status = !g_cmd_seq ? "" : on ? "Maxing " + name + "..." : "Putting " + name + " back...";
    g_dirty = true;
}

// A click on a unit in the picker: its switch.
void click_unit_locked(int id) {
    const app::bridge::Unit* u = nullptr;
    for (const auto& x : g_units)
        if (x.id == id) u = &x;
    if (!u) return;
    g_dirty = true;
    if (g_max_all) {
        g_dlg_status = "Max all unit levels is on. Turn it off to switch single units.";
    } else if (u->switches & 1) {
        send_max_unit_locked(id, false);
    } else if (u->own_level >= 80) {
        g_dlg_status = u->name + " is already at its max.";
    } else if (!g_unit_confirmed) {   // asked once each time the picker is opened
        g_confirm = Confirm::MaxUnit;
        g_confirm_unit = id;
    } else {
        send_max_unit_locked(id, true);
    }
}

// The Saves page's list, as it is now.
void refresh_slots_locked() {
    g_slots_gen = app::slots::generation();
    g_slots = g_saves_root.empty() ? std::vector<app::slots::Slot>() : app::slots::list(g_saves_root);
    g_dirty = true;
}

// "Yes" to a Saves page question. Changing to a slot or a new save: it becomes the save in use and
// the program restarts into it.
void answer_slot_locked(Confirm what, const std::string& id) {
    if (g_restart) return;
    auto restart_into = [](const app::slots::Slot& s) {
        app::slots::set_current(g_saves_root, s.id);
        g_slot_status = trf("Restarting into \"{0}\"...", {app::slots::shown_label(s.label)});
        LOG_I("settings: restarting into save slot %s \"%s\"", s.id.c_str(), s.label.c_str());
        g_restart = true;
    };
    if (what == Confirm::NewSave) {
        restart_into(app::slots::create(g_saves_root, false));
        refresh_slots_locked();
        return;
    }
    refresh_slots_locked();
    const auto it = std::find_if(g_slots.begin(), g_slots.end(), [&](const app::slots::Slot& s) { return s.id == id; });
    if (it == g_slots.end() || id == g_playing_slot) {
        g_slot_status = tr("That save is no longer there.");
        return;
    }
    const app::slots::Slot s = *it;
    if (what == Confirm::SwitchSlot) {
        restart_into(s);
        return;
    }
    const bool forever = what == Confirm::DeleteSlotForever;
    const std::string label = app::slots::shown_label(s.label);
    if (app::slots::remove(s, forever)) {
        g_slot_status = forever ? trf("\"{0}\" was deleted.", {label}) : trf("\"{0}\" was moved to the {1}.", {label, tr(kTrash)});
    } else if (!forever) {   // no Recycle Bin for it: ask again
        g_confirm = Confirm::DeleteSlotForever;
        g_confirm_slot = id;
    } else {
        g_slot_status = trf("\"{0}\" could not be deleted.", {label});
    }
    refresh_slots_locked();
}

// The question's answer.
void answer_confirm_locked(bool yes) {
    const Confirm what = g_confirm;
    const int unit = g_confirm_unit;
    const std::string slot = g_confirm_slot;
    close_confirm();
    if (!yes) return;
    if (what != Confirm::MaxAll && what != Confirm::MaxUnit) {
        answer_slot_locked(what, slot);
        return;
    }
    if (g_cmd_seq > 0) return;
    if (what == Confirm::MaxAll) {
        send_max_all_locked(true);
    } else if (what == Confirm::MaxUnit) {
        g_unit_confirmed = true;
        send_max_unit_locked(unit, true);
    }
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
    if (g_s.no_gacha_popups != b.no_gacha_popups) out.no_gacha_popups = g_s.no_gacha_popups;
    if (g_s.hide_menu_button != b.hide_menu_button) out.hide_menu_button = g_s.hide_menu_button;
    if (g_s.screen != b.screen) out.screen = g_s.screen;
    if (g_s.language != b.language) out.language = g_s.language;
    app::save_settings(g_path, out);
}

void apply_volume() { audio::set_master_volume(g_s.mute ? 0.0f : static_cast<float>(g_s.volume) / 100.0f); }
// The window background: "default" = artwork from the game's files (black until they are known),
// "black", or the path of an image file.
void apply_background() {
    if (g_s.background == "black") gles::set_background("");
    else if (g_s.background.empty() || g_s.background == "default") gles::set_background_image(g_art.w, g_art.h, g_art.rgba);
    else gles::set_background(g_s.background);
}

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
        apply_background();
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
    case Act::NoGachaPopups:   // the game patch re-reads it about once a second
        if (seg < 0) return;
        g_s.no_gacha_popups = seg == 0;
        app::bridge::write_options(g_s);
        LOG_I("settings: no gacha popups %s", g_s.no_gacha_popups ? "on" : "off");
        break;
    case Act::FreeSopia:   // the game patch re-reads it about once a second
        if (seg < 0) return;
        g_s.free_sopia_shop = seg == 0;
        app::bridge::write_options(g_s);
        LOG_I("settings: free sopia shop %s", g_s.free_sopia_shop ? "on" : "off");
        break;
    case Act::Screen:   // the game's screen shape is fixed while it runs: applies at the next start
        if (seg < 0 || seg >= static_cast<int>(std::size(kScreens))) return;
        g_s.screen = kScreens[seg];
        LOG_I("settings: screen shape %s (from the next start)",
              g_s.screen == app::Screen::Widescreen ? "widescreen" : g_s.screen == app::Screen::Phone ? "phone" : "tablet");
        break;
    case Act::Language:   // this program's own screens change at once (the game itself is always Japanese)
        if (seg < 0) return;
        g_s.language = seg == 1 ? "japanese" : "english";
        app::lang::set(seg == 1 ? app::lang::Lang::Japanese : app::lang::Lang::English);
        g_slot_status.clear();     // (messages made in the other language)
        g_import_status.clear();
        LOG_I("settings: language %s", g_s.language.c_str());
        break;
    case Act::HideButton:   // applies when the menu closes (tick shows the button while the mouse is near it)
        if (seg < 0) return;
        g_s.hide_menu_button = seg == 0;
        LOG_I("settings: hide the menu button %s", g_s.hide_menu_button ? "on" : "off");
        break;
    case Act::StoryMode:   // a check box: each click flips it
        g_s.story_mode = !g_s.story_mode;
        app::bridge::write_options(g_s);
        LOG_I("settings: unlock story viewer %s", g_s.story_mode ? "on" : "off");
        break;
    case Act::MaxAll:   // a switch kept with the save: on asks first, off puts every unit back
        if (seg < 0 || g_cmd_seq > 0 || (seg == 0) == g_max_all) return;   // one command at a time
        if (seg == 0) g_confirm = Confirm::MaxAll;
        else send_max_all_locked(false);
        g_dirty = true;
        return;
    case Act::UnitList:   // opens the unit picker; the game writes a fresh list, loaded when it answers (tick)
        g_units = app::bridge::units();
        g_unit_dialog = true;
        g_unit_confirmed = false;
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
    case Act::Slot: {   // a click on another slot changes to it, on its Delete button removes it: both ask first
        const std::string id = r.segs.size() > 1 ? r.segs[1] : "";
        if (g_restart || id.empty()) return;
        g_dirty = true;
        if (id == g_playing_slot) {
            g_slot_status = trf("You are playing \"{0}\".", {r.text});
            return;
        }
        g_confirm = seg == 0 ? Confirm::DeleteSlot : Confirm::SwitchSlot;
        g_confirm_slot = id;
        return;
    }
    case Act::SlotPage:   // (clamped when the page is drawn)
        if (seg < 0) return;
        g_slot_page += seg == 0 ? -1 : 1;
        g_dirty = true;
        return;
    case Act::NewSave:
        if (g_restart) return;
        g_confirm = Confirm::NewSave;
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

void init(const std::string& settings_path, const app::Settings& s, const app::Settings& saved) {
    std::lock_guard lk(g_mu);
    g_path = settings_path;
    g_s = s;
    g_saved = saved;
    g_session_start = s;
    g_s.cursor_speed = std::clamp(g_s.cursor_speed, 0, 2);
    g_running_render = s.render_scale;
    g_running_screen = s.screen;
    window::set_cursor_speed(kCursorSpeeds[g_s.cursor_speed]);
    apply_volume();
    apply_background();
    g_dirty = true;
}

void set_game_art(const std::string& data_dir) {
    {
        std::lock_guard lk(g_mu);
        if (data_dir.empty() || data_dir == g_art_dir) return;
        g_art_dir = data_dir;
    }
    app::game_art::Image art = app::game_art::window_background(data_dir);   // ~0.1 s, outside the lock
    std::lock_guard lk(g_mu);
    g_art = std::move(art);
    apply_background();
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
        g_import_status = {tr("No Megido 72 save was found there."),
                           tr("Choose the files folder from your phone (it contains _xxx_user_data).")};
        return;
    }
    g_import_status = {trf("Imported as \"{0}\".", {app::slots::shown_label(slot.label)})};
    if (g_game_running) g_import_status.push_back(tr("Choose it under Save slots to play it."));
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
    window::pick_folder_async(tr("Select your save data (com.dena.a12021245/files from your phone)"), start, [](const std::string& folder) {
        std::lock_guard lk(g_mu);
        g_import_folder = folder;
        g_import_done = true;
    });
}
}  // namespace

void tick() {
    start_import_picker();
    std::lock_guard lk(g_mu);
    if (g_confirm != g_confirm_seen) {
        g_confirm_seen = g_confirm;
        g_confirm_since = platform::now_ns();
    }
    if (g_import_done) finish_import_locked();
    if (g_game_running && app::slots::generation() != g_slots_gen) refresh_slots_locked();   // e.g. a save was imported
    // the game's answer to a Cheats command (checked a few times a second)
    if (g_cmd_seq > 0 && ++g_cmd_poll >= 15) {
        g_cmd_poll = 0;
        const std::string answer = app::bridge::result(g_cmd_seq);
        if (!answer.empty()) {
            g_max_all = app::bridge::max_all();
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
    if (g_s.hide_menu_button && !g_open) {   // the hidden button: shown while the mouse is near it
        float mx = 0, my = 0;
        const bool hover = window::mouse_pixels(&mx, &my) && button_area(mx, my);
        if (hover != g_button_hover) {
            g_button_hover = hover;
            g_dirty = true;
        }
    }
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
            if (g_game_running) refresh_slots_locked();   // the players' names and ranks as they are now
            LOG_I("settings: menu opened (%s page)", kTabs[g_tab]);
        }
        return on_button;
    }
    if (action != 1) return true;   // the menu is modal: presses go nowhere else
    if (g_confirm != Confirm::None) {   // the question: Yes; Cancel or a click outside the box = no
        if (g_confirm != g_confirm_seen || platform::now_ns() - g_confirm_since < kQuestionDelayNs) return true;
        const float rx = px - g_qx, ry = py - g_qy;
        int kind = rx < 0 || rx >= g_qw || ry < 0 || ry >= g_qh ? 5 : 0;
        for (const DlgHit& h : g_q_hits)
            if (rx >= h.x0 && rx < h.x1 && ry >= h.y0 && ry < h.y1) kind = h.kind;
        if (kind == 0) return true;   // on the box itself
        LOG_I("settings: question \"%s\": %s", question_locked().title.c_str(), kind == 4 ? "yes" : "cancelled");
        answer_confirm_locked(kind == 4);
        return true;
    }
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
            } else if (g_cmd_seq == 0) {   // a unit: its max switch (one command at a time)
                click_unit_locked(h.id);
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
    else if (g_game_running) refresh_slots_locked();
    g_dirty = true;
}

bool on_nav(int what) {
    std::lock_guard lk(g_mu);
    if (g_open && g_confirm != Confirm::None) {   // the question: Esc = Cancel, paging keys go nowhere
        if (what == 0) close_confirm();
        return true;
    }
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
    g_max_all = app::bridge::max_all();
    g_running_render = g_s.render_scale;
    g_running_screen = g_s.screen;
    refresh_slots_locked();
    g_dirty = true;
}

void set_playing_slot(const std::string& id) {
    std::lock_guard lk(g_mu);
    g_playing_slot = id;
    g_dirty = true;
}

bool restart_requested() { return g_restart.load(); }

}  // namespace m72::ui::settings_menu
