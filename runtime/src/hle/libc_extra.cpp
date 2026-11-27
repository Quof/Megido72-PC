// libc: sorting with guest comparators, time conversion (JST, as the game expects), network stubs.
#include <algorithm>
#include <cstring>
#include <ctime>
#include <vector>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "hle/vfs.h"

using namespace m72;

// ------------------------------------------------------------------------------ qsort / bsearch
HLE_FN(qsort) {
    const gaddr base = c.x(0), cmp = c.x(3);
    const std::uint64_t n = c.x(1), size = c.x(2);
    if (n < 2 || !size) return;
    std::vector<std::vector<std::uint8_t>> items(n);
    for (std::uint64_t i = 0; i < n; ++i) {
        items[i].resize(size);
        c.mem.copy_out(items[i].data(), base + i * size, size);
    }
    const gaddr a = c.mem.heap().alloc(size), b = c.mem.heap().alloc(size);
    std::stable_sort(items.begin(), items.end(), [&](const auto& x, const auto& y) {
        c.mem.copy_in(a, x.data(), size);
        c.mem.copy_in(b, y.data(), size);
        return static_cast<std::int32_t>(guest_call(cmp, {a, b})) < 0;
    });
    for (std::uint64_t i = 0; i < n; ++i) c.mem.copy_in(base + i * size, items[i].data(), size);
    c.mem.heap().free(a);
    c.mem.heap().free(b);
}
HLE_FN(bsearch) {
    const gaddr key = c.x(0), base = c.x(1), cmp = c.x(4);
    const std::uint64_t size = c.x(3);
    std::uint64_t lo = 0, hi = c.x(2);
    while (lo < hi) {
        const std::uint64_t mid = (lo + hi) / 2;
        const auto r = static_cast<std::int32_t>(guest_call(cmp, {key, base + mid * size}));
        if (r == 0) return c.ret(base + mid * size);
        if (r < 0) hi = mid;
        else lo = mid + 1;
    }
    c.ret(0);
}

// ------------------------------------------------------------------------------ time (struct tm, bionic arm64: 9 ints + long gmtoff + char* zone)
namespace {
constexpr std::int64_t kJst = 9 * 3600;

void write_tm(CallCtx& c, gaddr p, std::int64_t t, bool local) {
    const std::time_t tt = static_cast<std::time_t>(t + (local ? kJst : 0));
    std::tm tm{};
#ifdef _WIN32
    gmtime_s(&tm, &tt);
#else
    gmtime_r(&tt, &tm);
#endif
    const std::int32_t v[9] = {tm.tm_sec, tm.tm_min, tm.tm_hour, tm.tm_mday, tm.tm_mon, tm.tm_year, tm.tm_wday, tm.tm_yday, 0};
    c.mem.copy_in(p, v, sizeof v);
    c.mem.w64(p + 40, static_cast<std::uint64_t>(local ? kJst : 0));
    static gaddr jst = 0, utc = 0;
    if (!jst) {
        jst = c.mem.new_cstr("JST");
        utc = c.mem.new_cstr("UTC");
    }
    c.mem.w64(p + 48, local ? jst : utc);
}

std::int64_t timegm_utc(std::int64_t y, std::int64_t mon, std::int64_t d, std::int64_t h, std::int64_t mi, std::int64_t s) {
    // days_from_civil (Howard Hinnant)
    y += mon / 12;
    mon %= 12;
    if (mon < 0) { mon += 12; --y; }
    const std::int64_t yy = y - (mon < 2);
    const std::int64_t era = (yy >= 0 ? yy : yy - 399) / 400;
    const std::int64_t yoe = yy - era * 400;
    const std::int64_t doy = (153 * (mon + (mon > 1 ? -2 : 10)) + 2) / 5 + d - 1;
    const std::int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    const std::int64_t days = era * 146097 + doe - 719468;
    return days * 86400 + h * 3600 + mi * 60 + s;
}
}  // namespace

HLE_FN(localtime_r) { write_tm(c, c.x(1), static_cast<std::int64_t>(c.mem.r64(c.x(0))), true); c.ret(c.x(1)); }
HLE_FN(gmtime_r) { write_tm(c, c.x(1), static_cast<std::int64_t>(c.mem.r64(c.x(0))), false); c.ret(c.x(1)); }
HLE_FN(localtime) {
    thread_local gaddr buf = 0;
    if (!buf) buf = c.mem.heap().alloc(64);
    write_tm(c, buf, static_cast<std::int64_t>(c.mem.r64(c.x(0))), true);
    c.ret(buf);
}
HLE_FN(gmtime) {
    thread_local gaddr buf = 0;
    if (!buf) buf = c.mem.heap().alloc(64);
    write_tm(c, buf, static_cast<std::int64_t>(c.mem.r64(c.x(0))), false);
    c.ret(buf);
}
HLE_FN(mktime) {
    std::int32_t v[6];
    c.mem.copy_out(v, c.x(0), sizeof v);
    const std::int64_t t = timegm_utc(v[5] + 1900, v[4], v[3], v[2], v[1], v[0]) - kJst;
    write_tm(c, c.x(0), t, true);   // normalizes fields like the real mktime
    c.ret(static_cast<std::uint64_t>(t));
}
HLE_FN(strftime) {
    std::int32_t v[9];
    c.mem.copy_out(v, c.x(3), sizeof v);
    std::tm tm{};
    tm.tm_sec = v[0]; tm.tm_min = v[1]; tm.tm_hour = v[2]; tm.tm_mday = v[3]; tm.tm_mon = v[4];
    tm.tm_year = v[5]; tm.tm_wday = v[6]; tm.tm_yday = v[7]; tm.tm_isdst = 0;
    std::string fmt(c.str(2));
    std::vector<char> out(c.x(1) + 1);
    const std::size_t n = std::strftime(out.data(), out.size(), fmt.c_str(), &tm);
    if (c.x(1)) c.mem.copy_in(c.x(0), out.data(), std::min<std::size_t>(n + 1, c.x(1)));
    c.ret(n);
}
HLE_FN(asctime) {
    thread_local gaddr buf = 0;
    if (!buf) buf = c.mem.heap().alloc(32);
    std::strcpy(c.mem.ptr<char>(buf), "Thu Jan  1 00:00:00 1970\n");
    c.ret(buf);
}
HLE_FN(ctime) {
    thread_local gaddr buf = 0;
    if (!buf) buf = c.mem.heap().alloc(32);
    std::strcpy(c.mem.ptr<char>(buf), "Thu Jan  1 00:00:00 1970\n");
    c.ret(buf);
}
HLE_FN(utime_r) { c.ret(0); }
HLE_FN(getrusage) { std::memset(c.mem.ptr(c.x(1)), 0, 144); c.ret(0); }
HLE_FN(getitimer) { std::memset(c.mem.ptr(c.x(1)), 0, 32); c.ret(0); }
HLE_FN(setitimer) { c.ret(0); }
HLE_FN(alarm) { c.ret(0); }
HLE_FN(uname) {
    std::memset(c.mem.ptr(c.x(0)), 0, 6 * 65);
    const char* f[] = {"Linux", "localhost", "4.14.0", "#1 SMP", "aarch64", "localdomain"};
    for (int i = 0; i < 6; ++i) std::strcpy(c.mem.ptr<char>(c.x(0) + 65ull * static_cast<unsigned>(i)), f[i]);
    c.ret(0);
}
HLE_FN(gethostname) { std::strncpy(c.mem.ptr<char>(c.x(0)), "localhost", c.x(1)); c.ret(0); }
HLE_FN(getpwuid) { c.ret(0); }
HLE_FN(pause) { c.ret(0); }
HLE_FN(fork) { c.ret_err(38); }
HLE_FN(execvp) { c.ret_err(38); }
HLE_FN(waitpid) { c.ret_err(10); }
HLE_FN(kill) { c.ret(0); }
HLE_FN(openlog) {}
HLE_FN(closelog) {}
HLE_FN(syslog) {}
HLE_FN(syscall) {
    LOG_W("libc syscall(%llu) not implemented", (unsigned long long)c.x(0));
    c.ret_err(38);
}
HLE_FN(sched_get_priority_max) { c.ret(0); }
HLE_FN(sched_get_priority_min) { c.ret(0); }
HLE_FN(inotify_init) { c.ret_err(38); }
HLE_FN(inotify_add_watch) { c.ret_err(38); }
HLE_FN(tcgetattr) { c.ret_err(25); }
HLE_FN(tcsetattr) { c.ret_err(25); }
HLE_FN(mmap) {
    // Private copy semantics: file-backed mappings are filled with the file's bytes (the game maps
    // read-only data). Shared writable mappings would not write back; log them if they ever appear.
    const std::uint64_t len = align_up(c.x(1));
    const gaddr p = c.mem.mmap().alloc(len, kPage);
    if (!p) return c.ret_err(12);
    std::memset(c.mem.ptr(p), 0, len);
    const int fd = c.i32(4);
    if (fd >= 0) {
        auto f = vfs::fds().get(fd);
        if (!f) {
            c.mem.mmap().free(p);
            return c.ret_err(9);
        }
        const std::int64_t pos = f->tell();
        f->seek(static_cast<std::int64_t>(c.x(5)), 0);
        f->read(c.mem.ptr(p), c.x(1));
        f->seek(pos, 0);
        const bool shared = (c.x(3) & 1) != 0, writable = (c.x(2) & 2) != 0;
        if (shared && writable) LOG_W("mmap: shared writable mapping of %s will not be written back", f->host_path.c_str());
    }
    c.ret(p);
}
HLE_FN(munmap) { c.mem.mmap().free(c.x(0)); c.ret(0); }
HLE_FN(mprotect) { c.ret(0); }

// ------------------------------------------------------------------------------ networking: offline build, never connects
#define NET_FAIL(fn) HLE_FN(fn) { c.ret_err(101); }   // ENETUNREACH
NET_FAIL(socket) NET_FAIL(connect) NET_FAIL(bind) NET_FAIL(listen) NET_FAIL(accept) NET_FAIL(send) NET_FAIL(sendto)
NET_FAIL(sendmsg) NET_FAIL(recv) NET_FAIL(recvfrom) NET_FAIL(recvmsg) NET_FAIL(select) NET_FAIL(shutdown)
NET_FAIL(getsockopt) NET_FAIL(setsockopt) NET_FAIL(getpeername) NET_FAIL(getsockname)
#undef NET_FAIL
HLE_FN(getaddrinfo) { c.ret(static_cast<std::uint64_t>(-2)); }   // EAI_NONAME
HLE_FN(freeaddrinfo) {}
HLE_FN(gai_strerror) {
    static gaddr s = 0;
    if (!s) s = c.mem.new_cstr("offline");
    c.ret(s);
}
HLE_FN(gethostbyname) { c.ret(0); }
HLE_FN(getservbyname) { c.ret(0); }
HLE_FN(getnameinfo) { c.ret(static_cast<std::uint64_t>(-2)); }
HLE_FN(__get_h_errno) {
    static gaddr p = 0;
    if (!p) p = c.mem.alloc_data(8);
    c.ret(p);
}
HLE_FN(inet_pton) { c.ret(0); }
HLE_FN(inet_ntop) { c.ret(0); }
HLE_FN(inet_aton) { c.ret(0); }
HLE_FN(if_nametoindex) { c.ret(0); }
HLE_FN(if_indextoname) { c.ret(0); }
