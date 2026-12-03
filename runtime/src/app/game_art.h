#pragma once
// The window background around the game, made from the player's own game files (so the program
// itself ships no game art): the story background bg_e12 (a violet forest with crystals), dimmed.
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace m72::app::game_art {

struct Image {
    int w = 0, h = 0;
    std::shared_ptr<const std::vector<std::uint8_t>> rgba;   // rows top first; null = not available
};

// Reads it from the offline data folder (DBGK111_ep0001.android.mvgl). Null rgba when the folder does
// not have it or it is not in the expected form (another game version).
Image window_background(const std::string& data_dir);

}  // namespace m72::app::game_art
