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
    std::shared_ptr<HostFile> open(const std::string& guest_path, const std::string& mode, int* err);

private:
    struct Mount { std::string prefix, host; };
    std::vector<Mount> mounts_;
    std::string save_root_;
    std::string hidden_prefix_;

public:
    bool hidden(const std::string& original_path) const;
    std::mutex mtime_mu_;
    std::unordered_map<std::string, std::pair<std::uint64_t, std::int64_t>> mtimes_;
};

Vfs& instance();
FdTable& fds();
void notify_loopers();     // implemented in android_ndk.cpp (pipe writes wake ALooper_pollAll)

}  // namespace m72::vfs
