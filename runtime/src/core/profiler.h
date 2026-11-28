#pragma once
// Debugging aid (Windows): with M72_PROFILE=<file> in the environment, a sampler thread pauses every
// registered game thread about once a millisecond and records where it was (host module + offset,
// or "jit" for recompiled game code), with the current frame number. Written to <file> at exit:
// "frame thread module offset" lines; tools/scripts/profile_report.py summarizes them.
#include <cstdint>
#include <functional>
#include <string>

namespace m72::profiler {

void start(std::function<std::uint64_t()> frame_counter);   // no-op unless M72_PROFILE is set
void register_current_thread(const char* name);            // call on each game thread
void unregister_current_thread();                          // ... and when it ends
void stop();                                                // writes the samples
// Guest mode (M72_PROFILE_GUEST=1 as well): the sampler asks the thread's running JIT to halt at the
// next block (request), and the run loop records the guest PC / LR (record). Names come from `sym`.
bool guest_mode();
void set_active_cpu(void* cpu);                             // the calling thread's innermost GuestCpu
void* active_cpu();
void record_guest(std::uint64_t pc, std::uint64_t lr);
void set_symbolizer(std::function<std::string(std::uint64_t)> sym);
void set_requester(std::function<void(void*)> request);    // halts the given GuestCpu for a sample

}  // namespace m72::profiler
