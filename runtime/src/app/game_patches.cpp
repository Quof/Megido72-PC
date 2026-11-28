#include "app/game_patches.h"

#include <chrono>
#include <cstdio>
#include <mutex>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "core/cpu.h"
#include "core/elf_loader.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"
#include "platform/platform.h"

namespace m72::app::patches {

namespace {
const char kPatchSource[] =
#include "m72_patches.inc"
    ;

std::vector<std::pair<std::string, std::string>> g_scripts = {{"m72_patches.py", kPatchSource}};
gaddr g_real_init = 0;          // libgk's Py_InitializeEx
gaddr g_run_simple_string = 0;  // libgk's PyRun_SimpleString
gaddr g_command = 0;            // the Python command (guest string), built on first use
int g_interpreters = 0;

// A Python 2 string literal (ASCII; everything else escaped).
std::string py_literal(const std::string& s) {
    std::string out = "'";
    for (const unsigned char ch : s) {
        switch (ch) {
        case '\\': out += "\\\\"; break;
        case '\'': out += "\\'"; break;
        case '\n': out += "\\n"; break;
        case '\t': out += "\\t"; break;
        case '\r': break;
        default:
            if (ch < 0x20 || ch >= 0x7f) {
                char buf[8];
                std::snprintf(buf, sizeof buf, "\\x%02x", ch);
                out += buf;
            } else {
                out += static_cast<char>(ch);
            }
        }
    }
    return out + "'";
}

gaddr command(Runtime& r) {
    if (g_command) return g_command;
    // Each script gets a fresh globals dict, so nothing is added to the game's __main__.
    std::string cmd;
    for (const auto& [name, src] : g_scripts) {
        const std::string mod = name.substr(0, name.find('.'));
        cmd += "exec compile(" + py_literal(src) + ", " + py_literal(name) + ", 'exec') in {'__name__': " +
               py_literal(mod) + ", '__builtins__': __builtins__}\n";
    }
    g_command = r.mem.new_cstr(cmd);
    return g_command;
}

// The engine starts a new Python interpreter for every scene (Py_Finalize + Py_InitializeEx), so the
// patches are applied right after each start, on the same thread, before any game script runs.
HLE_NAMED(m72_py_initialize_ex, "m72::Py_InitializeEx") {
    guest_call(g_real_init, {c.x(0)});
    const int n = ++g_interpreters;
    const auto t0 = std::chrono::steady_clock::now();
    const auto rv = static_cast<std::int32_t>(guest_call(g_run_simple_string, {command(c.rt)}));
    LOG_I("game patches: interpreter %d patched in %lld ms", n,
          static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - t0).count()));
    if (rv != 0) LOG_E("game patches: the patch script raised an exception (see [guest stderr] lines above)");
    else if (n == 1) LOG_I("game patches: applied (they are re-applied for every scene's interpreter)");
    c.ret(0);
}
// MVGL::Utilities::SleepThread(ms, us) is usleep(ms * 1000 + us). Loading a screen waits for hundreds
// of resources one after another, each with "built yet? no: sleep 1 ms" loops, so every wait costs at
// least 1 ms even when the work took microseconds. In the functions below, which wait with such a loop
// and nothing else (until a flag changes, however long it takes), the 1 ms naps are ~50 us checks
// instead. Everywhere else the naps keep their length: some waits count them as a timeout
// (SoundPlayer::UnloadStrm gives the audio callback 999 naps to finish decoding, then frees the
// decoder anyway), and shorter naps would cut those timeouts short.
constexpr const char* kQuickWaits[] = {
    "_ZN4MVGL9Utilities8Resource13IsFinishBuildEb+",          // Resource::IsFinishBuild
    "_ZN4MVGL9Utilities8Resource10IsEndBuildEb+",             // Resource::IsEndBuild
    "_ZN4MVGE12SceneManagerD2Ev+",                            // SceneManager::~SceneManager
    "_ZN4MVGL9Utilities15ResourceManager14UnloadDatabaseEPKc+",   // ResourceManager::UnloadDatabase
    "_ZN4MVGL9Utilities15ResourceManager11UnloadAllDBEv+",    // ResourceManager::UnloadAllDB
    "_ZN4MVGL9Utilities15ResourceManager8ShutdownEv+",        // ResourceManager::Shutdown
};

bool quick_wait_site(Runtime& r, gaddr ret) {
    static std::mutex mu;
    static std::unordered_map<gaddr, bool> known;   // return address -> one of kQuickWaits
    std::lock_guard lk(mu);
    auto it = known.find(ret);
    if (it != known.end()) return it->second;
    const std::string where = r.sym(ret);
    bool quick = false;
    for (const char* f : kQuickWaits)
        if (where.find(std::string("libgk.so!") + f) == 0) quick = true;
    known.emplace(ret, quick);
    LOG_I("SleepThread(1 ms) from %s: %s", where.c_str(), quick ? "~50 us checks" : "1 ms naps");
    return quick;
}

HLE_NAMED(m72_sleep_thread, "m72::SleepThread") {
    const auto ms = static_cast<std::int32_t>(c.x(0)), us = static_cast<std::int32_t>(c.x(1));
    if (ms == 1 && us == 0 && quick_wait_site(c.rt, c.cpu.jit().GetRegister(30))) {
        platform::sleep_ns(50'000);
    } else {
        const std::int64_t total_us = static_cast<std::int64_t>(ms) * 1000 + us;
        if (total_us > 0) platform::sleep_ns(total_us * 1000);
    }
    c.ret(0);
}
}  // namespace

void add_script(std::string name, std::string source) {
    g_scripts.emplace_back(std::move(name), std::move(source));
}

bool install(Runtime& r) {
    GuestLib* gk = r.lib("libgk.so");
    g_real_init = gk->export_addr("Py_InitializeEx");
    g_run_simple_string = gk->export_addr("PyRun_SimpleString");
    if (!g_real_init || !g_run_simple_string) {
        LOG_W("game patches: Python entry points not found in libgk.so; patches disabled");
        return false;
    }
    const int slots = gk->redirect_plt(r.mem, "Py_InitializeEx", r.thunk("m72::Py_InitializeEx"));
    if (slots == 0) {
        LOG_W("game patches: libgk.so does not call Py_InitializeEx through its PLT; patches disabled");
        return false;
    }
    LOG_I("game patches: %zu script(s) hooked to interpreter start", g_scripts.size());
    if (gk->redirect_plt(r.mem, "_ZN4MVGL9Utilities11SleepThreadEii", r.thunk("m72::SleepThread")) == 0)
        LOG_W("game patches: MVGL::Utilities::SleepThread not found; load waits keep their 1 ms naps");
    return true;
}

}  // namespace m72::app::patches
