#include "platform/platform.h"

#include <fcntl.h>
#include <pthread.h>
#include <sys/mman.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <climits>
#include <ctime>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <vector>

namespace m72::platform {

void* reserve(std::size_t size) {
    void* p = mmap(nullptr, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
}

bool commit(void* p, std::size_t size) {
    return mprotect(p, size, PROT_READ | PROT_WRITE) == 0;
}

bool decommit(void* p, std::size_t size) {
    // Drop the pages (zero-fill on next touch) and make the range inaccessible again.
    if (madvise(p, size, MADV_DONTNEED) != 0) return false;
    return mprotect(p, size, PROT_NONE) == 0;
}

std::size_t page_size() { return static_cast<std::size_t>(sysconf(_SC_PAGESIZE)); }

std::string executable_dir() {
    char buf[PATH_MAX];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    if (n <= 0) return ".";
    std::string s(buf, static_cast<std::size_t>(n));
    return s.substr(0, s.find_last_of('/'));
}

void attach_parent_console() {}

std::string ui_language() {
    // gettext's order: the locale for messages (LC_ALL, else LC_MESSAGES, else LANG); unless that is
    // the plain C locale, LANGUAGE (a list, "ja:en") comes first.
    auto env = [](const char* n) {
        const char* v = std::getenv(n);
        return std::string(v ? v : "");
    };
    std::string loc = env("LC_ALL");
    if (loc.empty()) loc = env("LC_MESSAGES");
    if (loc.empty()) loc = env("LANG");
    if (loc == "C" || loc == "POSIX" || loc.rfind("C.", 0) == 0) return loc;
    const std::string list = env("LANGUAGE");
    if (!list.empty()) return list.substr(0, list.find(':'));
    return loc;
}

std::string user_data_dir() {
    const char* xdg = std::getenv("XDG_DATA_HOME");
    if (xdg && *xdg) return std::string(xdg) + "/megido72";
    const char* home = std::getenv("HOME");
    return home && *home ? std::string(home) + "/.local/share/megido72" : executable_dir();
}

std::int64_t now_ns() {
    timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return static_cast<std::int64_t>(t.tv_sec) * 1000000000 + t.tv_nsec;
}

void sleep_ns(std::int64_t ns) {
    if (ns <= 0) return;
    const std::int64_t end = now_ns() + ns;
    timespec t{static_cast<time_t>(end / 1000000000), static_cast<long>(end % 1000000000)};
    while (clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &t, nullptr) == EINTR) {}
}

std::vector<std::string> utf8_args(int argc, char** argv) { return std::vector<std::string>(argv, argv + argc); }

std::FILE* fopen_utf8(const std::string& path, const char* mode) { return std::fopen(path.c_str(), mode); }

bool relaunch(const std::vector<std::string>& args) {
    char exe[PATH_MAX];
    const ssize_t n = readlink("/proc/self/exe", exe, sizeof exe - 1);
    if (n <= 0) return false;
    exe[n] = 0;
    std::vector<std::string> all{exe};
    all.insert(all.end(), args.begin(), args.end());
    std::vector<char*> argv;
    for (std::string& a : all) argv.push_back(a.data());
    argv.push_back(nullptr);
    // What this process has open (the window's display connection, audio, files) must not live on in
    // the new program: close-on-exec, so that all of it stays usable if the exec fails.
    long max_fd = sysconf(_SC_OPEN_MAX);
    if (max_fd <= 0 || max_fd > 65536) max_fd = 65536;
    for (int fd = 3; fd < max_fd; ++fd) {
        const int flags = fcntl(fd, F_GETFD);
        if (flags >= 0) fcntl(fd, F_SETFD, flags | FD_CLOEXEC);
    }
    execv(exe, argv.data());   // the same process, so whatever started the game still sees it running
    return false;
}

void set_background_priority() {
    setpriority(PRIO_PROCESS, static_cast<id_t>(syscall(SYS_gettid)), 19);
#ifdef SYS_ioprio_set
    syscall(SYS_ioprio_set, 1 /*IOPRIO_WHO_PROCESS*/, 0, 3 << 13 /*IOPRIO_CLASS_IDLE*/);
#endif
}

std::int64_t read_at(std::FILE* f, void* buf, std::size_t n, std::int64_t offset) {
    std::int64_t total = 0;
    auto* p = static_cast<unsigned char*>(buf);
    while (n > 0) {
        const ssize_t got = pread(fileno(f), p, n, static_cast<off_t>(offset));
        if (got < 0) {
            if (errno == EINTR) continue;
            return total ? total : -1;
        }
        if (got == 0) break;
        total += got;
        p += got;
        offset += got;
        n -= static_cast<std::size_t>(got);
    }
    return total;
}

StatInfo stat_utf8(const std::string& path) {
    StatInfo si;
    struct stat st;
    if (::stat(path.c_str(), &st) != 0) return si;
    si.exists = true;
    si.is_dir = S_ISDIR(st.st_mode);
    si.size = static_cast<std::uint64_t>(st.st_size);
    si.mtime = st.st_mtime;
    return si;
}

// freedesktop.org Trash: $XDG_DATA_HOME/Trash/{files,info} (same file system only: a rename).
bool move_to_trash(const std::string& path) {
    namespace fs = std::filesystem;
    const char* xdg = std::getenv("XDG_DATA_HOME");
    const char* home = std::getenv("HOME");
    const std::string base = xdg && *xdg ? xdg : home && *home ? std::string(home) + "/.local/share" : "";
    if (base.empty()) return false;
    std::error_code ec;
    const fs::path trash = fs::path(base) / "Trash";
    fs::create_directories(trash / "files", ec);
    fs::create_directories(trash / "info", ec);
    const fs::path src = fs::absolute(path, ec);
    const std::string name0 = src.filename().string();
    std::string name = name0;
    for (int i = 2; fs::exists(trash / "files" / name, ec) || fs::exists(trash / "info" / (name + ".trashinfo"), ec); ++i)
        name = name0 + "." + std::to_string(i);
    std::string enc;
    for (unsigned char ch : src.string()) {
        if (std::isalnum(ch) || std::strchr("/-_.~", ch)) enc += static_cast<char>(ch);
        else {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", ch);
            enc += b;
        }
    }
    char date[32];
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
    localtime_r(&t, &tm);
    std::strftime(date, sizeof date, "%Y-%m-%dT%H:%M:%S", &tm);
    const fs::path info = trash / "info" / (name + ".trashinfo");
    if (std::FILE* f = std::fopen(info.c_str(), "w")) {
        std::fprintf(f, "[Trash Info]\nPath=%s\nDeletionDate=%s\n", enc.c_str(), date);
        std::fclose(f);
    } else {
        return false;
    }
    fs::rename(src, trash / "files" / name, ec);
    if (ec) fs::remove(info, ec);
    return !ec;
}

int raise_open_file_limit() {
    struct rlimit rl {};
    if (getrlimit(RLIMIT_NOFILE, &rl) != 0) return 1024;
    const rlim_t want = 16384;
    if (rl.rlim_cur < want) {
        struct rlimit more = rl;
        more.rlim_cur = rl.rlim_max == RLIM_INFINITY ? want : std::min<rlim_t>(rl.rlim_max, want);
        if (more.rlim_cur > rl.rlim_cur && setrlimit(RLIMIT_NOFILE, &more) == 0) rl = more;
    }
    return rl.rlim_cur > static_cast<rlim_t>(INT_MAX) ? INT_MAX : static_cast<int>(rl.rlim_cur);
}

bool write_file_atomic(const std::string& path, const std::string& data) {
    const std::string part = path + ".new";
    std::FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return false;
    bool ok = std::fwrite(data.data(), 1, data.size(), f) == data.size();
    ok = std::fflush(f) == 0 && ok;
    ok = fsync(fileno(f)) == 0 && ok;
    ok = std::fclose(f) == 0 && ok;
    if (ok) ok = std::rename(part.c_str(), path.c_str()) == 0;
    if (!ok) std::remove(part.c_str());
    return ok;
}

void set_thread_name(const char* name) {
    char shortname[16] = {};
    for (int i = 0; i < 15 && name[i]; ++i) shortname[i] = name[i];
    pthread_setname_np(pthread_self(), shortname);
}

}  // namespace m72::platform
