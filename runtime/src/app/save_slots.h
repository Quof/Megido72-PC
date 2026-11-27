#pragma once
// Save slots: each slot is a folder under the saves folder with everything the game wrote (the
// runtime's copy-on-write save area) plus slot.ini. A slot either continues the phone save found in
// the game data folder ("imported") or is a new game from the prologue.
#include <cstdint>
#include <string>
#include <vector>

namespace m72::app::slots {

struct Slot {
    std::string id;            // folder name
    std::string dir;           // host path
    std::string label;         // "Save 3", "Phone save", ...
    bool imported = false;     // continues the phone save (else: a new game)
    std::string player;        // the player's name in the game ("" until the game first saved)
    int rank = 0;              // player rank
    std::int64_t created = 0, last_played = 0;   // Unix seconds
};

// Slots in `root`, most recently played first. Older layouts (the "continue" and "newgame" profile
// folders) become slots the first time.
std::vector<Slot> list(const std::string& root);
// A new slot folder. label "" = "Save N".
Slot create(const std::string& root, bool imported, const std::string& label = "");
// Moves the slot folder to the Recycle Bin / Trash (permanent=true: deletes it). False on failure.
bool remove(const Slot& s, bool permanent);
// Records that the slot is being played now.
void mark_played(Slot& s);
std::string format_time(std::int64_t unix_seconds);   // local "YYYY-MM-DD HH:MM"

}  // namespace m72::app::slots
