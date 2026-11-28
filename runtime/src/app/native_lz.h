#pragma once
// Native replacement for the game's asset decompressor (lzfastest::Decompressor::decompress), which
// the loader thread runs for nearly every resource a screen loads.
namespace m72 {
class Runtime;
}

namespace m72::app::native_lz {

// Redirects libgk.so's calls to the decompressor when its code is the one this port was written
// against (otherwise the game's own decompressor keeps running). M72_LZ_VERIFY=1 also runs the
// original on every call and compares (debugging).
bool install(Runtime& r);

}  // namespace m72::app::native_lz
