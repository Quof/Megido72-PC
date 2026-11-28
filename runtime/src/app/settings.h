#pragma once
// Runtime settings (display, sound, controls), kept in settings.ini (plain "key = value" lines) and
// changed from the in-window Settings menu (top-right button or F1) or the command line.
#include <string>

namespace m72::app {

struct Settings {
    int window_w = 1920, window_h = 1080;   // window size in pixels (presets: 720p ... 4K)
    bool fullscreen = false;
    bool native_scale = false;              // show the game at its own 720x1280 (1:1) when it fits
    std::string background = "default";     // "default" (built-in artwork), "black", or an image path
    int volume = 100;                       // master volume 0..100
    bool mute = false;
    int cursor_speed = 1;                   // controller cursor: 0 slow, 1 normal, 2 fast
    int msaa = 4;                           // multisample anti-aliasing: 0 (off), 2, 4, 8
    int fps = 60;                           // 30 (original), 60, 120, or 0 = the display's refresh rate
    float render_scale = 3.0f;              // 0 = match the window (the game draws at its on-screen size,
                                            // shown 1:1 - sharpest text); else 720x1280 x this (1, 1.5, 2, 3)
    bool widescreen = false;                // Gameplay (test): the game fills the whole window, landscape, instead
                                            // of a portrait 720x1280 picture; applies at start
    // Test modes (Settings menu: Gameplay / Cheats); the game patch reads them from the save area.
    bool no_random_gacha = true;            // one banner: a free 10-pull per completed quest map area / event
    bool infinite_st = true;                // stamina (ST) is never used up
    bool hard_mode = false;                 // No Overleveling Bosses: units capped at a quest's recommended level
    bool story_event_order = false;         // Event order: events listed in the main story's timeline, each
                                            // opening once the main-story chapter it comes after is cleared
    bool story_mode = false;               // Story Mode: the game's story reader (every main-story chapter, no battles)
    bool free_sopia_shop = false;           // Cheats: the Sopia (ソピア) shop takes no Sopia
    // The player's game files, when not found next to the program (picked on first start).
    std::string game_package;               // the XAPK (or one of its split APKs / their folder)
    std::string game_data;                  // the game data folder (Android/data/com.dena.a12021245/files)
};

Settings load_settings(const std::string& path);
void save_settings(const std::string& path, const Settings& s);

}  // namespace m72::app
