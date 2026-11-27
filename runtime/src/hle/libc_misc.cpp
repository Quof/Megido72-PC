// bionic libc: process/runtime support, logging, locale, signals, time, math, dl*.
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <string>
#include <unordered_map>
#include <cmath>
#include <cstring>
#include <ctime>
#include <mutex>
#include <random>
#include <vector>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

using namespace m72;

// ------------------------------------------------------------------------------ process / runtime
HLE_FN(__errno) { c.ret(guest_errno_addr()); }
HLE_FN(__stack_chk_fail) { c.cpu.raise_fault("__stack_chk_fail (stack smashing detected)", c.cpu.jit().GetRegister(30)); }
HLE_FN(abort) { c.cpu.raise_fault("guest called abort()", c.cpu.jit().GetRegister(30)); }
HLE_FN(exit) { LOG_W("guest exit(%d)", c.i32(0)); c.rt.set_fatal(); c.cpu.jit().HaltExecution(Dynarmic::HaltReason::UserDefined2); }
HLE_FN(_exit) { LOG_W("guest _exit(%d)", c.i32(0)); c.rt.set_fatal(); c.cpu.jit().HaltExecution(Dynarmic::HaltReason::UserDefined2); }

static std::mutex g_atexit_mu;
static std::vector<std::pair<gaddr, gaddr>> g_atexit;
HLE_FN(__cxa_atexit) {
    std::lock_guard lk(g_atexit_mu);
    g_atexit.emplace_back(c.x(0), c.x(1));
    c.ret(0);
}
HLE_FN(__cxa_finalize) {}
HLE_FN(getauxval) { c.ret(c.x(0) == 6 ? 4096 : 0); }   // AT_PAGESZ; no HWCAPs -> generic code paths
HLE_FN(sysconf) {
    switch (c.i32(0)) {
    case 0x28: case 0x27: return c.ret(4096);        // _SC_PAGESIZE
    case 0x60: case 0x61: return c.ret(4);           // _SC_NPROCESSORS_CONF/ONLN
    case 0x06: return c.ret(100);                    // _SC_CLK_TCK
    default: return c.ret(0);
    }
}
HLE_FN(getenv) { c.ret(0); }
HLE_FN(putenv) { c.ret(0); }
HLE_FN(setenv) { c.ret(0); }
HLE_FN(getpid) { c.ret(10123); }
HLE_FN(getppid) { c.ret(1); }
HLE_FN(getuid) { c.ret(10123); }
HLE_FN(geteuid) { c.ret(10123); }
HLE_FN(getgid) { c.ret(10123); }
HLE_FN(getegid) { c.ret(10123); }
HLE_FN(gettid) { c.ret(this_thread().tid); }
HLE_FN(prctl) { c.ret(0); }
HLE_FN(mlock) { c.ret(0); }
HLE_FN(madvise) { c.ret(0); }
HLE_FN(umask) { c.ret(022); }
HLE_FN(__google_potentially_blocking_region_begin) {}
HLE_FN(__google_potentially_blocking_region_end) {}

// ------------------------------------------------------------------------------ Android log
static void android_log(int prio, std::string_view tag, const std::string& msg) {
    std::string m = msg;
    while (!m.empty() && (m.back() == '\n' || m.back() == '\r')) m.pop_back();
    LOG_I("[logcat %d %.*s] %s", prio, static_cast<int>(tag.size()), tag.data(), m.c_str());
}
HLE_FN(__android_log_print) {
    VarArgs va(c, 3, 0);
    android_log(c.i32(0), c.str(1), format_printf(c.mem, c.str(2), va));
    c.ret(1);
}
HLE_FN(__android_log_vprint) {
    VaList va(c.mem, c.x(3));
    android_log(c.i32(0), c.str(1), format_printf(c.mem, c.str(2), va));
    c.ret(1);
}
HLE_FN(__android_log_write) {
    android_log(c.i32(0), c.str(1), std::string(c.str(2)));
    c.ret(1);
}

// ------------------------------------------------------------------------------ locale (UTF-8 "C")
static gaddr locale_obj() {
    static gaddr p = rt().mem.alloc_data(16);
    return p;
}
HLE_FN(newlocale) { c.ret(locale_obj()); }
HLE_FN(uselocale) { c.ret(locale_obj()); }
HLE_FN(freelocale) {}
HLE_FN(__ctype_get_mb_cur_max) { c.ret(4); }
HLE_FN(mbtowc) {
    const gaddr pwc = c.x(0), s = c.x(1);
    const std::uint64_t n = c.x(2);
    if (!s) return c.ret(0);
    const auto* b = c.mem.ptr<std::uint8_t>(s);
    if (!n) return c.ret_err(84);
    std::uint32_t cp;
    int len;
    if (b[0] < 0x80) { cp = b[0]; len = 1; }
    else if ((b[0] & 0xE0) == 0xC0) { cp = b[0] & 0x1F; len = 2; }
    else if ((b[0] & 0xF0) == 0xE0) { cp = b[0] & 0x0F; len = 3; }
    else if ((b[0] & 0xF8) == 0xF0) { cp = b[0] & 0x07; len = 4; }
    else return c.ret_err(84);   // EILSEQ
    if (static_cast<std::uint64_t>(len) > n) return c.ret_err(84);
    for (int i = 1; i < len; ++i) cp = (cp << 6) | (b[i] & 0x3F);
    if (pwc) c.mem.w32(pwc, cp);
    c.ret(cp ? static_cast<std::uint64_t>(len) : 0);
}

// ------------------------------------------------------------------------------ signals (no-op: no host signals are forwarded)
HLE_FN(sigemptyset) { c.mem.w64(c.x(0), 0); c.ret(0); }
HLE_FN(sigaddset) { c.ret(0); }
HLE_FN(sigaction) { if (c.x(2)) std::memset(c.mem.ptr(c.x(2)), 0, 32); c.ret(0); }
HLE_FN(pthread_sigmask) { c.ret(0); }
HLE_FN(signal) { c.ret(0); }
HLE_FN(siginterrupt) { c.ret(0); }
HLE_FN(__libc_current_sigrtmin) { c.ret(34); }
HLE_FN(__libc_current_sigrtmax) { c.ret(64); }

// ------------------------------------------------------------------------------ time
HLE_FN(tzset) {}
HLE_FN(time) {
    const std::int64_t t = std::time(nullptr);
    if (c.x(0)) c.mem.w64(c.x(0), static_cast<std::uint64_t>(t));
    c.ret(static_cast<std::uint64_t>(t));
}
HLE_FN(gettimeofday) {
    using namespace std::chrono;
    const auto us = duration_cast<microseconds>(system_clock::now().time_since_epoch()).count();
    if (c.x(0)) {
        c.mem.w64(c.x(0), static_cast<std::uint64_t>(us / 1000000));
        c.mem.w64(c.x(0) + 8, static_cast<std::uint64_t>(us % 1000000));
    }
    c.ret(0);
}
HLE_FN(clock_gettime) {
    using namespace std::chrono;
    const std::int64_t ns = c.i32(0) == 0 ? duration_cast<nanoseconds>(system_clock::now().time_since_epoch()).count()
                                          : duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    c.mem.w64(c.x(1), static_cast<std::uint64_t>(ns / 1000000000));
    c.mem.w64(c.x(1) + 8, static_cast<std::uint64_t>(ns % 1000000000));
    c.ret(0);
}
HLE_FN(clock) { c.ret(static_cast<std::uint64_t>(std::clock())); }

// ------------------------------------------------------------------------------ math (double: D regs, float: S regs)
#define MATH_D1(fn) HLE_FN(fn) { c.ret_d(std::fn(c.d(0))); }
#define MATH_F1(fn, stdfn) HLE_FN(fn) { c.ret_f(std::stdfn(c.f(0))); }
MATH_D1(sin) MATH_D1(cos) MATH_D1(tan) MATH_D1(asin) MATH_D1(acos) MATH_D1(atan) MATH_D1(sinh) MATH_D1(cosh)
MATH_D1(tanh) MATH_D1(asinh) MATH_D1(acosh) MATH_D1(atanh) MATH_D1(exp) MATH_D1(expm1) MATH_D1(log) MATH_D1(log10)
MATH_D1(log1p) MATH_D1(sqrt) MATH_D1(floor) MATH_D1(ceil) MATH_D1(round) MATH_D1(trunc) MATH_D1(fabs)
MATH_F1(sinf, sin) MATH_F1(cosf, cos) MATH_F1(tanf, tan) MATH_F1(asinf, asin) MATH_F1(acosf, acos)
MATH_F1(atanf, atan) MATH_F1(sqrtf, sqrt) MATH_F1(logf, log) MATH_F1(expf, exp) MATH_F1(floorf, floor)
MATH_F1(ceilf, ceil) MATH_F1(roundf, round) MATH_F1(fabsf, fabs)
#undef MATH_D1
#undef MATH_F1
HLE_FN(atan2) { c.ret_d(std::atan2(c.d(0), c.d(1))); }
HLE_FN(atan2f) { c.ret_f(std::atan2(c.f(0), c.f(1))); }
HLE_FN(pow) { c.ret_d(std::pow(c.d(0), c.d(1))); }
HLE_FN(powf) { c.ret_f(std::pow(c.f(0), c.f(1))); }
HLE_FN(fmod) { c.ret_d(std::fmod(c.d(0), c.d(1))); }
HLE_FN(fmodf) { c.ret_f(std::fmod(c.f(0), c.f(1))); }
HLE_FN(hypot) { c.ret_d(std::hypot(c.d(0), c.d(1))); }
HLE_FN(ldexp) { c.ret_d(std::ldexp(c.d(0), c.i32(0))); }
HLE_FN(frexp) {
    int e;
    const double m = std::frexp(c.d(0), &e);
    c.mem.w32(c.x(0), static_cast<std::uint32_t>(e));
    c.ret_d(m);
}
HLE_FN(modf) {
    double ip;
    const double fr = std::modf(c.d(0), &ip);
    c.mem.write<double>(c.x(0), ip);
    c.ret_d(fr);
}
HLE_FN(isnan) { c.ret(std::isnan(c.d(0)) ? 1 : 0); }
HLE_FN(isinf) { c.ret(std::isinf(c.d(0)) ? 1 : 0); }

// ------------------------------------------------------------------------------ random
static std::mutex g_rand_mu;
static std::uint32_t g_rand_state = 1;
HLE_FN(rand) {
    std::lock_guard lk(g_rand_mu);
    g_rand_state = g_rand_state * 1103515245u + 12345u;
    c.ret((g_rand_state >> 1) & 0x7FFFFFFF);
}
HLE_FN(srand) { std::lock_guard lk(g_rand_mu); g_rand_state = static_cast<std::uint32_t>(c.x(0)); }
HLE_FN(getentropy) {
    std::random_device rd;
    auto* p = c.mem.ptr<std::uint8_t>(c.x(0));
    for (std::uint64_t i = 0; i < c.x(1); ++i) p[i] = static_cast<std::uint8_t>(rd());
    c.ret(0);
}

// ------------------------------------------------------------------------------ dl*
// dlopen handles remember which library they name: dlsym(libGLESv2, "glGenVertexArraysOES") must return
// the GLES implementation, not libgk's own variable of the same name.
static std::mutex g_dl_mu;
static std::unordered_map<std::uint64_t, std::string> g_dl_handles;
HLE_FN(dlopen) {
    const std::string name = c.x(0) ? std::string(c.str(0)) : "";
    static std::atomic<std::uint64_t> next{0x1000};
    const std::uint64_t h = next.fetch_add(0x10);
    {
        std::lock_guard lk(g_dl_mu);
        g_dl_handles[h] = name.substr(name.find_last_of('/') + 1);
    }
    LOG_I("dlopen(%s) -> %#llx", name.empty() ? "<self>" : name.c_str(), (unsigned long long)h);
    c.ret(h);
}
HLE_FN(dlsym) {
    const std::string name(c.str(1));
    std::string lib;
    {
        std::lock_guard lk(g_dl_mu);
        auto it = g_dl_handles.find(c.x(0));
        if (it != g_dl_handles.end()) lib = it->second;
    }
    const bool guest_lib = lib.empty() || c.rt.lib(lib) != nullptr;   // RTLD_DEFAULT/self or a game library
    if (guest_lib) {
        if (!lib.empty()) {
            if (gaddr a = c.rt.lib(lib)->export_addr(name)) return c.ret(a);
        } else {
            for (auto& l : c.rt.libs)
                if (gaddr a = l->export_addr(name)) return c.ret(a);
        }
    }
    if (hle_find(name)) return c.ret(c.rt.thunk(name));   // system library function implemented on the host
    LOG_W("dlsym(%s, %s) -> NULL", lib.empty() ? "<default>" : lib.c_str(), name.c_str());
    c.ret(0);
}
HLE_FN(dlclose) { c.ret(0); }
HLE_FN(dlerror) { c.ret(0); }
