#include "core/cpu.h"

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>

#include "core/log.h"
#include "core/profiler.h"
#include "core/runtime.h"

namespace m72 {

using Dynarmic::A64::Vector;

GuestCpu::GuestCpu(Runtime& rt, std::size_t code_cache_bytes) : rt_(rt), processor_id_(rt.acquire_processor_id()) {
    Dynarmic::A64::UserConfig conf;
    conf.callbacks = this;
    conf.processor_id = processor_id_;
    conf.global_monitor = &rt.monitor();
    conf.tpidr_el0 = &tpidr_el0;
    conf.tpidrro_el0 = &tpidrro_el0;
    conf.fastmem_pointer = reinterpret_cast<std::uintptr_t>(rt.mem.base());
    conf.fastmem_address_space_bits = GuestMemory::kAddressBits;
    conf.silently_mirror_fastmem = false;
    conf.recompile_on_fastmem_failure = true;
    conf.enable_cycle_counting = false;
    conf.define_unpredictable_behaviour = true;
    conf.cntfrq_el0 = 19'200'000;              // common Android SoC timer frequency
    conf.code_cache_size = code_cache_bytes;
    jit_ = std::make_unique<Dynarmic::A64::Jit>(conf);
}

GuestCpu::~GuestCpu() {
    jit_.reset();
    rt_.release_processor_id(processor_id_);
}

void GuestCpu::request_sample() { jit_->HaltExecution(Dynarmic::HaltReason::UserDefined3); }

std::uint64_t GuestCpu::call(gaddr fn, std::initializer_list<std::uint64_t> args, gaddr sp,
                             std::initializer_list<double> fargs) {
    auto& j = *jit_;
    std::size_t i = 0;
    for (auto a : args) j.SetRegister(i++, a);
    i = 0;
    for (double d : fargs) {
        std::uint64_t bits;
        std::memcpy(&bits, &d, 8);
        j.SetVector(i++, Vector{bits, 0});
    }
    j.SetRegister(30, rt_.host_return_thunk());
    j.SetSP(sp & ~0xFull);
    j.SetPC(fn);
    j.SetPstate(0);
    returned_ = exited_ = false;
    static const bool sampling = profiler::guest_mode();
    void* const outer = sampling ? profiler::active_cpu() : nullptr;
    if (sampling) profiler::set_active_cpu(this);
    while (!returned_ && !exited_ && !fault_ && !rt_.fatal()) {
        const auto why = j.Run();
        if (sampling && Dynarmic::Has(why, Dynarmic::HaltReason::UserDefined3)) profiler::record_guest(j.GetPC(), j.GetRegister(30));
    }
    if (sampling) profiler::set_active_cpu(outer);
    return j.GetRegister(0);
}

void GuestCpu::on_host_return() {
    returned_ = true;
    jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

void GuestCpu::on_thread_exit() {
    exited_ = true;
    this_thread().exit_value = jit_->GetRegister(0);
    jit_->HaltExecution(Dynarmic::HaltReason::UserDefined1);
}

void GuestCpu::raise_fault(const char* what, gaddr addr) {
    if (!fault_) {
        const gaddr pc = jit_->GetPC();
        LOG_E("guest fault: %s at %#llx  pc=%s  lr=%s  thread=%s", what, (unsigned long long)addr,
              rt_.sym(pc).c_str(), rt_.sym(jit_->GetRegister(30)).c_str(), this_thread().name.c_str());
        rt_.dump_backtrace(*this);
    }
    fault_ = true;
    rt_.set_fatal();
    jit_->HaltExecution(Dynarmic::HaltReason::UserDefined2);
}

// ---- memory callbacks: only reached when fastmem faults (unmapped or out of range) -------------
template <class T>
T GuestCpu::read_slow(gaddr a) {
    if (!rt_.mem.is_mapped(a, sizeof(T))) {
        raise_fault("read from unmapped memory", a);
        return T{};
    }
    return rt_.mem.read<T>(a);
}

template <class T>
void GuestCpu::write_slow(gaddr a, T v) {
    if (!rt_.mem.is_mapped(a, sizeof(T))) {
        raise_fault("write to unmapped memory", a);
        return;
    }
    rt_.mem.write<T>(a, v);
}

std::optional<std::uint32_t> GuestCpu::MemoryReadCode(Dynarmic::A64::VAddr a) {
    if (!rt_.mem.is_mapped(a, 4)) return std::nullopt;
    return rt_.mem.read<std::uint32_t>(a);
}
std::uint8_t GuestCpu::MemoryRead8(Dynarmic::A64::VAddr a) { return read_slow<std::uint8_t>(a); }
std::uint16_t GuestCpu::MemoryRead16(Dynarmic::A64::VAddr a) { return read_slow<std::uint16_t>(a); }
std::uint32_t GuestCpu::MemoryRead32(Dynarmic::A64::VAddr a) { return read_slow<std::uint32_t>(a); }
std::uint64_t GuestCpu::MemoryRead64(Dynarmic::A64::VAddr a) { return read_slow<std::uint64_t>(a); }
Vector GuestCpu::MemoryRead128(Dynarmic::A64::VAddr a) {
    return Vector{read_slow<std::uint64_t>(a), read_slow<std::uint64_t>(a + 8)};
}
void GuestCpu::MemoryWrite8(Dynarmic::A64::VAddr a, std::uint8_t v) { write_slow(a, v); }
void GuestCpu::MemoryWrite16(Dynarmic::A64::VAddr a, std::uint16_t v) { write_slow(a, v); }
void GuestCpu::MemoryWrite32(Dynarmic::A64::VAddr a, std::uint32_t v) { write_slow(a, v); }
void GuestCpu::MemoryWrite64(Dynarmic::A64::VAddr a, std::uint64_t v) { write_slow(a, v); }
void GuestCpu::MemoryWrite128(Dynarmic::A64::VAddr a, Vector v) {
    write_slow(a, v[0]);
    write_slow(a + 8, v[1]);
}

// ---- exclusive stores (STXR family): compare-and-swap on the host copy of guest memory ----------
template <class T>
static bool cas(GuestMemory& mem, gaddr a, T value, T expected) {
    std::atomic_ref<T> ref(*mem.ptr<T>(a));
    return ref.compare_exchange_strong(expected, value, std::memory_order_seq_cst);
}

bool GuestCpu::MemoryWriteExclusive8(Dynarmic::A64::VAddr a, std::uint8_t v, std::uint8_t e) { return cas(rt_.mem, a, v, e); }
bool GuestCpu::MemoryWriteExclusive16(Dynarmic::A64::VAddr a, std::uint16_t v, std::uint16_t e) { return cas(rt_.mem, a, v, e); }
bool GuestCpu::MemoryWriteExclusive32(Dynarmic::A64::VAddr a, std::uint32_t v, std::uint32_t e) { return cas(rt_.mem, a, v, e); }
bool GuestCpu::MemoryWriteExclusive64(Dynarmic::A64::VAddr a, std::uint64_t v, std::uint64_t e) { return cas(rt_.mem, a, v, e); }

bool GuestCpu::MemoryWriteExclusive128(Dynarmic::A64::VAddr a, Vector v, Vector e) {
    // 128-bit exclusives (LDXP/STXP) are rare; serialize them with a global lock.
    static std::mutex mu;
    std::lock_guard lk(mu);
    auto* p = rt_.mem.ptr<std::uint64_t>(a);
    if (p[0] != e[0] || p[1] != e[1]) return false;
    p[0] = v[0];
    p[1] = v[1];
    return true;
}

// ---- control flow callbacks ---------------------------------------------------------------------
void GuestCpu::CallSVC(std::uint32_t swi) { rt_.dispatch_svc(*this, swi); }

void GuestCpu::InterpreterFallback(Dynarmic::A64::VAddr pc, std::size_t n) {
    LOG_E("dynarmic cannot JIT %zu instruction(s) at %s", n, rt_.sym(pc).c_str());
    raise_fault("unsupported instruction", pc);
}

void GuestCpu::ExceptionRaised(Dynarmic::A64::VAddr pc, Dynarmic::A64::Exception e) {
    using E = Dynarmic::A64::Exception;
    switch (e) {
    case E::WaitForInterrupt: case E::WaitForEvent: case E::SendEvent: case E::SendEventLocal: case E::Yield:
        return;   // hint instructions: nothing to do
    default:
        LOG_E("guest exception %d at %s", static_cast<int>(e), rt_.sym(pc).c_str());
        raise_fault("CPU exception", pc);
    }
}

std::uint64_t GuestCpu::GetCNTPCT() {
    using namespace std::chrono;
    const auto ns = duration_cast<nanoseconds>(steady_clock::now().time_since_epoch()).count();
    return static_cast<std::uint64_t>(ns) / 1000 * 192 / 10;   // 19.2 MHz
}

// ================================================================================ thread context
ThreadCtx& this_thread() {
    thread_local ThreadCtx ctx;
    return ctx;
}

void attach_guest_thread(const char* name, std::uint64_t stack_size) {
    ThreadCtx& t = this_thread();
    if (t.tls) return;
    Runtime& r = rt();
    t.tid = r.next_tid();
    t.name = name;
    t.stack_lo = r.mem.mmap().alloc(stack_size + 0x1000, 0x1000);
    t.stack_hi = t.stack_lo + stack_size + 0x1000;
    t.tls = r.mem.mmap().alloc(0x1000, 0x1000);
    if (!t.stack_lo || !t.tls) {
        LOG_E("no guest memory left for the stack of thread %s", name);
        std::abort();
    }
    std::memset(r.mem.ptr(t.tls), 0, 0x1000);
    r.mem.w64(t.tls + 0x08, t.tid);                         // TLS_SLOT_THREAD_ID (opaque)
    r.mem.w64(t.tls + 0x28, 0x5AFE5AFE12345678ull);         // TLS_SLOT_STACK_GUARD
}

void detach_guest_thread() {
    ThreadCtx& t = this_thread();
    t.cpus.clear();
    t.depth = -1;
    // The thread's guest code is over: its stack and TLS block go back to the arena (the game starts
    // a short-lived thread for many small jobs, e.g. one per sound it unloads).
    Runtime& r = rt();
    if (t.stack_lo) r.mem.mmap().free(t.stack_lo);
    if (t.tls) r.mem.mmap().free(t.tls);
    t.stack_lo = t.stack_hi = t.tls = 0;
}

std::uint64_t guest_call(gaddr fn, std::initializer_list<std::uint64_t> args, std::initializer_list<double> fargs) {
    ThreadCtx& t = this_thread();
    Runtime& r = rt();
    const int depth = t.depth + 1;
    while (static_cast<int>(t.cpus.size()) <= depth) {
        // depth 0 runs the thread's main code: bigger code cache. Nested calls are short helpers.
        t.cpus.push_back(std::make_unique<GuestCpu>(r, depth == 0 ? (128u << 20) : (16u << 20)));
    }
    GuestCpu& cpu = *t.cpus[static_cast<std::size_t>(depth)];
    cpu.tpidr_el0 = t.tls;
    gaddr sp = (depth == 0) ? t.stack_hi - 0x100 : t.cpus[static_cast<std::size_t>(depth - 1)]->jit().GetSP() - 0x400;
    t.depth = depth;
    const std::uint64_t ret = cpu.call(fn, args, sp, fargs);
    t.depth = depth - 1;
    return ret;
}

}  // namespace m72
