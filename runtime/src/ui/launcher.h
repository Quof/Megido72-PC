#pragma once
// The launcher screen shown in the game window before the game starts: start a new save, or select
// an existing save slot (play / delete). Also the progress screen while the game files are prepared.
// Main thread only; the game's runtime is not running yet (see gles::present_host).
#include <string>
#include <vector>

#include "app/save_slots.h"

namespace m72::ui::launcher {

struct Options {
    std::string saves_root;
    bool phone_save = false;            // the game data folder holds a phone save that can be continued
    std::vector<std::string> script;    // testing: "wait:FRAMES", "tap:X:Y" (720x1280 space), "key:back", "shot:FILE"
};

struct Result {
    bool quit = true;                   // the window was closed / Quit
    app::slots::Slot slot;              // the slot to play (created for "Start new save" / the phone save)
};

Result run(const Options& o);

// Progress screen (main thread; call again to update). fraction < 0: no bar. Returns false once the
// player closed the window.
bool progress(const std::string& title, const std::string& detail, float fraction);
// Removes the launcher image (before the game shows).
void close();

}  // namespace m72::ui::launcher
