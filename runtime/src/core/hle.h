#pragma once
// HLE ("high-level emulation") framework: host implementations of functions the guest imports.
// Every import is bound to a thunk (`SVC #n; RET`); dynarmic's CallSVC lands in Runtime::dispatch_svc,
// which builds a CallCtx and calls the registered HleFn. Arguments follow AAPCS64.
#include <cstdint>
#include <string>
#include <string_view>

#include "core/guest_memory.h"

namespace m72 {

class GuestCpu;
class Runtime;

struct CallCtx {
    GuestCpu& cpu;
    Runtime& rt;
    GuestMemory& mem;

    std::uint64_t x(int i) const;      // integer/pointer argument i (X0..X7, then stack)
    float f(int i) const;              // float argument i (S0..S7)
    double d(int i) const;             // double argument i (D0..D7)
    std::string_view str(int i) const { return mem.cstr(x(i)); }
    std::int32_t i32(int i) const { return static_cast<std::int32_t>(x(i)); }

    void ret(std::uint64_t v);
    void ret_f(float v);
    void ret_d(double v);
    void ret_err(int err);             // set errno and return -1
};

using HleFn = void (*)(CallCtx&);

void hle_register(const char* name, HleFn fn);
HleFn hle_find(const std::string& name);
std::size_t hle_count();

struct HleReg {
    HleReg(const char* name, HleFn fn) { hle_register(name, fn); }
};

#define M72_CAT2(a, b) a##b
#define M72_CAT(a, b) M72_CAT2(a, b)
// Define an HLE function for a C symbol: HLE_FN(strlen) { c.ret(...); }
#define HLE_FN(sym)                                                                     \
    static void M72_CAT(hle_impl_, sym)(::m72::CallCtx & c);                            \
    static ::m72::HleReg M72_CAT(hle_reg_, sym)(#sym, M72_CAT(hle_impl_, sym));         \
    static void M72_CAT(hle_impl_, sym)([[maybe_unused]] ::m72::CallCtx & c)
// Same, for names that are not C identifiers (e.g. "JNI::FindClass"): HLE_NAMED(id, "name")
#define HLE_NAMED(id, name)                                                             \
    static void M72_CAT(hle_impl_, id)(::m72::CallCtx & c);                             \
    static ::m72::HleReg M72_CAT(hle_reg_, id)(name, M72_CAT(hle_impl_, id));           \
    static void M72_CAT(hle_impl_, id)([[maybe_unused]] ::m72::CallCtx & c)

// Sources of variadic arguments: the register/stack tail of a call, or an AAPCS64 va_list.
class ArgSource {
public:
    virtual ~ArgSource() = default;
    virtual std::uint64_t next_int() = 0;
    virtual double next_double() = 0;
};

class VarArgs final : public ArgSource {
public:
    // `named_gp` / `named_fp`: how many GP / FP registers the named parameters used.
    VarArgs(const CallCtx& c, int named_gp, int named_fp);
    std::uint64_t next_int() override;
    double next_double() override;

private:
    const CallCtx& c_;
    int gp_, fp_;
    gaddr stack_;
};

class VaList final : public ArgSource {
public:
    VaList(GuestMemory& mem, gaddr va_list_ptr);
    std::uint64_t next_int() override;
    double next_double() override;

private:
    GuestMemory& mem_;
    gaddr stack_, gr_top_, vr_top_;
    std::int32_t gr_offs_, vr_offs_;
};

// C printf formatting over guest memory (%d %i %u %x %X %o %c %s %ls %p %f %e %g %a %n %%).
std::string format_printf(GuestMemory& mem, std::string_view fmt, ArgSource& args);

// errno of the calling guest thread (lives in guest TLS).
void set_guest_errno(int e);
gaddr guest_errno_addr();

}  // namespace m72
