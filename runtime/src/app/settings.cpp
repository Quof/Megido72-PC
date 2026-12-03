#include "app/settings.h"

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <sstream>
#include <string>

#include "core/log.h"
#include "platform/platform.h"

namespace m72::app {

namespace {
std::string trim(const std::string& s) {
    const auto a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    const auto b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}
}  // namespace

Settings load_settings(const std::string& path) {
    Settings s;
    std::FILE* f = platform::fopen_utf8(path, "rb");
    if (!f) return s;
    std::string text;
    char buf[4096];
    for (std::size_t n; (n = std::fread(buf, 1, sizeof buf, f)) > 0;) text.append(buf, n);
    std::fclose(f);
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        // paths: everything after '=' (they may contain '#' or ';')
        if (const auto eq = line.find('='); eq != std::string::npos) {
            const std::string k = trim(line.substr(0, eq));
            if (k == "game_package" || k == "game_data") {
                (k == "game_package" ? s.game_package : s.game_data) = trim(line.substr(eq + 1));
                continue;
            }
        }
        line = trim(line.substr(0, line.find_first_of("#;")));
        const auto eq = line.find('=');
        if (eq == std::string::npos) continue;
        const std::string k = trim(line.substr(0, eq)), v = trim(line.substr(eq + 1));
        if (k == "window") {
            int w = 0, h = 0;
            if (std::sscanf(v.c_str(), "%dx%d", &w, &h) == 2 && w >= 320 && h >= 240) {
                s.window_w = w;
                s.window_h = h;
            }
        } else if (k == "fullscreen") s.fullscreen = v == "1" || v == "yes" || v == "true";
        else if (k == "scale") s.native_scale = v == "native";
        else if (k == "background" && !v.empty()) s.background = v;
        else if (k == "volume") s.volume = std::max(0, std::min(100, std::atoi(v.c_str())));
        else if (k == "mute") s.mute = v == "1" || v == "yes" || v == "true";
        else if (k == "cursor_speed") s.cursor_speed = v == "slow" ? 0 : v == "fast" ? 2 : 1;
        else if (k == "msaa") s.msaa = std::max(0, std::min(8, std::atoi(v.c_str())));
        else if (k == "fps") s.fps = v == "display" ? 0 : std::max(30, std::min(240, std::atoi(v.c_str())));
        else if (k == "render_scale") s.render_scale = v == "match" ? 0.0f : std::max(1.0f, std::min(3.0f, static_cast<float>(std::atof(v.c_str()))));
        else if (k == "screen") s.screen = v == "widescreen" ? Screen::Widescreen : v == "phone" ? Screen::Phone : Screen::Tablet;
        else if (k == "widescreen" && (v == "1" || v == "yes" || v == "true")) s.screen = Screen::Widescreen;   // older files
        else if (k == "language") s.language = v == "japanese" || v == "ja" ? "japanese" : v == "english" || v == "en" ? "english" : "auto";
        else if (k == "no_random_gacha") s.no_random_gacha = !(v == "0" || v == "no" || v == "false");
        else if (k == "infinite_st") s.infinite_st = !(v == "0" || v == "no" || v == "false");
        else if (k == "hard_mode") s.hard_mode = v == "1" || v == "yes" || v == "true";
        else if (k == "event_order") s.story_event_order = v == "story";
        else if (k == "story_mode") s.story_mode = v == "1" || v == "yes" || v == "true";
        else if (k == "free_sopia_shop") s.free_sopia_shop = v == "1" || v == "yes" || v == "true";
        else if (k == "no_gacha_popups") s.no_gacha_popups = v == "1" || v == "yes" || v == "true";
        else if (k == "hide_menu_button") s.hide_menu_button = v == "1" || v == "yes" || v == "true";
    }
    LOG_I("settings: %s", path.c_str());
    return s;
}

// printf onto the end of a string
static void addf(std::string& out, const char* fmt, ...) {
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    const int n = std::vsnprintf(nullptr, 0, fmt, ap);
    va_end(ap);
    if (n > 0) {
        const std::size_t at = out.size();
        out.resize(at + static_cast<std::size_t>(n) + 1);
        std::vsnprintf(out.data() + at, static_cast<std::size_t>(n) + 1, fmt, ap2);
        out.resize(at + static_cast<std::size_t>(n));
    }
    va_end(ap2);
}

void save_settings(const std::string& path, const Settings& s) {
    std::string f;   // the whole file, then written in one step: a crash never leaves it empty
    addf(f,
                 "# m72host settings (also in the game window: the menu button top right or F1; F11 = fullscreen)\n"
                 "window = %dx%d        # 1280x720, 1600x900, 1920x1080, 2560x1440, 3840x2160 or any WxH\n"
                 "fullscreen = %s\n"
                 "scale = %s             # fit = fill the window height; native = the game's own size (1:1)\n"
                 "background = %s       # default, black, or the path of a PNG/JPG image\n"
                 "volume = %d                # master volume 0-100 (the game's own BGM/SE/voice settings apply too)\n"
                 "mute = %s\n"
                 "cursor_speed = %s        # controller cursor: slow, normal, fast\n"
                 "msaa = %d                  # anti-aliasing: 0 (off), 2, 4, 8 samples\n"
                 "fps = %s                  # 30 (original), 60, 120, or display (vsync at the display's refresh rate)\n"
                 "render_scale = %s         # match (draw at the on-screen size, sharpest text) or 1, 1.5, 2, 3 (x 720x1280); applies at start\n"
                 "screen = %s            # tablet (3:4, the game's tablet layout), phone (the original 720x1280), or\n"
                 "                            # widescreen (beta: the game fills the whole window); applies at start\n"
                 "language = %s            # this program's own screens: english, japanese, or auto (the system's\n"
                 "                            # language); the game itself is always Japanese\n",
                 s.window_w, s.window_h, s.fullscreen ? "yes" : "no", s.native_scale ? "native" : "fit",
                 s.background.c_str(), s.volume, s.mute ? "yes" : "no",
                 s.cursor_speed == 0 ? "slow" : s.cursor_speed == 2 ? "fast" : "normal", s.msaa,
                 s.fps == 0 ? "display" : std::to_string(s.fps).c_str(),
                 s.render_scale <= 0 ? "match" : std::to_string(s.render_scale).substr(0, 3).c_str(),
                 s.screen == Screen::Widescreen ? "widescreen" : s.screen == Screen::Phone ? "phone" : "tablet",
                 s.language == "japanese" || s.language == "english" ? s.language.c_str() : "auto");
    addf(f,
                 "# Test modes\n"
                 "no_random_gacha = %s      # one summon banner: a free 10-pull (3 new Megido + 7 orbs) per completed quest map area / event\n"
                 "infinite_st = %s          # stamina (ST) is never used up\n"
                 "hard_mode = %s             # No Overleveling Bosses: units above a quest's recommended level fight at it\n"
                 "event_order = %s      # story = events listed in the main story's timeline, each opening once the chapter it\n"
                 "                            # comes after is cleared (events already started stay open); original = the game's own\n"
                 "story_mode = %s            # Unlock Story Viewer: the quest map's story list has every main-story chapter (read ahead); game and save unchanged\n"
                 "free_sopia_shop = %s       # the Sopia shop (from the summon screen) takes no Sopia; prices stay on show\n"
                 "no_gacha_popups = %s       # No Gacha Popups: no red badges on buttons, no first-time tutorial popups\n"
                 "hide_menu_button = %s      # the Settings menu button (top right) shows only while the mouse is near it\n",
                 s.no_random_gacha ? "yes" : "no", s.infinite_st ? "yes" : "no", s.hard_mode ? "yes" : "no",
                 s.story_event_order ? "story" : "original", s.story_mode ? "yes" : "no", s.free_sopia_shop ? "yes" : "no",
                 s.no_gacha_popups ? "yes" : "no", s.hide_menu_button ? "yes" : "no");
    addf(f,
                 "# Your Megido 72 files when they are not next to the program (chosen on first start; empty = search\n"
                 "# the program's folder). game_package: the 2.0.1 XAPK / APKS / APKM, a merged APK, or split APKs\n"
                 "# joined with | (main APK first); game_data: Android/data/com.dena.a12021245/files\n"
                 "game_package = %s\n"
                 "game_data = %s\n",
                 s.game_package.c_str(), s.game_data.c_str());
    if (!platform::write_file_atomic(path, f)) LOG_W("could not write %s", path.c_str());
}

}  // namespace m72::app
