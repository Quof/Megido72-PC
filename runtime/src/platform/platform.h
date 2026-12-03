#pragma once
// The only OS-specific surface of the runtime core. Implemented in platform/win32 and platform/posix.
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

namespace m72::platform {

// Reserve `size` bytes of address space with no access (not backed by memory yet).
void* reserve(std::size_t size);
// Make [p, p+size) readable+writable (backs it with zeroed memory on first touch).
bool commit(void* p, std::size_t size);
// Return [p, p+size) to the OS (stays reserved).
bool decommit(void* p, std::size_t size);
std::size_t page_size();
// Directory containing the running executable (UTF-8).
std::string executable_dir();
// Per-user data folder for this program when its own folder is read-only (UTF-8):
// %APPDATA%\Megido72 on Windows, $XDG_DATA_HOME/megido72 (~/.local/share/megido72) on Linux.
std::string user_data_dir();
// The user's display language as a locale name ("ja-JP", "en-US", "ja_JP.UTF-8", ...; "" if unknown):
// Windows' display language; elsewhere $LANGUAGE / $LC_ALL / $LC_MESSAGES / $LANG.
std::string ui_language();
// Windows: the program is a GUI app (no console window of its own); when started from a terminal,
// print to that terminal. No-op elsewhere.
void attach_parent_console();
// The command-line arguments as UTF-8 (Windows passes argv in the ANSI code page).
std::vector<std::string> utf8_args(int argc, char** argv);
// Starts this program again with `args` (UTF-8, without the program name); the caller then exits at
// once. Linux: the new program replaces this process (returns only on failure). False = not started.
bool relaunch(const std::vector<std::string>& args);
// Sleep with sub-millisecond precision (frame pacing, the game's own sleeps).
void sleep_ns(std::int64_t ns);
// Monotonic clock in nanoseconds.
std::int64_t now_ns();
// Lowest priority for the calling thread, also for its disk access (background read-ahead).
void set_background_priority();
// Name the calling host thread (debuggers/profilers only).
void set_thread_name(const char* name);

// UTF-8 path helpers (Windows needs wide-char APIs for non-ASCII paths).
std::FILE* fopen_utf8(const std::string& path, const char* mode);
struct StatInfo {
    bool exists = false, is_dir = false;
    std::uint64_t size = 0;
    std::int64_t mtime = 0;      // seconds since the Unix epoch
};
StatInfo stat_utf8(const std::string& path);
// Read up to n bytes at `offset` without using or moving the stream's own position (several readers
// can share one open file). Returns the byte count (0 at the end), -1 on error.
std::int64_t read_at(std::FILE* f, void* buf, std::size_t n, std::int64_t offset);
// Move a file or folder to the Recycle Bin (Windows) / Trash (Linux desktops). False if not possible
// (the item is then untouched: it is never deleted for good instead).
bool move_to_trash(const std::string& path);
// Raises the limit on open files as far as the system allows (the game has about 2,000 archives and
// the ones it has read stay open); returns how many files this process may hold open.
int raise_open_file_limit();
// Replaces `path` with `data` so that a crash or a full disk leaves the old file whole: written to
// "<path>.new", flushed to the disk, then renamed over it. False = not written (old file untouched).
bool write_file_atomic(const std::string& path, const std::string& data);

}  // namespace m72::platform
