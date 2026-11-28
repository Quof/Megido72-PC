#pragma once
// One dynarmic A64 JIT instance = one guest CPU context. Each host thread that runs guest code owns a
// small stack of them: index 0 runs the thread's code, index k>0 serves host->guest calls made from
// inside an HLE function at nesting depth k (a dynarmic Jit cannot be re-entered while running).
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <string>
#include <vector>

#include <dynarmic/interface/A64/a64.h>
#include <dynarmic/interface/A64/config.h>

#include "core/guest_memory.h"

namespace m72 {

class Runtime;

class GuestCpu final : public Dynarmic::A64::UserCallbacks {
public:
    GuestCpu(Runtime& rt, std::size_t code_cache_bytes);
    ~GuestCpu() override;

    Dynarmic::A64::Jit& jit() { return *jit_; }

    // Run guest function `fn` with integer args until it returns; returns X0.
    std::uint64_t call(gaddr fn, std::initializer_list<std::uint64_t> args, gaddr sp,
                       std::initializer_list<double> fargs = {});

    void on_host_return();            // SVC from the host-return thunk
    void on_thread_exit();            // SVC from the thread-exit thunk
    void raise_fault(const char* what, gaddr addr);
    void request_sample();   // profiler (guest mode): halt at the next block so the run loop records the PC
    bool faulted() const { return fault_; }

    std::uint64_t tpidr_el0 = 0;
    std::uint64_t tpidrro_el0 = 0;

    // ---- dynarmic callbacks
    std::optional<std::uint32_t> MemoryReadCode(Dynarmic::A64::VAddr vaddr) override;
    std::uint8_t MemoryRead8(Dynarmic::A64::VAddr vaddr) override;
    std::uint16_t MemoryRead16(Dynarmic::A64::VAddr vaddr) override;
    std::uint32_t MemoryRead32(Dynarmic::A64::VAddr vaddr) override;
    std::uint64_t MemoryRead64(Dynarmic::A64::VAddr vaddr) override;
    Dynarmic::A64::Vector MemoryRead128(Dynarmic::A64::VAddr vaddr) override;
    void MemoryWrite8(Dynarmic::A64::VAddr vaddr, std::uint8_t value) override;
    void MemoryWrite16(Dynarmic::A64::VAddr vaddr, std::uint16_t value) override;
    void MemoryWrite32(Dynarmic::A64::VAddr vaddr, std::uint32_t value) override;
    void MemoryWrite64(Dynarmic::A64::VAddr vaddr, std::uint64_t value) override;
    void MemoryWrite128(Dynarmic::A64::VAddr vaddr, Dynarmic::A64::Vector value) override;
    bool MemoryWriteExclusive8(Dynarmic::A64::VAddr vaddr, std::uint8_t value, std::uint8_t expected) override;
    bool MemoryWriteExclusive16(Dynarmic::A64::VAddr vaddr, std::uint16_t value, std::uint16_t expected) override;
    bool MemoryWriteExclusive32(Dynarmic::A64::VAddr vaddr, std::uint32_t value, std::uint32_t expected) override;
    bool MemoryWriteExclusive64(Dynarmic::A64::VAddr vaddr, std::uint64_t value, std::uint64_t expected) override;
    bool MemoryWriteExclusive128(Dynarmic::A64::VAddr vaddr, Dynarmic::A64::Vector value,
                                 Dynarmic::A64::Vector expected) override;
    void InterpreterFallback(Dynarmic::A64::VAddr pc, std::size_t num_instructions) override;
    void CallSVC(std::uint32_t swi) override;
    void ExceptionRaised(Dynarmic::A64::VAddr pc, Dynarmic::A64::Exception exception) override;
    void AddTicks(std::uint64_t) override {}
    std::uint64_t GetTicksRemaining() override { return ~0ull >> 1; }
    std::uint64_t GetCNTPCT() override;

private:
    template <class T> T read_slow(gaddr a);
    template <class T> void write_slow(gaddr a, T v);

    Runtime& rt_;
    std::size_t processor_id_;
    std::unique_ptr<Dynarmic::A64::Jit> jit_;
    bool returned_ = false;
    bool exited_ = false;
    bool fault_ = false;
};

// Per-host-thread guest context.
struct ThreadCtx {
    std::uint32_t tid = 0;
    std::string name;
    gaddr tls = 0;                 // TPIDR_EL0 (bionic TLS slots; errno at +0x800)
    gaddr stack_lo = 0, stack_hi = 0;
    int depth = -1;                // current nesting depth into cpus
    std::vector<std::unique_ptr<GuestCpu>> cpus;
    std::uint64_t exit_value = 0;
};

ThreadCtx& this_thread();
// Prepare the calling host thread to run guest code (TLS + stack). Idempotent.
void attach_guest_thread(const char* name, std::uint64_t stack_size = 1 << 20);
// Release the calling thread's JIT contexts (must run while the Runtime is still alive).
void detach_guest_thread();
// Call a guest function from host code; safe from inside HLE functions (uses a nested CPU).
std::uint64_t guest_call(gaddr fn, std::initializer_list<std::uint64_t> args = {},
                         std::initializer_list<double> fargs = {});

}  // namespace m72
