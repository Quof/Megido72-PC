#include "core/runtime.h"

#include <cstdlib>
#include <algorithm>
#include <cinttypes>
#include <cstring>
#include <random>

#include "core/cpu.h"
#include "core/log.h"
#include "hle/apk.h"

namespace m72 {

static Runtime* g_runtime = nullptr;
Runtime& rt() { return *g_runtime; }

void hle_linux_syscall(CallCtx& c);   // hle/syscall.cpp

Runtime::Runtime(Options o) : opt(std::move(o)) {
    g_runtime = this;
    monitor_ = std::make_unique<Dynarmic::ExclusiveMonitor>(kMaxCpus);
    for (std::size_t i = kMaxCpus; i-- > 0;) free_cpu_ids_.push_back(i);
}

Runtime::~Runtime() {
    for (auto* t : thunks_) delete t;
}

std::size_t Runtime::acquire_processor_id() {
    std::lock_guard lk(cpu_ids_mu_);
    if (free_cpu_ids_.empty()) {
        LOG_E("too many guest CPU contexts (> %zu)", kMaxCpus);
        std::abort();
    }
    std::size_t id = free_cpu_ids_.back();
    free_cpu_ids_.pop_back();
    return id;
}

void Runtime::release_processor_id(std::size_t id) {
    std::lock_guard lk(cpu_ids_mu_);
    free_cpu_ids_.push_back(id);
}

// ------------------------------------------------------------------------------ thunks
static constexpr std::uint32_t svc(std::uint32_t imm) { return 0xD4000001u | (imm << 5); }
static constexpr std::uint32_t kRet = 0xD65F03C0u;

bool Runtime::init() {
    if (!mem.init()) return false;
    if (!mem.map(kThunkBase, kThunkSize)) return false;
    for (std::uint32_t i = 0; i < kMaxThunks; ++i) {
        mem.w32(kThunkBase + 8 * i, svc(i));
        mem.w32(kThunkBase + 8 * i + 4, kRet);
    }
    thunks_[kSvcHostReturn] = new Thunk{"__host_return__"};
    thunks_[kSvcThreadExit] = new Thunk{"__thread_exit__"};
    LOG_I("%zu HLE functions registered", hle_count());
    return true;
}

gaddr Runtime::thunk(const std::string& name) {
    std::lock_guard lk(thunk_mu_);
    auto it = thunk_index_.find(name);
    if (it != thunk_index_.end()) return kThunkBase + 8ull * it->second;
    const std::uint32_t idx = thunk_count_.load();
    if (idx >= kMaxThunks) {
        LOG_E("out of thunks");
        std::abort();
    }
    auto* t = new Thunk{name, hle_find(name)};
    thunks_[idx] = t;
    thunk_index_[name] = idx;
    thunk_count_.store(idx + 1, std::memory_order_release);
    return kThunkBase + 8ull * idx;
}

void Runtime::dispatch_svc(GuestCpu& cpu, std::uint32_t imm) {
    if (imm == kSvcSyscall) {
        CallCtx c{cpu, *this, mem};
        hle_linux_syscall(c);
        return;
    }
    if (imm == kSvcHostReturn) return cpu.on_host_return();
    if (imm == kSvcThreadExit) return cpu.on_thread_exit();
    Thunk* t = imm < kMaxThunks ? thunks_[imm] : nullptr;
    if (!t) {
        cpu.raise_fault("SVC with unknown thunk index", imm);
        return;
    }
    const std::uint64_t n = t->calls.fetch_add(1, std::memory_order_relaxed);
    CallCtx c{cpu, *this, mem};
    if (opt.trace_imports)
        LOG_T("%s(%#llx, %#llx, %#llx) <- %s", t->name.c_str(), (unsigned long long)c.x(0), (unsigned long long)c.x(1),
              (unsigned long long)c.x(2), sym(cpu.jit().GetRegister(30)).c_str());
    if (t->fn) {
        t->fn(c);
    } else {
        if (n < 3)
            LOG_W("UNIMPLEMENTED %s(%#llx, %#llx, %#llx) <- %s", t->name.c_str(), (unsigned long long)c.x(0),
                  (unsigned long long)c.x(1), (unsigned long long)c.x(2), sym(cpu.jit().GetRegister(30)).c_str());
        c.ret(0);
    }
    if (fatal() && !cpu.faulted()) cpu.jit().HaltExecution(Dynarmic::HaltReason::UserDefined2);
}

// ------------------------------------------------------------------------------ libraries
GuestLib* Runtime::lib(const std::string& name) {
    for (auto& l : libs)
        if (l->name == name) return l.get();
    return nullptr;
}

gaddr Runtime::data_symbol(const std::string& name) {
    auto it = data_syms_.find(name);
    if (it != data_syms_.end()) return it->second;
    gaddr p = 0;
    if (name.rfind("SL_IID_", 0) == 0) {
        // OpenSL ES interface IDs: pointer to a 16-byte GUID. Random but unique per name.
        gaddr guid = mem.alloc_data(16);
        std::mt19937_64 rng(std::hash<std::string>{}(name));
        mem.w64(guid, rng());
        mem.w64(guid + 8, rng());
        p = mem.alloc_data(8);
        mem.w64(p, guid);
        sl_iids_[guid] = name;
    } else if (name == "__sF") {
        p = sF_ = mem.alloc_data(3 * 152);
    } else if (name == "__stack_chk_guard") {
        p = mem.alloc_data(8);
        mem.w64(p, 0x5AFE5AFE12345678ull);
    } else if (name == "tzname") {
        p = mem.alloc_data(16);
        mem.w64(p, mem.new_cstr("JST"));
        mem.w64(p + 8, mem.new_cstr("JST"));
    }
    data_syms_[name] = p;
    return p;
}

static bool is_data_import(const std::string& n) {
    return n == "__sF" || n == "__stack_chk_guard" || n == "tzname" || n.rfind("SL_IID_", 0) == 0;
}

bool Runtime::load_libraries() {
    const char* order[] = {"libmobageemoji.so", "libsakasho.so", "libgk.so"};
    gaddr base = kLibBase;
    apk::Zip split;
    const bool from_apk = !opt.lib_apk.empty() && split.open(opt.lib_apk);
    for (const char* n : order) {
        auto l = std::make_unique<GuestLib>();
        bool ok;
        if (from_apk) {
            auto bytes = split.read(std::string("lib/arm64-v8a/") + n);   // native libs are stored uncompressed
            ok = l->load_image(mem, n, std::vector<char>(bytes.begin(), bytes.end()), base);
            l->path = opt.lib_apk + "!/lib/arm64-v8a/" + n;
        } else {
            ok = l->load(mem, opt.lib_dir + "/" + n, base);
        }
        if (!ok) return false;
        base = align_up(base + l->size + 0x100000, 0x1000000);
        libs.push_back(std::move(l));
    }
    // Symbol resolution order mirrors what the explorer validated: other guest libs first, except the
    // Sakasho SDK API, which is replaced by host stubs for libgk.
    for (auto& l : libs) {
        auto unresolved = l->relocate(mem, [&](const std::string& name, bool) -> gaddr {
            if (is_data_import(name)) return data_symbol(name);
            const bool sakasho_api = name.rfind("_ZN7Sakasho", 0) == 0 || name.rfind("_ZNK7Sakasho", 0) == 0;
            if (!(sakasho_api && l->name == "libgk.so")) {
                for (auto& other : libs) {
                    if (other.get() == l.get()) continue;
                    if (gaddr a = other->export_addr(name)) return a;
                }
            }
            return thunk(name);
        });
        for (auto& u : unresolved) LOG_W("%s: unresolved %s", l->name.c_str(), u.c_str());
    }
    std::size_t implemented = 0, total = 0;
    for (std::uint32_t i = kFirstThunk; i < thunk_count_.load(); ++i) {
        ++total;
        if (thunks_[i]->fn) ++implemented;
    }
    LOG_I("imports bound to thunks: %zu (%zu implemented on the host)", total, implemented);
    return true;
}

// ------------------------------------------------------------------------------ diagnostics
std::string Runtime::sym(gaddr a) const {
    char buf[512];
    if (a >= kThunkBase && a < kThunkBase + kThunkSize) {
        const std::uint32_t i = static_cast<std::uint32_t>((a - kThunkBase) / 8);
        std::snprintf(buf, sizeof buf, "<hle:%s>", thunks_[i] ? thunks_[i]->name.c_str() : "?");
        return buf;
    }
    for (auto& l : libs) {
        if (a < l->base || a >= l->base + l->size) continue;
        auto it = std::upper_bound(l->functions.begin(), l->functions.end(), std::make_pair(a, std::string("\xff")));
        if (it == l->functions.begin()) break;
        --it;
        std::snprintf(buf, sizeof buf, "%s!%s+%#llx", l->name.c_str(), it->second.c_str(),
                      (unsigned long long)(a - it->first));
        return buf;
    }
    std::snprintf(buf, sizeof buf, "%#llx", (unsigned long long)a);
    return buf;
}

void Runtime::dump_backtrace(GuestCpu& cpu) {
    auto& j = cpu.jit();
    LOG_E("  regs: x0=%#llx x1=%#llx x2=%#llx x3=%#llx sp=%#llx", (unsigned long long)j.GetRegister(0),
          (unsigned long long)j.GetRegister(1), (unsigned long long)j.GetRegister(2),
          (unsigned long long)j.GetRegister(3), (unsigned long long)j.GetSP());
    gaddr fp = j.GetRegister(29);
    for (int i = 0; i < 24 && mem.is_mapped(fp, 16); ++i) {
        const gaddr next = mem.r64(fp), ret = mem.r64(fp + 8);
        if (!ret) break;
        LOG_E("    #%d %s", i, sym(ret).c_str());
        if (next <= fp) break;
        fp = next;
    }
}

std::string Runtime::calls_since(std::vector<std::uint64_t>& snapshot, std::uint64_t* total) {
    const std::uint32_t n = thunk_count_.load();
    if (snapshot.size() < n) snapshot.resize(n, 0);
    std::vector<std::pair<std::uint64_t, std::uint32_t>> d;
    std::uint64_t sum = 0;
    for (std::uint32_t i = kFirstThunk; i < n; ++i) {
        const std::uint64_t now = thunks_[i] ? thunks_[i]->calls.load(std::memory_order_relaxed) : 0;
        const std::uint64_t delta = now - snapshot[i];
        snapshot[i] = now;
        sum += delta;
        if (delta) d.emplace_back(delta, i);
    }
    if (total) *total = sum;
    std::partial_sort(d.begin(), d.begin() + static_cast<std::ptrdiff_t>(std::min<std::size_t>(5, d.size())), d.end(),
                      [](const auto& a, const auto& b) { return a.first > b.first; });
    std::string top;
    for (std::size_t i = 0; i < d.size() && i < 5; ++i) top += thunks_[d[i].second]->name + "=" + std::to_string(d[i].first) + " ";
    return top;
}

void Runtime::print_stats() {
    std::vector<std::pair<std::uint64_t, std::string>> calls;
    std::string unimpl;
    for (std::uint32_t i = kFirstThunk; i < thunk_count_.load(); ++i) {
        auto* t = thunks_[i];
        const auto n = t->calls.load();
        if (!n) continue;
        calls.emplace_back(n, t->name);
        if (!t->fn) unimpl += t->name + "=" + std::to_string(n) + " ";
    }
    std::sort(calls.rbegin(), calls.rend());
    std::string top;
    for (std::size_t i = 0; i < calls.size() && i < 25; ++i) top += calls[i].second + "=" + std::to_string(calls[i].first) + " ";
    LOG_I("top host calls: %s", top.c_str());
    LOG_I("unimplemented functions called: %s", unimpl.empty() ? "(none)" : unimpl.c_str());
    LOG_I("guest heap: %.1f MB live, mmap arena top %.1f MB", mem.heap().live_bytes() / 1e6,
          (mem.mmap().top() - mem.mmap().base()) / 1e6);
}

}  // namespace m72
