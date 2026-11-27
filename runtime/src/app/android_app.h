#pragma once
// Plays the Android side of the app: builds the ANativeActivity, delivers the lifecycle callbacks on the
// main ("UI") thread, then supervises the running game (frames, scripted input, stop conditions).
#include <cstdint>
#include <string>
#include <vector>

#include "app/settings.h"
#include "core/runtime.h"

namespace m72::app {

struct Tap { std::uint64_t frame; float x, y; };

struct BootOptions {
    bool window = true;                     // false = headless (no window, GL stubs)
    std::uint64_t stop_after_frames = 0;    // 0 = no frame limit
    double stop_after_seconds = 0;          // 0 = no time limit (window mode runs until closed)
    std::vector<Tap> taps;
    std::vector<std::pair<std::uint64_t, std::string>> screenshots;   // frame -> PNG path
    std::vector<std::pair<std::uint64_t, std::string>> typing;        // frame -> text ("<enter>", "<esc>")
    std::vector<Tap> clicks;                // window-UI clicks (window pixels), for testing the frame UI
    Settings display;                // in effect this session (settings.ini + command-line overrides)
    Settings saved_display;          // what settings.ini holds (the menu saves only what the player changes)
    bool background_window = false;         // --background: open behind other windows (testing)
    std::string settings_path;              // where the Display menu saves them
    std::string default_background;         // built-in artwork
};

// Opens the game window with the display settings, the Settings menu and the background (main
// thread). Done before the game starts so the setup and save-select screens can use it; run() opens
// it itself when it is not open yet.
bool open_window(const BootOptions& opt);

// Returns the process exit code.
int run(Runtime& rt, const BootOptions& opt);

// Requests from the game (any thread), handled by the main loop: quit (Android: finish()), quit after
// asking the player (Android: AppFinishDialog), minimize (Android: moveTaskToBack).
void request_quit();
void request_quit_confirm();
void request_minimize();

}  // namespace m72::app
