#pragma once
#include <array>
#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <dynarmic/interface/exclusive_monitor.h>

#include "core/elf_loader.h"
#include "core/guest_memory.h"
#include "core/hle.h"

namespace m72 {

class GuestCpu;

struct Options {
    std::string root;            // project root (contains work/apk2 and com.dena.a12021245)
    std::string lib_dir;         // arm64 libs of the offline build (fallback: extracted folder)
    std::string lib_apk;         // config.arm64_v8a.apk: libs are read straight from here when set
    std::string base_apk, pack_apk;
    std::string game_files;      // the user's data folder (read-only)
    std::string save_dir;        // where the runtime writes
    std::string log_path;
    std::string stage = "init";
    bool trace_imports = false;
};

// SVC immediates: 0 = real Linux syscall (x8 = number); thunks start at kFirstThunk.
inline constexpr std::uint32_t kSvcSyscall = 0, kSvcHostReturn = 1, kSvcThreadExit = 2, kFirstThunk = 3;
inline constexpr std::size_t kMaxThunks = kThunkSize / 8;
inline constexpr std::size_t kMaxCpus = 256;

class Runtime {
public:
    explicit Runtime(Options o);
    ~Runtime();

    bool init();
    bool load_libraries();

    GuestMemory mem;
    Options opt;

    Dynarmic::ExclusiveMonitor& monitor() { return *monitor_; }
    std::size_t acquire_processor_id();
    void release_processor_id(std::size_t id);
    std::uint32_t next_tid() { return next_tid_.fetch_add(1); }

    // Thunks: one per imported function name. Address of the thunk for `name` (created on demand).
    gaddr thunk(const std::string& name);
    gaddr host_return_thunk() const { return kThunkBase + 8 * kSvcHostReturn; }
    gaddr thread_exit_thunk() const { return kThunkBase + 8 * kSvcThreadExit; }
    void dispatch_svc(GuestCpu& cpu, std::uint32_t imm);

    // Libraries
    std::vector<std::unique_ptr<GuestLib>> libs;
    GuestLib* lib(const std::string& name);
    gaddr data_symbol(const std::string& name);
    gaddr sF() const { return sF_; }
    // OpenSL ES: interface-ID GUID address -> "SL_IID_ENGINE" etc.
    std::string sl_iid_name(gaddr guid) const {
        auto it = sl_iids_.find(guid);
        return it == sl_iids_.end() ? "" : it->second;
    }

    // Diagnostics
    std::string sym(gaddr a) const;
    void dump_backtrace(GuestCpu& cpu);
    void print_stats();
    // Host calls since the last call with this snapshot: the 5 busiest ("name=count ...") and the total.
    std::string calls_since(std::vector<std::uint64_t>& snapshot, std::uint64_t* total);
    bool fatal() const { return fatal_.load(std::memory_order_relaxed); }
    void set_fatal() { fatal_ = true; }

private:
    struct Thunk {
        std::string name;
        HleFn fn = nullptr;
        std::atomic<std::uint64_t> calls{0};
    };
    std::unique_ptr<Dynarmic::ExclusiveMonitor> monitor_;
    std::mutex cpu_ids_mu_;
    std::vector<std::size_t> free_cpu_ids_;
    std::atomic<std::uint32_t> next_tid_{1001};

    std::mutex thunk_mu_;
    std::array<Thunk*, kMaxThunks> thunks_{};
    std::atomic<std::uint32_t> thunk_count_{kFirstThunk};
    std::unordered_map<std::string, std::uint32_t> thunk_index_;
    std::unordered_map<std::string, gaddr> data_syms_;
    std::unordered_map<gaddr, std::string> sl_iids_;
    gaddr sF_ = 0;
    std::atomic<bool> fatal_{false};
};

Runtime& rt();   // the process-wide runtime instance

}  // namespace m72
