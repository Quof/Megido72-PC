#include "core/hle.h"

#include <cstdlib>
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <unordered_map>

#include "core/cpu.h"
#include "core/runtime.h"

namespace m72 {

// ------------------------------------------------------------------------------- registry
static std::unordered_map<std::string, HleFn>& registry() {
    static std::unordered_map<std::string, HleFn> r;   // function-local: safe static-init order
    return r;
}

void hle_register(const char* name, HleFn fn) { registry()[name] = fn; }

HleFn hle_find(const std::string& name) {
    auto it = registry().find(name);
    return it == registry().end() ? nullptr : it->second;
}

std::size_t hle_count() { return registry().size(); }

// ------------------------------------------------------------------------------- CallCtx
std::uint64_t CallCtx::x(int i) const {
    if (i < 8) return cpu.jit().GetRegister(static_cast<std::size_t>(i));
    return mem.r64(cpu.jit().GetSP() + 8 * static_cast<std::uint64_t>(i - 8));
}

float CallCtx::f(int i) const {
    const auto v = cpu.jit().GetVector(static_cast<std::size_t>(i));
    const std::uint32_t bits = static_cast<std::uint32_t>(v[0]);
    float out;
    std::memcpy(&out, &bits, 4);
    return out;
}

double CallCtx::d(int i) const {
    const auto v = cpu.jit().GetVector(static_cast<std::size_t>(i));
    double out;
    std::memcpy(&out, &v[0], 8);
    return out;
}

void CallCtx::ret(std::uint64_t v) { cpu.jit().SetRegister(0, v); }

void CallCtx::ret_f(float v) {
    std::uint32_t bits;
    std::memcpy(&bits, &v, 4);
    cpu.jit().SetVector(0, {bits, 0});
}

void CallCtx::ret_d(double v) {
    std::uint64_t bits;
    std::memcpy(&bits, &v, 8);
    cpu.jit().SetVector(0, {bits, 0});
}

void CallCtx::ret_err(int e) {
    set_guest_errno(e);
    ret(~0ull);
}

// ------------------------------------------------------------------------------- errno
gaddr guest_errno_addr() { return this_thread().tls + 0x800; }
void set_guest_errno(int e) { rt().mem.w32(guest_errno_addr(), static_cast<std::uint32_t>(e)); }

// ------------------------------------------------------------------------------- varargs
VarArgs::VarArgs(const CallCtx& c, int named_gp, int named_fp)
    : c_(c), gp_(named_gp), fp_(named_fp), stack_(c.cpu.jit().GetSP()) {}

std::uint64_t VarArgs::next_int() {
    if (gp_ < 8) return c_.cpu.jit().GetRegister(static_cast<std::size_t>(gp_++));
    std::uint64_t v = c_.mem.r64(stack_);
    stack_ += 8;
    return v;
}

double VarArgs::next_double() {
    double out;
    if (fp_ < 8) {
        auto v = c_.cpu.jit().GetVector(static_cast<std::size_t>(fp_++));
        std::memcpy(&out, &v[0], 8);
        return out;
    }
    std::uint64_t bits = c_.mem.r64(stack_);
    stack_ += 8;
    std::memcpy(&out, &bits, 8);
    return out;
}

VaList::VaList(GuestMemory& mem, gaddr p)
    : mem_(mem), stack_(mem.r64(p)), gr_top_(mem.r64(p + 8)), vr_top_(mem.r64(p + 16)),
      gr_offs_(static_cast<std::int32_t>(mem.r32(p + 24))), vr_offs_(static_cast<std::int32_t>(mem.r32(p + 28))) {}

std::uint64_t VaList::next_int() {
    if (gr_offs_ < 0) {
        std::uint64_t v = mem_.r64(gr_top_ + gr_offs_);
        gr_offs_ += 8;
        return v;
    }
    std::uint64_t v = mem_.r64(stack_);
    stack_ += 8;
    return v;
}

double VaList::next_double() {
    std::uint64_t bits;
    if (vr_offs_ < 0) {
        bits = mem_.r64(vr_top_ + vr_offs_);
        vr_offs_ += 16;
    } else {
        bits = mem_.r64(stack_);
        stack_ += 8;
    }
    double out;
    std::memcpy(&out, &bits, 8);
    return out;
}

// ------------------------------------------------------------------------------- printf
std::string format_printf(GuestMemory& mem, std::string_view fmt, ArgSource& args) {
    std::string out;
    std::size_t i = 0;
    const std::size_t n = fmt.size();
    char spec[64], buf[512];
    while (i < n) {
        char ch = fmt[i];
        if (ch != '%') {
            out += ch;
            ++i;
            continue;
        }
        ++i;
        if (i < n && fmt[i] == '%') {
            out += '%';
            ++i;
            continue;
        }
        std::string flags, width, prec;
        bool has_prec = false;
        while (i < n && std::strchr("-+ #0'", fmt[i])) {
            if (fmt[i] != '\'') flags += fmt[i];
            ++i;
        }
        if (i < n && fmt[i] == '*') {
            width = std::to_string(static_cast<std::int32_t>(args.next_int()));
            ++i;
        }
        while (i < n && fmt[i] >= '0' && fmt[i] <= '9') width += fmt[i++];
        if (i < n && fmt[i] == '.') {
            has_prec = true;
            ++i;
            if (i < n && fmt[i] == '*') {
                prec = std::to_string(static_cast<std::int32_t>(args.next_int()));
                ++i;
            }
            while (i < n && fmt[i] >= '0' && fmt[i] <= '9') prec += fmt[i++];
            if (prec.empty()) prec = "0";
        }
        std::string len;
        while (i < n && std::strchr("hlLqjzt", fmt[i])) len += fmt[i++];
        if (i >= n) break;
        const char conv = fmt[i++];
        const bool wide = (len == "l" || len == "ll" || len == "q" || len == "j" || len == "z" || len == "t");
        std::snprintf(spec, sizeof spec, "%%%s%s%s%s", flags.c_str(), width.c_str(), has_prec ? "." : "", prec.c_str());
        std::string s = spec;
        switch (conv) {
        case 'd': case 'i': {
            std::int64_t v = static_cast<std::int64_t>(args.next_int());
            if (!wide) v = static_cast<std::int32_t>(v);
            if (len == "hh") v = static_cast<std::int8_t>(v);
            if (len == "h") v = static_cast<std::int16_t>(v);
            std::snprintf(buf, sizeof buf, (s + PRId64).c_str(), v);
            out += buf;
            break;
        }
        case 'u': case 'x': case 'X': case 'o': {
            std::uint64_t v = args.next_int();
            if (!wide) v &= 0xFFFFFFFFu;
            if (len == "hh") v &= 0xFF;
            if (len == "h") v &= 0xFFFF;
            const char* pf = conv == 'u' ? PRIu64 : conv == 'x' ? PRIx64 : conv == 'X' ? PRIX64 : PRIo64;
            std::snprintf(buf, sizeof buf, (s + pf).c_str(), v);
            out += buf;
            break;
        }
        case 'c':
            std::snprintf(buf, sizeof buf, (s + "c").c_str(), static_cast<int>(args.next_int() & 0xFF));
            out += buf;
            break;
        case 's': {
            gaddr p = args.next_int();
            std::string val;
            if (!p) val = "(null)";
            else if (len == "l") {
                for (gaddr q = p;; q += 4) {
                    std::uint32_t wc = mem.r32(q);
                    if (!wc) break;
                    val += wc < 0x80 ? static_cast<char>(wc) : '?';
                }
            } else val = std::string(mem.cstr(p));
            if (width.empty() && !has_prec) out += val;
            else {
                std::string tmp(val.size() + 128 + (width.empty() ? 0 : std::stoul(width)), '\0');
                int k = std::snprintf(tmp.data(), tmp.size(), (s + "s").c_str(), val.c_str());
                out.append(tmp.data(), static_cast<std::size_t>(k > 0 ? k : 0));
            }
            break;
        }
        case 'p':
            std::snprintf(buf, sizeof buf, "0x%" PRIx64, args.next_int());
            out += buf;
            break;
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A':
            std::snprintf(buf, sizeof buf, (s + conv).c_str(), args.next_double());
            out += buf;
            break;
        case 'n':
            args.next_int();
            break;
        default:
            out += '%';
            out += conv;
        }
    }
    return out;
}

}  // namespace m72
