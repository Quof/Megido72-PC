#pragma once
// The program's own screens in the game window, before the game starts: first-start setup questions
// and messages (ask), the progress screen while the game files are prepared, and the save launcher
// (start a new save, or select an existing save slot: play / delete). The program normally starts
// straight into the save in use and slots are changed in Settings > Saves; the launcher only shows
// with --launcher (e.g. when that save does not load). Drawn in the launcher's look with the
// program's UI font. Main thread only; the game's runtime is not running yet (gles::present_host).
#include <functional>
#include <string>
#include <utility>
#include <vector>

#include "app/save_slots.h"

namespace m72::ui::launcher {

// Testing: scripted input for all of these screens, in order: "wait:FRAMES", "tap:X:Y" (720x1280
// design space), "key:back", "key:enter", "menu" (F1), "click:X:Y" (window pixels, for the Settings
// menu), "mouse:X:Y" (the mouse pointer from now on, window pixels; -1:-1 = outside), "shot:FILE"
// (window capture).
void set_script(const std::vector<std::string>& steps);

struct Options {
    std::string saves_root;
};

struct Result {
    bool quit = true;                   // the window was closed / Quit
    app::slots::Slot slot;              // the slot to play (created for "Start new save")
};

Result run(const Options& o);

// A message with buttons stacked below it. Returns the index of the chosen button, or -1 when the
// window was closed. Enter = the first button, Esc / Backspace / right click = the last one.
struct Dialog {
    std::string heading;                                // optional, above the text
    std::string text;                                   // "\n" = new line, "\n\n" = new paragraph
    std::vector<std::pair<std::string, bool>> steps;    // optional checklist: {label, done}
    std::vector<std::string> buttons;
    bool danger = false;                                // the first button deletes something (red)
};
int ask(const Dialog& d);
// The same, with the dialog made by `make`: made again when the language is changed meanwhile (the
// Settings menu is open over these screens too).
int ask(const std::function<Dialog()>& make);

// Progress screen (main thread; call again to update). fraction < 0: no bar. Returns false once the
// player closed the window.
bool progress(const std::string& title, const std::string& detail, float fraction);
// Removes the launcher image (before the game shows).
void close();

}  // namespace m72::ui::launcher
