// bionic libc: memory allocation, mem*/str*/wmem*, ctype, conversions, printf family.
#include <cctype>
#include <cerrno>
#include <cmath>
#include <cstdlib>
#include <cstring>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

using namespace m72;

namespace {
char* P(CallCtx& c, int i) { return c.mem.ptr<char>(c.x(i)); }
gaddr G(CallCtx& c, const void* host) { return static_cast<gaddr>(static_cast<const std::uint8_t*>(host) - c.mem.base()); }
}  // namespace

// ------------------------------------------------------------------------------ allocation
HLE_FN(malloc) { c.ret(c.mem.heap().alloc(c.x(0))); }
HLE_FN(free) { if (c.x(0)) c.mem.heap().free(c.x(0)); }
HLE_FN(calloc) {
    const std::uint64_t n = c.x(0) * c.x(1);
    gaddr p = c.mem.heap().alloc(n);
    if (p) std::memset(c.mem.ptr(p), 0, c.mem.heap().usable_size(p));
    c.ret(p);
}
HLE_FN(realloc) {
    const gaddr p = c.x(0);
    const std::uint64_t n = c.x(1);
    if (!p) return c.ret(c.mem.heap().alloc(n));
    const std::uint64_t old = c.mem.heap().usable_size(p);
    if (n <= old && n > old / 2) return c.ret(p);
    gaddr q = c.mem.heap().alloc(n);
    if (q) std::memcpy(c.mem.ptr(q), c.mem.ptr(p), old < n ? old : n);
    c.mem.heap().free(p);
    c.ret(q);
}
HLE_FN(memalign) { c.ret(c.mem.heap().alloc(c.x(1), c.x(0) < 16 ? 16 : c.x(0))); }
HLE_FN(posix_memalign) {
    c.mem.w64(c.x(0), c.mem.heap().alloc(c.x(2), c.x(1) < 16 ? 16 : c.x(1)));
    c.ret(0);
}
HLE_FN(malloc_usable_size) { c.ret(c.mem.heap().usable_size(c.x(0))); }

// ------------------------------------------------------------------------------ mem*
HLE_FN(memcpy) { std::memmove(P(c, 0), P(c, 1), c.x(2)); c.ret(c.x(0)); }
HLE_FN(memmove) { std::memmove(P(c, 0), P(c, 1), c.x(2)); c.ret(c.x(0)); }
HLE_FN(memset) { std::memset(P(c, 0), static_cast<int>(c.x(1)), c.x(2)); c.ret(c.x(0)); }
HLE_FN(memcmp) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::memcmp(P(c, 0), P(c, 1), c.x(2))))); }
HLE_FN(memchr) {
    const void* r = std::memchr(P(c, 0), static_cast<int>(c.x(1) & 0xFF), c.x(2));
    c.ret(r ? G(c, r) : 0);
}

// ------------------------------------------------------------------------------ str*
HLE_FN(strlen) { c.ret(std::strlen(P(c, 0))); }
HLE_FN(strnlen) { c.ret(strnlen(P(c, 0), c.x(1))); }
HLE_FN(strcmp) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::strcmp(P(c, 0), P(c, 1))))); }
HLE_FN(strncmp) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(std::strncmp(P(c, 0), P(c, 1), c.x(2))))); }
HLE_FN(strcasecmp) { c.ret(static_cast<std::uint64_t>(static_cast<std::int64_t>(::strcasecmp(P(c, 0), P(c, 1))))); }
HLE_FN(strcpy) { std::strcpy(P(c, 0), P(c, 1)); c.ret(c.x(0)); }
HLE_FN(strncpy) { std::strncpy(P(c, 0), P(c, 1), c.x(2)); c.ret(c.x(0)); }
HLE_FN(strcat) { std::strcat(P(c, 0), P(c, 1)); c.ret(c.x(0)); }
HLE_FN(strncat) { std::strncat(P(c, 0), P(c, 1), c.x(2)); c.ret(c.x(0)); }
HLE_FN(strchr) { const char* r = std::strchr(P(c, 0), static_cast<int>(c.x(1) & 0xFF)); c.ret(r ? G(c, r) : 0); }
HLE_FN(strrchr) { const char* r = std::strrchr(P(c, 0), static_cast<int>(c.x(1) & 0xFF)); c.ret(r ? G(c, r) : 0); }
HLE_FN(strstr) { const char* r = std::strstr(P(c, 0), P(c, 1)); c.ret(r ? G(c, r) : 0); }
HLE_FN(strpbrk) { const char* r = std::strpbrk(P(c, 0), P(c, 1)); c.ret(r ? G(c, r) : 0); }
HLE_FN(strspn) { c.ret(std::strspn(P(c, 0), P(c, 1))); }
HLE_FN(strcspn) { c.ret(std::strcspn(P(c, 0), P(c, 1))); }
HLE_FN(strdup) { c.ret(c.mem.new_cstr(P(c, 0))); }
HLE_FN(strtok_r) {
    // Implemented on guest memory so the saved pointer stays a guest address.
    gaddr s = c.x(0);
    const char* delim = P(c, 1);
    const gaddr save = c.x(2);
    if (!s) s = c.mem.r64(save);
    if (!s) return c.ret(0);
    char* p = c.mem.ptr<char>(s);
    p += std::strspn(p, delim);
    if (!*p) {
        c.mem.w64(save, 0);
        return c.ret(0);
    }
    char* end = p + std::strcspn(p, delim);
    if (*end) {
        *end = 0;
        c.mem.w64(save, G(c, end + 1));
    } else c.mem.w64(save, 0);
    c.ret(G(c, p));
}

// ------------------------------------------------------------------------------ conversions
static void strto_common(CallCtx& c, bool is_signed) {
    char* end = nullptr;
    const char* s = P(c, 0);
    const int base = c.i32(2);
    std::uint64_t v = is_signed ? static_cast<std::uint64_t>(std::strtoll(s, &end, base)) : std::strtoull(s, &end, base);
    if (c.x(1)) c.mem.w64(c.x(1), G(c, end));
    c.ret(v);
}
HLE_FN(strtol) { strto_common(c, true); }
HLE_FN(strtoll) { strto_common(c, true); }
HLE_FN(strtoul) { strto_common(c, false); }
HLE_FN(strtoull) { strto_common(c, false); }
HLE_FN(atoi) { c.ret(static_cast<std::uint32_t>(std::atoi(P(c, 0)))); }
HLE_FN(atol) { c.ret(static_cast<std::uint64_t>(std::atol(P(c, 0)))); }
HLE_FN(strtod) {
    char* end = nullptr;
    double v = std::strtod(P(c, 0), &end);
    if (c.x(1)) c.mem.w64(c.x(1), G(c, end));
    c.ret_d(v);
}
HLE_FN(strtof) {
    char* end = nullptr;
    float v = std::strtof(P(c, 0), &end);
    if (c.x(1)) c.mem.w64(c.x(1), G(c, end));
    c.ret_f(v);
}
HLE_FN(atof) { c.ret_d(std::atof(P(c, 0))); }
HLE_FN(strerror) {
    static gaddr buf = 0;
    if (!buf) buf = c.mem.alloc_data(64);
    std::snprintf(c.mem.ptr<char>(buf), 64, "errno %d", c.i32(0));
    c.ret(buf);
}

// ------------------------------------------------------------------------------ ctype (ASCII "C" locale)
#define CTYPE(fn) HLE_FN(fn) { const int ch = c.i32(0); c.ret(ch >= 0 && ch < 256 ? (std::fn(ch) ? 1 : 0) : 0); }
CTYPE(isalnum) CTYPE(isalpha) CTYPE(isdigit) CTYPE(islower) CTYPE(isupper) CTYPE(isspace) CTYPE(isxdigit)
CTYPE(isprint) CTYPE(ispunct) CTYPE(iscntrl) CTYPE(isgraph)
#undef CTYPE
HLE_FN(tolower) { const int ch = c.i32(0); c.ret(static_cast<std::uint32_t>(ch >= 'A' && ch <= 'Z' ? ch + 32 : ch)); }
HLE_FN(toupper) { const int ch = c.i32(0); c.ret(static_cast<std::uint32_t>(ch >= 'a' && ch <= 'z' ? ch - 32 : ch)); }

// ------------------------------------------------------------------------------ wide chars (wchar_t = 4 bytes on Android)
HLE_FN(wcslen) {
    const auto* p = c.mem.ptr<std::uint32_t>(c.x(0));
    std::uint64_t n = 0;
    while (p[n]) ++n;
    c.ret(n);
}
HLE_FN(wmemcpy) { std::memmove(P(c, 0), P(c, 1), 4 * c.x(2)); c.ret(c.x(0)); }
HLE_FN(wmemmove) { std::memmove(P(c, 0), P(c, 1), 4 * c.x(2)); c.ret(c.x(0)); }
HLE_FN(wmemset) {
    auto* p = c.mem.ptr<std::uint32_t>(c.x(0));
    const auto v = static_cast<std::uint32_t>(c.x(1));
    for (std::uint64_t i = 0; i < c.x(2); ++i) p[i] = v;
    c.ret(c.x(0));
}
HLE_FN(wmemcmp) {
    const auto *a = c.mem.ptr<std::uint32_t>(c.x(0)), *b = c.mem.ptr<std::uint32_t>(c.x(1));
    for (std::uint64_t i = 0; i < c.x(2); ++i)
        if (a[i] != b[i]) return c.ret(a[i] < b[i] ? ~0ull : 1);
    c.ret(0);
}
HLE_FN(wmemchr) {
    auto* p = c.mem.ptr<std::uint32_t>(c.x(0));
    const auto v = static_cast<std::uint32_t>(c.x(1));
    for (std::uint64_t i = 0; i < c.x(2); ++i)
        if (p[i] == v) return c.ret(c.x(0) + 4 * i);
    c.ret(0);
}

// ------------------------------------------------------------------------------ printf family
static std::uint64_t write_str(CallCtx& c, gaddr buf, std::uint64_t size, const std::string& s) {
    if (size) {
        const std::uint64_t n = s.size() < size - 1 ? s.size() : size - 1;
        std::memcpy(c.mem.ptr(buf), s.data(), n);
        c.mem.ptr<char>(buf)[n] = 0;
    }
    return s.size();
}
HLE_FN(snprintf) { VarArgs va(c, 3, 0); c.ret(write_str(c, c.x(0), c.x(1), format_printf(c.mem, c.str(2), va))); }
HLE_FN(sprintf) { VarArgs va(c, 2, 0); c.ret(write_str(c, c.x(0), ~0ull, format_printf(c.mem, c.str(1), va))); }
HLE_FN(vsnprintf) { VaList va(c.mem, c.x(3)); c.ret(write_str(c, c.x(0), c.x(1), format_printf(c.mem, c.str(2), va))); }
HLE_FN(vsprintf) { VaList va(c.mem, c.x(2)); c.ret(write_str(c, c.x(0), ~0ull, format_printf(c.mem, c.str(1), va))); }
HLE_FN(printf) {
    VarArgs va(c, 1, 0);
    std::string s = format_printf(c.mem, c.str(0), va);
    LOG_I("[guest stdout] %s", s.c_str());
    c.ret(s.size());
}
HLE_FN(puts) { LOG_I("[guest stdout] %s", std::string(c.str(0)).c_str()); c.ret(1); }
