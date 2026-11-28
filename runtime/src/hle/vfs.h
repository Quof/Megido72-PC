#pragma once
// Guest file system: maps Android paths to host folders. The user's game data is READ-ONLY; anything
// the game writes goes to the runtime's save folder (copy-on-write). One fd table serves libc, stdio,
// pipes and raw syscalls.
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include "platform/platform.h"

namespace m72::vfs {

struct FileObj {
    virtual ~FileObj() = default;
    virtual std::int64_t read(void* buf, std::size_t n) = 0;
    virtual std::int64_t write(const void* buf, std::size_t n) { return -1; }
    virtual std::int64_t seek(std::int64_t off, int whence) { return -1; }
    virtual std::int64_t tell() { return seek(0, 1); }
    virtual bool flush() { return true; }
    virtual bool truncate(std::uint64_t) { return false; }
    std::string host_path;      // for fstat / readlink
    std::string guest_path;
};

struct HostFile final : FileObj {
    std::FILE* f = nullptr;
    ~HostFile() override { if (f) std::fclose(f); }
    std::int64_t read(void* buf, std::size_t n) override;
    std::int64_t write(const void* buf, std::size_t n) override;
    std::int64_t seek(std::int64_t off, int whence) override;
    bool flush() override { return std::fflush(f) == 0; }
    bool truncate(std::uint64_t n) override;
};

// The user's original game files never change while the game runs, yet the engine opens the same
// archives again for every resource it loads (hundreds of times per screen). Each original file is
// opened once (Vfs::open keeps the handle); every guest open of it reads that handle at its own
// position (positioned reads), through a small read-ahead buffer.
struct SharedHandle {
    std::FILE* f = nullptr;
    std::int64_t size = 0;
    ~SharedHandle() { if (f) std::fclose(f); }
};

struct SharedReadFile final : FileObj {
    std::shared_ptr<SharedHandle> h;
    std::int64_t pos = 0;
    std::int64_t read(void* buf, std::size_t n) override;
    std::int64_t seek(std::int64_t off, int whence) override;

private:
    std::vector<std::uint8_t> ahead_;   // file bytes [ahead_at_, ahead_at_ + size)
    std::int64_t ahead_at_ = 0;
};

struct MemFile final : FileObj {
    std::vector<std::uint8_t> data;
    std::size_t pos = 0;
    std::int64_t read(void* buf, std::size_t n) override;
    std::int64_t seek(std::int64_t off, int whence) override;
};

struct Pipe {
    std::mutex m;
    std::condition_variable cv;
    std::deque<std::uint8_t> buf;
    bool write_closed = false;
};

struct PipeEnd final : FileObj {
    std::shared_ptr<Pipe> pipe;
    bool is_read = false;
    ~PipeEnd() override;
    std::int64_t read(void* buf, std::size_t n) override;    // blocks while empty
    std::int64_t write(const void* buf, std::size_t n) override;
    bool readable();
};

class FdTable {
public:
    int add(std::shared_ptr<FileObj> f);
    std::shared_ptr<FileObj> get(int fd);
    bool close(int fd);

private:
    std::mutex mu_;
    std::unordered_map<int, std::shared_ptr<FileObj>> fds_;
    int next_ = 3;
};

class Vfs {
public:
    // guest prefix -> host directory with the original (read-only) files, or "" for writable-only areas.
    void mount(const std::string& guest_prefix, const std::string& host_dir);
    // guest prefix -> a host directory of the runtime's own (a cache): read and written in place.
    void mount_direct(const std::string& guest_prefix, const std::string& host_dir);
    void set_save_root(const std::string& dir) { save_root_ = dir; }
    // New-game profile: original files whose name starts with this prefix ("_xxx_" = the game's save
    // keys, incl. the offline-start account snapshot) are treated as absent; game data stays visible.
    void hide_original_prefix(const std::string& p) { hidden_prefix_ = p; }
    void load_mtime_table(const std::string& hashcache_path);

    // Host path for reading (overlay copy if present, else original) or writing (copy-on-write).
    std::string resolve(const std::string& guest_path, bool for_write);
    bool in_save_area(const std::string& host_path) const;
    // Both host locations of a guest path: {save-area copy, original} (original may be empty).
    std::pair<std::string, std::string> locations(const std::string& guest_path);
    // mtime to report for a host file: the time recorded in the game's hashcache when the size matches.
    std::int64_t android_mtime(const std::string& host_path, std::uint64_t size, std::int64_t host_mtime);

    // Open a guest path (fopen-style mode). Returns null and sets *err (errno) on failure.
    std::shared_ptr<FileObj> open(const std::string& guest_path, const std::string& mode, int* err);
    // The kept-open handle of an original (read-only) file, opened now if need be; null if the path is
    // not one (or does not exist). `read_only` vouches for files outside the mounts (the APKs).
    std::shared_ptr<SharedHandle> keep_open(const std::string& host_path, bool read_only = false);
    // stat() of a host path; answers for the original (read-only) files are remembered.
    platform::StatInfo stat_host(const std::string& host_path);
    // Something in the save area was created, removed or renamed: path lookups are made afresh.
    void changed();

private:
    struct Mount { std::string prefix, host; bool direct = false; };
    bool original(const std::string& host_path) const;   // a file of a read-only mount
    std::vector<Mount> mounts_;
    std::string save_root_;
    std::string hidden_prefix_;
    std::mutex cache_mu_;
    std::uint64_t gen_ = 0;   // bumped by changed()
    std::unordered_map<std::string, std::pair<std::uint64_t, std::string>> lookups_;   // guest -> (gen, host)
    std::unordered_map<std::string, platform::StatInfo> original_stats_;
    std::unordered_map<std::string, std::shared_ptr<SharedHandle>> handles_;

public:
    bool hidden(const std::string& original_path) const;
    std::mutex mtime_mu_;
    std::unordered_map<std::string, std::pair<std::uint64_t, std::int64_t>> mtimes_;
};

Vfs& instance();
FdTable& fds();
void notify_loopers();     // implemented in android_ndk.cpp (pipe writes wake ALooper_pollAll)

}  // namespace m72::vfs
