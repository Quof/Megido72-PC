#include "platform/platform.h"

#include <pthread.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <cerrno>
#include <climits>
#include <ctime>
#include <string>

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

void set_thread_name(const char* name) {
    char shortname[16] = {};
    for (int i = 0; i < 15 && name[i]; ++i) shortname[i] = name[i];
    pthread_setname_np(pthread_self(), shortname);
}

}  // namespace m72::platform
