#include "app/game_patches.h"

#include <cstdio>
#include <string>
#include <utility>
#include <vector>

#include "core/cpu.h"
#include "core/elf_loader.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/runtime.h"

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
    const auto rv = static_cast<std::int32_t>(guest_call(g_run_simple_string, {command(c.rt)}));
    if (rv != 0) LOG_E("game patches: the patch script raised an exception (see [guest stderr] lines above)");
    else if (n == 1) LOG_I("game patches: applied (they are re-applied for every scene's interpreter)");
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
    return true;
}

}  // namespace m72::app::patches
