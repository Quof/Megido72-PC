#pragma once
// Save slots: each slot is a folder under the saves folder with everything the game wrote (the
// runtime's copy-on-write save area) plus slot.ini. A slot is a new game from the prologue, or a save
// imported from a phone: its "_xxx_" save files are copied into the slot (own_copy). Slots from
// before that (imported, no own copy) continue the save in the game data folder, copy-on-write.
#include <cstdint>
#include <string>
#include <vector>

namespace m72::app::slots {

struct Slot {
    std::string id;            // folder name
    std::string dir;           // host path
    std::string label;         // "Save 3", "Phone save", ...
    bool imported = false;     // a phone save (else: a new game)
    bool own_copy = false;     // imported: the save files were copied into the slot
    std::string player;        // the player's name in the game ("" until the game first saved)
    int rank = 0;              // player rank
    std::int64_t created = 0, last_played = 0;   // Unix seconds

    // True when the game data folder's own "_xxx_" save files show through (older imported slots);
    // otherwise they are hidden and the slot's files are the whole save.
    bool uses_data_folder_save() const { return imported && !own_copy; }
};

// Slots in `root`, most recently played first. Older layouts (the "continue" and "newgame" profile
// folders) become slots the first time.
std::vector<Slot> list(const std::string& root);
// A new slot folder (a new game). label "" = "Save N".
Slot create(const std::string& root, bool imported, const std::string& label = "");
// A new slot with a copy of the phone save in `files_dir` (a folder with _xxx_user_data). Returns ""
// and sets *out, or an error for the player.
std::string import_save(const std::string& root, const std::string& files_dir, Slot* out);
// The slot the program starts in: the one chosen last (the first start's question, or Settings >
// Saves). "" = none recorded yet (the caller then takes the most recently played slot).
std::string current(const std::string& root);
void set_current(const std::string& root, const std::string& id);
// Changes whenever a slot is created, imported or removed (the slot lists refresh).
unsigned generation();
// Moves the slot folder to the Recycle Bin / Trash (permanent=true: deletes it). False on failure.
bool remove(const Slot& s, bool permanent);
// Records that the slot is being played now.
void mark_played(Slot& s);
std::string format_time(std::int64_t unix_seconds);   // local "YYYY-MM-DD HH:MM"
// A slot's label as shown: the program's own names ("Save 3", "Phone save", ...) in the current
// language (app::lang); names given any other way as they are.
std::string shown_label(const std::string& label);

}  // namespace m72::app::slots
