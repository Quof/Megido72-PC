// VFS core + POSIX file functions (open/read/write/stat/dirs/pipe...).
#include "hle/vfs.h"
#include "hle/prefetch.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <thread>

#include "app/lang.h"
#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/perf.h"
#include "core/runtime.h"
#include "platform/platform.h"
#include "ui/toast.h"

namespace fs = std::filesystem;

namespace m72::vfs {

static fs::path P(const std::string& utf8) {
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.data()), utf8.size()));
}
static std::string U(const fs::path& p) {
    auto s = p.u8string();
    return std::string(reinterpret_cast<const char*>(s.data()), s.size());
}

Vfs& instance() {
    static Vfs v;
    return v;
}
FdTable& fds() {
    static FdTable t;
    return t;
}

// ------------------------------------------------------------------------------ file objects
std::int64_t HostFile::read(void* buf, std::size_t n) {
    const auto got = static_cast<std::int64_t>(std::fread(buf, 1, n, f));
    perf::counters().bytes += got;
    return got;
}
std::int64_t HostFile::write(const void* buf, std::size_t n) {
    const std::size_t put = std::fwrite(buf, 1, n, f);
    if (put < n && for_write) failed = true;
    return static_cast<std::int64_t>(put);
}
bool HostFile::flush() {
    if (std::fflush(f) != 0 && for_write) failed = true;
    return !failed;
}
HostFile::~HostFile() {
    if (!f) return;
    if (std::fclose(f) != 0 && for_write) failed = true;
    if (failed) instance().note_write_failed(host_path);
}
std::int64_t HostFile::seek(std::int64_t off, int whence) {
#ifdef _WIN32
    if (_fseeki64(f, off, whence) != 0) return -1;
    return _ftelli64(f);
#else
    if (fseeko(f, off, whence) != 0) return -1;
    return ftello(f);
#endif
}
bool HostFile::truncate(std::uint64_t n) {
    std::fflush(f);
    std::error_code ec;
    fs::resize_file(P(host_path), n, ec);
    return !ec;
}

std::int64_t SharedReadFile::read(void* buf, std::size_t n) {
    constexpr std::size_t kAhead = 64 << 10;
    if (n == 0 || pos >= h->size) return 0;
    if (n >= kAhead / 2) {   // big reads go straight to the file
        const std::int64_t got = platform::read_at(h->f, buf, n, pos);
        if (got > 0) {
            prefetch::note_read(host_path, pos, got);
            pos += got, perf::counters().bytes += got;
        }
        return got;
    }
    const auto have = static_cast<std::int64_t>(ahead_.size());
    if (pos < ahead_at_ || pos + static_cast<std::int64_t>(n) > ahead_at_ + have) {
        ahead_.resize(kAhead);
        const std::int64_t got = platform::read_at(h->f, ahead_.data(), kAhead, pos);
        ahead_.resize(got > 0 ? static_cast<std::size_t>(got) : 0);
        ahead_at_ = pos;
        if (got > 0) {
            prefetch::note_read(host_path, pos, got);
            perf::counters().bytes += got;
        }
    }
    const std::int64_t k = std::min<std::int64_t>(static_cast<std::int64_t>(n), ahead_at_ + static_cast<std::int64_t>(ahead_.size()) - pos);
    if (k <= 0) return 0;
    std::memcpy(buf, ahead_.data() + (pos - ahead_at_), static_cast<std::size_t>(k));
    pos += k;
    return k;
}
std::int64_t SharedReadFile::seek(std::int64_t off, int whence) {
    const std::int64_t base = whence == 0 ? 0 : whence == 1 ? pos : h->size;
    if (base + off < 0) return -1;
    pos = base + off;
    return pos;
}

std::int64_t MemFile::read(void* buf, std::size_t n) {
    const std::size_t k = std::min(n, data.size() - std::min(pos, data.size()));
    std::memcpy(buf, data.data() + pos, k);
    pos += k;
    return static_cast<std::int64_t>(k);
}
std::int64_t MemFile::seek(std::int64_t off, int whence) {
    const std::int64_t base = whence == 0 ? 0 : whence == 1 ? static_cast<std::int64_t>(pos) : static_cast<std::int64_t>(data.size());
    pos = static_cast<std::size_t>(std::max<std::int64_t>(0, base + off));
    return static_cast<std::int64_t>(pos);
}

PipeEnd::~PipeEnd() {
    if (!is_read) {
        std::lock_guard lk(pipe->m);
        pipe->write_closed = true;
        pipe->cv.notify_all();
    }
}
std::int64_t PipeEnd::read(void* buf, std::size_t n) {
    std::unique_lock lk(pipe->m);
    pipe->cv.wait(lk, [&] { return !pipe->buf.empty() || pipe->write_closed; });
    const std::size_t k = std::min(n, pipe->buf.size());
    std::copy_n(pipe->buf.begin(), k, static_cast<std::uint8_t*>(buf));
    pipe->buf.erase(pipe->buf.begin(), pipe->buf.begin() + static_cast<std::ptrdiff_t>(k));
    return static_cast<std::int64_t>(k);
}
std::int64_t PipeEnd::write(const void* buf, std::size_t n) {
    {
        std::lock_guard lk(pipe->m);
        const auto* b = static_cast<const std::uint8_t*>(buf);
        pipe->buf.insert(pipe->buf.end(), b, b + n);
        pipe->cv.notify_all();
    }
    notify_loopers();
    return static_cast<std::int64_t>(n);
}
bool PipeEnd::readable() {
    std::lock_guard lk(pipe->m);
    return !pipe->buf.empty();
}

int FdTable::add(std::shared_ptr<FileObj> f) {
    std::lock_guard lk(mu_);
    const int fd = next_++;
    fds_[fd] = std::move(f);
    return fd;
}
std::shared_ptr<FileObj> FdTable::get(int fd) {
    std::lock_guard lk(mu_);
    auto it = fds_.find(fd);
    return it == fds_.end() ? nullptr : it->second;
}
bool FdTable::close(int fd) {
    std::shared_ptr<FileObj> keep;   // destroy outside the lock
    std::lock_guard lk(mu_);
    auto it = fds_.find(fd);
    if (it == fds_.end()) return false;
    keep = std::move(it->second);
    fds_.erase(it);
    return true;
}

// ------------------------------------------------------------------------------ path mapping
void Vfs::mount(const std::string& prefix, const std::string& host) {
    mounts_.push_back({prefix, host});
    std::sort(mounts_.begin(), mounts_.end(), [](auto& a, auto& b) { return a.prefix.size() > b.prefix.size(); });
}

void Vfs::mount_direct(const std::string& prefix, const std::string& host) {
    mount(prefix, host);
    for (auto& m : mounts_)
        if (m.prefix == prefix) m.direct = true;
}

static std::string sanitize(std::string s) {
    for (auto& ch : s)
        if (ch == ':') ch = '_';
    return s;
}

std::string Vfs::resolve(const std::string& guest_in, bool for_write) {
    std::string g = guest_in;
    for (std::size_t i; (i = g.find("//")) != std::string::npos;) g.erase(i, 1);
    std::uint64_t gen = 0;
    if (!for_write) {   // read lookups are remembered until the save area changes
        std::lock_guard lk(cache_mu_);
        auto it = lookups_.find(g);
        if (it != lookups_.end() && it->second.first == gen_) return it->second.second;
        gen = gen_;
    }
    auto remember = [&](const std::string& host) {
        if (for_write) return host;
        std::lock_guard lk(cache_mu_);
        if (gen == gen_) lookups_[g] = {gen, host};   // not if the save area changed meanwhile
        return host;
    };
    for (auto& m : mounts_) {
        if (g == m.prefix || (g.rfind(m.prefix + "/", 0) == 0)) {
            std::string rel = g.substr(m.prefix.size());
            while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
            if (m.direct) {   // the runtime's own cache folder: not remembered (it changes)
                const std::string host = m.host + (rel.empty() ? "" : "/" + rel);
                if (for_write) {
                    std::error_code ec;
                    fs::create_directories(P(host).parent_path(), ec);
                }
                return host;
            }
            std::string area = m.prefix;
            for (auto& ch : area)
                if (ch == '/') ch = '_';
            const std::string sb = save_root_ + "/" + area.substr(1) + (rel.empty() ? "" : "/" + rel);
            std::string ro = m.host.empty() ? "" : m.host + (rel.empty() ? "" : "/" + rel);
            if (hidden(ro)) ro.clear();   // new-game profile: the user's save keys do not exist
            if (for_write) {
                std::error_code ec;
                fs::create_directories(P(sb).parent_path(), ec);
                if (!ro.empty() && !fs::exists(P(sb))) {
                    auto st = stat_host(ro);
                    if (st.exists && !st.is_dir) {   // copied under another name first: never half a file here
                        const fs::path part = P(sb + ".m72copy");
                        fs::copy_file(P(ro), part, fs::copy_options::overwrite_existing, ec);
                        if (!ec) fs::rename(part, P(sb), ec);
                        if (ec) {
                            LOG_E("vfs: could not copy %s into the save folder: %s", ro.c_str(), ec.message().c_str());
                            fs::remove(part, ec);
                        }
                    }
                }
                changed();
                return sb;
            }
            if (ro.empty()) return remember(sb);   // writable-only area: always the save copy
            if (platform::stat_utf8(sb).exists) return remember(sb);
            if (stat_host(ro).exists) return remember(ro);
            return remember(sb);
        }
    }
    const std::string sb = save_root_ + "/_unmapped" + sanitize(g);
    if (for_write) {
        std::error_code ec;
        fs::create_directories(P(sb).parent_path(), ec);
    }
    return sb;
}

bool Vfs::original(const std::string& host_path) const {
    // (the save folder may lie inside a read-only mount, e.g. an APK next to the program)
    if (in_save_area(host_path)) return false;
    for (auto& m : mounts_)
        if (!m.direct && !m.host.empty() && host_path.rfind(m.host + "/", 0) == 0) return true;
    return false;
}

std::shared_ptr<SharedHandle> Vfs::keep_open(const std::string& host, bool read_only) {
    if (!read_only && !original(host)) return nullptr;
    {
        std::lock_guard lk(cache_mu_);
        if (auto it = handles_.find(host); it != handles_.end()) return it->second;
    }
    const auto st = read_only ? platform::stat_utf8(host) : stat_host(host);
    std::FILE* f = st.exists && !st.is_dir ? platform::fopen_utf8(host, "rb") : nullptr;
    if (!f) return nullptr;
    auto h = std::make_shared<SharedHandle>();
    h->f = f;
    h->size = static_cast<std::int64_t>(st.size);
    std::vector<std::shared_ptr<SharedHandle>> closing;   // closed after the lock is dropped
    std::lock_guard lk(cache_mu_);
    if (handles_.size() >= handle_cap_) {
        // Too many for this system: close the ones no guest file is reading (they reopen on demand).
        const std::size_t target = handle_cap_ - handle_cap_ / 8;
        for (auto it = handles_.begin(); it != handles_.end() && handles_.size() > target;) {
            if (it->second.use_count() == 1) {
                closing.push_back(std::move(it->second));
                it = handles_.erase(it);
            } else {
                ++it;
            }
        }
    }
    return handles_.emplace(host, std::move(h)).first->second;   // or the one another thread opened
}

void Vfs::set_open_file_limit(int n) {
    // Room is left for the save files, the cache, the log, what the window system opens, ...
    std::lock_guard lk(cache_mu_);
    handle_cap_ = static_cast<std::size_t>(std::max(64, n - std::max(128, n / 8)));
    LOG_I("vfs: up to %d files may be open; %zu of the game's archives are kept open at a time", n, handle_cap_);
}

void Vfs::note_write_failed(const std::string& host_path) {
    static std::mutex toast_mu;
    static std::chrono::steady_clock::time_point last_toast;
    {
        std::lock_guard lk(save_mu_);
        failed_writes_.insert(host_path);
    }
    LOG_E("vfs: writing %s failed (is the disk full?)", host_path.c_str());
    if (host_path.rfind(save_root_, 0) != 0) return;   // (the runtime's own cache: not the player's concern)
    std::lock_guard lk(toast_mu);
    const auto now = std::chrono::steady_clock::now();
    if (last_toast != std::chrono::steady_clock::time_point{} && now - last_toast < std::chrono::seconds(30)) return;
    last_toast = now;
    ui::toast::show(app::lang::tr("Saving failed: the save could not be written. Is the disk full?"), 8);
}
bool Vfs::write_failed(const std::string& host_path) {
    std::lock_guard lk(save_mu_);
    return failed_writes_.count(host_path) != 0;
}
void Vfs::clear_write_failed(const std::string& host_path) {
    std::lock_guard lk(save_mu_);
    failed_writes_.erase(host_path);
}
void Vfs::save_started(const std::string& tmp) {
    std::lock_guard lk(save_mu_);
    saves_in_progress_.insert(tmp);
}
void Vfs::save_ended(const std::string& tmp) {
    std::lock_guard lk(save_mu_);
    saves_in_progress_.erase(tmp);
}
bool Vfs::save_in_progress(const std::string& tmp) {
    std::lock_guard lk(save_mu_);
    return saves_in_progress_.count(tmp) != 0;
}
bool Vfs::saving() {
    std::lock_guard lk(save_mu_);
    return !saves_in_progress_.empty();
}

platform::StatInfo Vfs::stat_host(const std::string& host_path) {
    if (!original(host_path)) return platform::stat_utf8(host_path);
    {
        std::lock_guard lk(cache_mu_);
        auto it = original_stats_.find(host_path);
        if (it != original_stats_.end()) return it->second;
    }
    const auto st = platform::stat_utf8(host_path);
    std::lock_guard lk(cache_mu_);
    original_stats_.emplace(host_path, st);
    return st;
}

void Vfs::changed() {
    std::lock_guard lk(cache_mu_);
    ++gen_;
    lookups_.clear();
}

bool Vfs::in_save_area(const std::string& host_path) const {
    if (host_path.rfind(save_root_, 0) == 0) return true;
    for (auto& m : mounts_)   // the runtime's own cache folders are writable too
        if (m.direct && host_path.rfind(m.host + "/", 0) == 0) return true;
    return false;
}

bool Vfs::hidden(const std::string& original_path) const {
    if (hidden_prefix_.empty() || original_path.empty()) return false;
    const std::string base = original_path.substr(original_path.find_last_of("/\\") + 1);
    return base.rfind(hidden_prefix_, 0) == 0;
}

std::pair<std::string, std::string> Vfs::locations(const std::string& guest) {
    for (auto& m : mounts_) {
        if (guest == m.prefix || guest.rfind(m.prefix + "/", 0) == 0) {
            std::string rel = guest.substr(m.prefix.size());
            while (!rel.empty() && rel[0] == '/') rel.erase(0, 1);
            if (m.direct) return {m.host + (rel.empty() ? "" : "/" + rel), ""};
            std::string area = m.prefix;
            for (auto& ch : area)
                if (ch == '/') ch = '_';
            return {save_root_ + "/" + area.substr(1) + (rel.empty() ? "" : "/" + rel),
                    m.host.empty() ? "" : m.host + (rel.empty() ? "" : "/" + rel)};
        }
    }
    return {resolve(guest, false), ""};
}

void Vfs::load_mtime_table(const std::string& hashcache) {
    std::FILE* f = platform::fopen_utf8(hashcache, "rb");
    if (!f) return;
    char name[256];
    unsigned long long size, mtime, hash;
    std::lock_guard lk(mtime_mu_);
    while (std::fscanf(f, "%255s %llu %llu %llu", name, &size, &mtime, &hash) == 4)
        mtimes_[name] = {size, static_cast<std::int64_t>(mtime)};
    std::fclose(f);
    LOG_I("vfs: %zu recorded file times loaded from the game's hashcache", mtimes_.size());
}

std::int64_t Vfs::android_mtime(const std::string& host_path, std::uint64_t size, std::int64_t host_mtime) {
    const std::string base = host_path.substr(host_path.find_last_of("/\\") + 1);
    std::lock_guard lk(mtime_mu_);
    auto it = mtimes_.find(base);
    return (it != mtimes_.end() && it->second.first == size) ? it->second.second : host_mtime;
}

std::shared_ptr<FileObj> Vfs::open(const std::string& guest_path, const std::string& mode, int* err) {
    perf::Scope timing(perf::kFileOpen);
    const bool write = mode.find_first_of("wa+") != std::string::npos;
    const std::string host = resolve(guest_path, write);
    if (!write && original(host)) {
        auto h = keep_open(host);
        if (!h) {
            if (err) *err = 2;
            LOG_T("open %s (%s) -> ENOENT", guest_path.c_str(), mode.c_str());
            return nullptr;
        }
        auto sf = std::make_shared<SharedReadFile>();
        sf->h = std::move(h);
        sf->host_path = host;
        sf->guest_path = guest_path;
        LOG_T("open %s (%s) -> %s (kept open)", guest_path.c_str(), mode.c_str(), host.c_str());
        return sf;
    }
    std::string m;
    for (char ch : mode)
        if (ch != 't' && ch != 'b' && ch != 'e') m += ch;   // Android has no text mode; 'e' = O_CLOEXEC
    m += 'b';
    std::FILE* f = platform::fopen_utf8(host, m.c_str());
    // the game patch polls its m72_*.txt files with the Settings menu several times a second: not logged
    const bool quiet = guest_path.find("/files/m72_") != std::string::npos;
    if (!f) {
        if (err) *err = 2;
        if (!quiet) LOG_T("open %s (%s) -> ENOENT", guest_path.c_str(), mode.c_str());
        if (m[0] == 'w' || m[0] == 'a') LOG_E("vfs: %s could not be opened for writing", host.c_str());
        return nullptr;
    }
    auto hf = std::make_shared<HostFile>();
    hf->f = f;
    hf->for_write = write;
    hf->host_path = host;
    hf->guest_path = guest_path;
    if (write) {
        clear_write_failed(host);
        // the game's saves: "<key>.tmp", then remove(<key>) and rename (see save_started in vfs.h)
        if (host.size() > 4 && host.compare(host.size() - 4, 4, ".tmp") == 0 && host.rfind(save_root_, 0) == 0) save_started(host);
        changed();   // the file may be new
    }
    if (!quiet) LOG_T("open %s (%s) -> %s", guest_path.c_str(), mode.c_str(), host.c_str());
    return hf;
}

}  // namespace m72::vfs

// ================================================================================ POSIX file HLE
using namespace m72;
using namespace m72::vfs;

namespace {
constexpr int kENOENT = 2, kEBADF = 9, kEEXIST = 17, kENOTDIR = 20;
constexpr std::uint64_t O_ACCMODE = 3, O_CREAT = 0x40, O_TRUNC = 0x200, O_APPEND = 0x400;

std::string mode_from_flags(std::uint64_t flags, bool exists) {
    const std::uint64_t acc = flags & O_ACCMODE;
    if (acc == 0) return "rb";
    if (flags & O_APPEND) return "ab+";
    if ((flags & O_TRUNC) || !exists) return (flags & O_CREAT) || (flags & O_TRUNC) ? "w+b" : "r+b";
    return "r+b";
}

// struct stat for arm64 bionic (128 bytes).
void fill_stat(CallCtx& c, gaddr st, const std::string& host) {
    auto si = vfs::instance().stat_host(host);
    std::uint8_t b[128] = {};
    auto put = [&](int off, auto v) { std::memcpy(b + off, &v, sizeof v); };
    const std::uint32_t mode = si.is_dir ? 040755u : 0100644u;
    const std::int64_t mt = si.is_dir ? si.mtime : vfs::instance().android_mtime(host, si.size, si.mtime);
    put(0, std::uint64_t{1});                                   // st_dev
    put(8, static_cast<std::uint64_t>(std::hash<std::string>{}(host)));   // st_ino
    put(16, mode);
    put(20, std::uint32_t{1});                                  // st_nlink
    put(24, std::uint32_t{10123});
    put(28, std::uint32_t{10123});
    put(48, static_cast<std::int64_t>(si.size));
    put(56, std::int32_t{4096});
    put(64, static_cast<std::int64_t>((si.size + 511) / 512));
    put(72, mt);    // st_atim
    put(88, mt);    // st_mtim
    put(104, mt);   // st_ctim
    c.mem.copy_in(st, b, sizeof b);
}
}  // namespace

HLE_FN(open) {
    const std::string path(c.str(0));
    const std::uint64_t flags = c.x(1);
    const bool exists = vfs::instance().stat_host(vfs::instance().resolve(path, false)).exists;
    if (!exists && !(flags & O_CREAT)) return c.ret_err(kENOENT);
    int err = 0;
    auto f = vfs::instance().open(path, mode_from_flags(flags, exists), &err);
    if (!f) return c.ret_err(err);
    c.ret(static_cast<std::uint64_t>(fds().add(f)));
}
HLE_FN(close) { c.ret(fds().close(c.i32(0)) ? 0 : static_cast<std::uint64_t>(-1)); }
HLE_FN(read) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    c.ret(static_cast<std::uint64_t>(f->read(c.mem.ptr(c.x(1)), c.x(2))));
}
HLE_FN(write) {
    const int fd = c.i32(0);
    if (fd == 1 || fd == 2) {
        std::string s(c.mem.ptr<char>(c.x(1)), c.x(2));
        while (!s.empty() && s.back() == '\n') s.pop_back();
        LOG_I("[guest fd%d] %s", fd, s.c_str());
        return c.ret(c.x(2));
    }
    auto f = fds().get(fd);
    if (!f) return c.ret_err(kEBADF);
    c.ret(static_cast<std::uint64_t>(f->write(c.mem.ptr(c.x(1)), c.x(2))));
}
HLE_FN(lseek) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    c.ret(static_cast<std::uint64_t>(f->seek(static_cast<std::int64_t>(c.x(1)), c.i32(2))));
}
HLE_FN(pread) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    const std::int64_t pos = f->tell();
    f->seek(static_cast<std::int64_t>(c.x(3)), 0);
    const std::int64_t n = f->read(c.mem.ptr(c.x(1)), c.x(2));
    f->seek(pos, 0);
    c.ret(static_cast<std::uint64_t>(n));
}
HLE_FN(pwrite) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    const std::int64_t pos = f->tell();
    f->seek(static_cast<std::int64_t>(c.x(3)), 0);
    const std::int64_t n = f->write(c.mem.ptr(c.x(1)), c.x(2));
    f->seek(pos, 0);
    c.ret(static_cast<std::uint64_t>(n));
}
HLE_FN(readv) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    std::int64_t total = 0;
    for (int i = 0; i < c.i32(2); ++i) {
        const gaddr iov = c.x(1) + 16ull * static_cast<unsigned>(i);
        total += f->read(c.mem.ptr(c.mem.r64(iov)), c.mem.r64(iov + 8));
    }
    c.ret(static_cast<std::uint64_t>(total));
}
HLE_FN(writev) {
    std::int64_t total = 0;
    auto f = fds().get(c.i32(0));
    for (int i = 0; i < c.i32(2); ++i) {
        const gaddr iov = c.x(1) + 16ull * static_cast<unsigned>(i);
        const std::uint64_t n = c.mem.r64(iov + 8);
        if (f) f->write(c.mem.ptr(c.mem.r64(iov)), n);
        total += static_cast<std::int64_t>(n);
    }
    c.ret(static_cast<std::uint64_t>(total));
}
HLE_FN(fsync) { c.ret(0); }
HLE_FN(flock) { c.ret(0); }
HLE_FN(ftruncate) {
    auto f = fds().get(c.i32(0));
    c.ret(f && f->truncate(c.x(1)) ? 0 : static_cast<std::uint64_t>(-1));
}
HLE_FN(truncate) {
    std::error_code ec;
    fs::resize_file(P(vfs::instance().resolve(std::string(c.str(0)), true)), c.x(1), ec);
    c.ret(ec ? static_cast<std::uint64_t>(-1) : 0);
}
static void do_stat(CallCtx& c) {
    const std::string host = vfs::instance().resolve(std::string(c.str(0)), false);
    if (!vfs::instance().stat_host(host).exists) return c.ret_err(kENOENT);
    fill_stat(c, c.x(1), host);
    c.ret(0);
}
HLE_FN(stat) { do_stat(c); }
HLE_FN(lstat) { do_stat(c); }
HLE_FN(fstat) {
    auto f = fds().get(c.i32(0));
    if (!f) return c.ret_err(kEBADF);
    if (f->host_path.empty()) {
        std::uint8_t b[128] = {};
        std::uint32_t mode = 010600;   // fifo / synthesized file
        std::memcpy(b + 16, &mode, 4);
        c.mem.copy_in(c.x(1), b, sizeof b);
        return c.ret(0);
    }
    fill_stat(c, c.x(1), f->host_path);
    c.ret(0);
}
HLE_FN(statfs) {
    std::memset(c.mem.ptr(c.x(1)), 0, 120);
    c.mem.w64(c.x(1) + 8, 4096);              // f_bsize
    c.mem.w64(c.x(1) + 16, 1ull << 26);       // f_blocks
    c.mem.w64(c.x(1) + 24, 1ull << 25);       // f_bfree
    c.mem.w64(c.x(1) + 32, 1ull << 25);       // f_bavail
    c.ret(0);
}
HLE_FN(access) {
    const std::string path(c.str(0));
    if (path.rfind("/system/", 0) == 0 || path.rfind("/sbin/", 0) == 0) return c.ret_err(kENOENT);
    c.ret(vfs::instance().stat_host(vfs::instance().resolve(path, false)).exists ? 0 : (set_guest_errno(kENOENT), ~0ull));
}
HLE_FN(mkdir) {
    const std::string host = vfs::instance().resolve(std::string(c.str(0)), true);
    if (platform::stat_utf8(host).exists) return c.ret_err(kEEXIST);
    std::error_code ec;
    fs::create_directories(P(host), ec);
    vfs::instance().changed();
    c.ret(0);
}
static void do_remove(CallCtx& c) {
    const std::string guest(c.str(0));
    const std::string host = vfs::instance().resolve(guest, false);
    if (vfs::instance().in_save_area(host)) {
        // A save in progress (its "<key>.tmp" is written): the old file is replaced by the rename that
        // follows, in one step, so the save is never missing in between - and stays if that fails.
        if (vfs::instance().save_in_progress(host + ".tmp")) return c.ret(0);
        std::error_code ec;
        fs::remove(P(host), ec);
        vfs::instance().save_ended(host);   // (a .tmp that is removed instead of renamed)
        vfs::instance().clear_write_failed(host);
        vfs::instance().changed();
    } else {
        LOG_I("remove(%s): original file left untouched (read-only)", guest.c_str());
    }
    c.ret(0);
}
HLE_FN(unlink) { do_remove(c); }
HLE_FN(remove) { do_remove(c); }
HLE_FN(rmdir) { do_remove(c); }
HLE_FN(rename) {
    auto& v = vfs::instance();
    const std::string a = v.resolve(std::string(c.str(0)), true), b = v.resolve(std::string(c.str(1)), true);
    std::error_code ec;
    if (v.write_failed(a)) {   // e.g. the disk filled up: the old file is worth more than half a new one
        LOG_E("rename(%s): refused, it was not written completely; %s stays as it was", a.c_str(), b.c_str());
        fs::remove(P(a), ec);
        v.clear_write_failed(a);
        v.save_ended(a);
        v.changed();
        return c.ret_err(5);   // EIO
    }
    if (!platform::stat_utf8(a).exists) {
        v.save_ended(a);
        return c.ret_err(kENOENT);
    }
    // Replaces b in one step. Another program may hold either file for a moment (virus scanner, sync).
    for (int attempt = 0; attempt < 8; ++attempt) {
        if (attempt) std::this_thread::sleep_for(std::chrono::milliseconds(25));
        fs::rename(P(a), P(b), ec);
        if (!ec) break;
    }
    if (ec) {
        const std::string why = ec.message();
        fs::copy_file(P(a), P(b), fs::copy_options::overwrite_existing, ec);
        if (ec) {   // both files stay as they are
            LOG_E("rename(%s -> %s) failed: %s", a.c_str(), b.c_str(), why.c_str());
            v.note_write_failed(b);
            v.clear_write_failed(b);
            v.save_ended(a);
            v.changed();
            return c.ret_err(13);   // EACCES
        }
        fs::remove(P(a), ec);
    }
    v.save_ended(a);
    v.changed();
    c.ret(0);
}
HLE_FN(chmod) { c.ret(0); }
HLE_FN(fchmod) { c.ret(0); }
HLE_FN(fchown) { c.ret(0); }
HLE_FN(utime) { c.ret(0); }
HLE_FN(utimes) { c.ret(0); }
HLE_FN(chdir) { c.ret(0); }
HLE_FN(link) { c.ret_err(1); }
HLE_FN(symlink) { c.ret_err(1); }
HLE_FN(readlink) { c.ret_err(22); }
HLE_FN(isatty) { c.ret(0); }
HLE_FN(dup2) { c.ret(c.x(1)); }
HLE_FN(fcntl) { c.ret(0); }
HLE_FN(ioctl) { c.ret_err(25); }
HLE_FN(realpath) {
    const std::string s(c.str(0));
    if (!c.x(1)) return c.ret(c.mem.new_cstr(s));
    std::memcpy(c.mem.ptr(c.x(1)), s.c_str(), s.size() + 1);
    c.ret(c.x(1));
}

// pipe(): in-memory pipe whose writes wake ALooper_pollAll.
HLE_FN(pipe) {
    auto p = std::make_shared<Pipe>();
    auto r = std::make_shared<PipeEnd>();
    r->pipe = p;
    r->is_read = true;
    auto w = std::make_shared<PipeEnd>();
    w->pipe = p;
    const int rfd = fds().add(r), wfd = fds().add(w);
    c.mem.w32(c.x(0), static_cast<std::uint32_t>(rfd));
    c.mem.w32(c.x(0) + 4, static_cast<std::uint32_t>(wfd));
    c.ret(0);
}

// opendir/readdir/closedir: DIR* is a guest heap object; entries listed from overlay + original.
namespace {
struct DirState {
    std::vector<std::pair<std::string, bool>> entries;
    std::size_t i = 0;
    gaddr dirent = 0;
};
std::mutex g_dirs_mu;
std::unordered_map<gaddr, DirState> g_dirs;
}  // namespace
HLE_FN(opendir) {
    const std::string guest(c.str(0));
    std::map<std::string, bool> names;
    auto [save_dir, orig_dir] = vfs::instance().locations(guest);
    for (const std::string& host : {orig_dir, save_dir}) {
        if (host.empty()) continue;
        std::error_code ec;
        for (auto& e : fs::directory_iterator(P(host), ec)) {
            const std::string n = U(e.path().filename());
            if (host == orig_dir && vfs::instance().hidden(host + "/" + n)) continue;
            names[n] = e.is_directory();
        }
    }
    if (names.empty() && !platform::stat_utf8(vfs::instance().resolve(guest, false)).is_dir) return c.ret_err(kENOENT);
    const gaddr d = c.mem.heap().alloc(64);
    std::lock_guard lk(g_dirs_mu);
    auto& st = g_dirs[d];
    st.entries.assign(names.begin(), names.end());
    st.dirent = c.mem.heap().alloc(280);
    c.ret(d);
}
HLE_FN(readdir) {
    std::lock_guard lk(g_dirs_mu);
    auto it = g_dirs.find(c.x(0));
    if (it == g_dirs.end() || it->second.i >= it->second.entries.size()) return c.ret(0);
    auto& st = it->second;
    auto& [name, isdir] = st.entries[st.i++];
    std::uint8_t b[280] = {};
    const std::uint64_t ino = st.i;
    const std::int64_t off = static_cast<std::int64_t>(st.i);
    const std::uint16_t reclen = 280;
    std::memcpy(b, &ino, 8);
    std::memcpy(b + 8, &off, 8);
    std::memcpy(b + 16, &reclen, 2);
    b[18] = isdir ? 4 : 8;
    std::memcpy(b + 19, name.c_str(), std::min<std::size_t>(name.size(), 255));
    c.mem.copy_in(st.dirent, b, sizeof b);
    c.ret(st.dirent);
}
HLE_FN(closedir) {
    std::lock_guard lk(g_dirs_mu);
    auto it = g_dirs.find(c.x(0));
    if (it != g_dirs.end()) {
        c.mem.heap().free(it->second.dirent);
        c.mem.heap().free(c.x(0));
        g_dirs.erase(it);
    }
    c.ret(0);
}
