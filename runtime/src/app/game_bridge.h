#pragma once
// Talking to the game patch (patches/m72_patches.py, running in the game's own Python) through small
// text files in the slot's save area (guest /data/user/0/com.dena.a12021245/files/):
//   m72_options.txt  host -> game: test-mode settings (no_random_gacha, infinite_st, hard_mode, event_order,
//                    story_mode, free_sopia_shop)
//   m72_command.txt  host -> game: one command ("seq=N", "cmd=..."), run on the game's next frames
//   m72_result.txt   game -> host: "seq=N", "text=..." once the command ran
//   m72_units.txt    game -> host: the player's Megido ("id<TAB>level<TAB>max<TAB>name" lines)
#include <string>
#include <vector>

#include "app/settings.h"

namespace m72::app::bridge {

// The slot's save folder (host path); call before the game starts.
void start(const std::string& save_dir);
bool started();
// Writes the options the patch reads (also on every change in the Settings menu).
void write_options(const Settings& s);

// Sends a command to the game ("max_all", "max_unit <character id>"); returns its number.
int send(const std::string& command);
// The patch's answer to command `seq` ("" while it has not answered yet).
std::string result(int seq);

struct Unit {
    int id = 0;
    int level = 0, max_level = 0;
    std::string name;
};
// The player's Megido as the patch last wrote them (empty before the game wrote the list).
std::vector<Unit> units();

}  // namespace m72::app::bridge
