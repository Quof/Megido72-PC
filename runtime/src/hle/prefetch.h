#pragma once
// Read-ahead of the game's files for the next start. The parts of the user's game files (data folder,
// APKs) that the game reads are noted in 1 MiB chunks and saved to a list in the runtime's cache
// folder. On the next start a background thread (low priority, also for disk access) reads those
// chunks in the order the game first needed them, so they come from the system's file cache instead
// of the disk once the game asks for them (a hard disk that has been idle is slow to start). Nothing is
// kept in the program's own memory; the game files are only read.
#include <cstdint>
#include <string>

namespace m72::prefetch {

// Loads the list of an earlier run from `list_path` and starts reading it in the background.
void start(const std::string& list_path);
// The game read [offset, offset + n) of an original file at host path `host_path`.
void note_read(const std::string& host_path, std::int64_t offset, std::int64_t n);
// Writes the list (also done every few minutes while the game runs).
void save();

}  // namespace m72::prefetch
