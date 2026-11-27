#pragma once
// Game patches: Python code (runtime/patches/m72_patches.py, built into the executable) that runs
// inside the game's own Python 2.7 interpreter. The engine starts a fresh interpreter for every
// scene; libgk calls Py_InitializeEx through its PLT, so that slot is pointed at a host hook that
// starts the interpreter and then runs the patches (same thread, interpreter lock held).
#include <string>

namespace m72 {
class Runtime;
}

namespace m72::app::patches {

// Extra Python source (e.g. a debug/trace script given with --py) run right after the patches.
void add_script(std::string name, std::string source);

// Hook interpreter start-up. Call after the libraries are loaded and relocated.
bool install(Runtime& r);

}  // namespace m72::app::patches
