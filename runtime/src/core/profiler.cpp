#include "core/profiler.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include "core/log.h"

#ifdef _WIN32
#include <windows.h>
#include <timeapi.h>
#endif

namespace m72::profiler {

#ifdef _WIN32
namespace {
struct Thread {
    HANDLE h;
    std::string name;
    std::atomic<void*>* cpu;   // the thread's innermost running GuestCpu (guest mode)
};
thread_local std::atomic<void*> t_cpu{nullptr};
thread_local int t_index = -1;
struct GuestSample {
    std::uint64_t frame;
    int thread;
    std::uint64_t pc, lr;
};
std::vector<GuestSample> g_guest;
bool g_guest_mode = false;
std::function<std::string(std::uint64_t)> g_sym;
std::function<void(void*)> g_request;
struct Sample {
    std::uint64_t frame;
    std::uint32_t thread;
    std::uint64_t rip;
};
std::mutex g_mu;
std::vector<Thread> g_threads;
std::vector<Sample> g_samples;
std::atomic<bool> g_run{false};
std::thread g_sampler;
std::function<std::uint64_t()> g_frame;
std::string g_path;
}  // namespace

void start(std::function<std::uint64_t()> frame_counter) {
    const char* path = std::getenv("M72_PROFILE");
    if (!path || !*path) return;
    g_path = path;
    g_frame = std::move(frame_counter);
    g_guest_mode = std::getenv("M72_PROFILE_GUEST") != nullptr;
    g_run = true;
    g_sampler = std::thread([] {
        timeBeginPeriod(1);
        while (g_run) {
            std::vector<Thread> threads;
            {
                std::lock_guard lk(g_mu);
                threads = g_threads;
            }
            const std::uint64_t frame = g_frame ? g_frame() : 0;
            if (g_guest_mode) {   // ask each thread's JIT for a sample at its next block
                {
                    std::lock_guard lk(g_mu);   // threads that ended are unregistered under it
                    for (auto& t : g_threads)
                        if (void* cpu = t.cpu ? t.cpu->load() : nullptr; cpu && g_request) g_request(cpu);
                }
                Sleep(1);
                continue;
            }
            for (std::uint32_t i = 0; i < threads.size(); ++i) {
                if (SuspendThread(threads[i].h) == static_cast<DWORD>(-1)) continue;
                CONTEXT ctx{};
                ctx.ContextFlags = CONTEXT_CONTROL;
                if (GetThreadContext(threads[i].h, &ctx)) {
                    std::lock_guard lk(g_mu);
                    g_samples.push_back({frame, i, ctx.Rip});
                }
                ResumeThread(threads[i].h);
            }
            Sleep(1);
        }
        timeEndPeriod(1);
    });
    LOG_I("profiler: sampling into %s", g_path.c_str());
}

void register_current_thread(const char* name) {
    if (!std::getenv("M72_PROFILE")) return;
    HANDLE h = nullptr;
    DuplicateHandle(GetCurrentProcess(), GetCurrentThread(), GetCurrentProcess(), &h,
                    THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, 0);
    std::lock_guard lk(g_mu);
    t_index = static_cast<int>(g_threads.size());
    g_threads.push_back({h, name ? name : "?", &t_cpu});
}

void unregister_current_thread() {
    if (t_index < 0) return;
    std::lock_guard lk(g_mu);
    g_threads[static_cast<std::size_t>(t_index)].cpu = nullptr;   // its thread_local goes away
    t_cpu.store(nullptr);
}

bool guest_mode() { return g_guest_mode; }
void set_active_cpu(void* cpu) {
    if (!g_guest_mode) return t_cpu.store(cpu);
    std::lock_guard lk(g_mu);   // not while the sampler is asking this thread's JIT for a sample
    t_cpu.store(cpu);
}
void* active_cpu() { return t_cpu.load(); }
void set_symbolizer(std::function<std::string(std::uint64_t)> sym) { g_sym = std::move(sym); }
void set_requester(std::function<void(void*)> request) { g_request = std::move(request); }
void record_guest(std::uint64_t pc, std::uint64_t lr) {
    if (t_index < 0) return;
    const std::uint64_t frame = g_frame ? g_frame() : 0;
    std::lock_guard lk(g_mu);
    g_guest.push_back({frame, t_index, pc, lr});
}

void stop() {
    if (!g_run) return;
    g_run = false;
    if (g_sampler.joinable()) g_sampler.join();
    std::lock_guard lk(g_mu);
    std::unordered_map<std::uint64_t, std::string> modules;   // module base -> name
    std::FILE* f = std::fopen(g_path.c_str(), "wb");
    if (!f) return;
    if (g_guest_mode) {   // "frame thread guest function caller"
        std::unordered_map<std::uint64_t, std::string> names;
        auto name = [&](std::uint64_t a) -> const std::string& {
            auto it = names.find(a);
            if (it == names.end()) {
                std::string n = g_sym ? g_sym(a) : std::to_string(a);
                for (auto& ch : n)
                    if (ch == ' ') ch = '_';
                it = names.emplace(a, n).first;
            }
            return it->second;
        };
        for (const GuestSample& s : g_guest)
            std::fprintf(f, "%llu %s guest %s %s\n", static_cast<unsigned long long>(s.frame), g_threads[s.thread].name.c_str(),
                         name(s.pc).c_str(), name(s.lr).c_str());
        std::fclose(f);
        LOG_I("profiler: %zu guest samples written to %s", g_guest.size(), g_path.c_str());
        return;
    }
    for (const Sample& s : g_samples) {
        HMODULE mod = nullptr;
        std::string name = "jit";
        std::uint64_t off = s.rip;
        if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCWSTR>(s.rip), &mod) && mod) {
            const auto base = reinterpret_cast<std::uint64_t>(mod);
            auto it = modules.find(base);
            if (it == modules.end()) {
                char buf[MAX_PATH] = {};
                GetModuleFileNameA(mod, buf, MAX_PATH);
                std::string n = buf;
                n = n.substr(n.find_last_of("\\/") + 1);
                it = modules.emplace(base, n).first;
            }
            name = it->second;
            off = s.rip - base;
        }
        std::fprintf(f, "%llu %s %s %#llx\n", static_cast<unsigned long long>(s.frame), g_threads[s.thread].name.c_str(),
                     name.c_str(), static_cast<unsigned long long>(off));
    }
    std::fclose(f);
    LOG_I("profiler: %zu samples written to %s", g_samples.size(), g_path.c_str());
}
#else
void start(std::function<std::uint64_t()>) {}
void register_current_thread(const char*) {}
void unregister_current_thread() {}
void stop() {}
bool guest_mode() { return false; }
void set_active_cpu(void*) {}
void* active_cpu() { return nullptr; }
void record_guest(std::uint64_t, std::uint64_t) {}
void set_symbolizer(std::function<std::string(std::uint64_t)>) {}
void set_requester(std::function<void(void*)>) {}
#endif

}  // namespace m72::profiler
