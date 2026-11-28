#pragma once
// Where the time goes between two frames, for the "hitch" log lines (eglSwapBuffers): host work the
// game waits on (texture uploads, shader compiles, file reads); the rest is the game's own code.
#include <atomic>
#include <chrono>
#include <cstdint>

namespace m72::perf {

enum Kind { kTexture, kShader, kFileRead, kFileOpen, kSleep, kKinds };

struct Counters {
    std::atomic<std::int64_t> ns[kKinds] = {};
    std::atomic<std::int64_t> count[kKinds] = {};
    std::atomic<std::int64_t> bytes{0};   // file reads
};
Counters& counters();

inline std::int64_t now_ns() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

class Scope {
public:
    explicit Scope(Kind k) : k_(k), t0_(now_ns()) {}
    ~Scope() {
        counters().ns[k_] += now_ns() - t0_;
        ++counters().count[k_];
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

private:
    Kind k_;
    std::int64_t t0_;
};

}  // namespace m72::perf
