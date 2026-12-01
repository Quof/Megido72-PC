// pthreads on real host threads. Guest sync objects are keyed by guest address; the guest-side
// bytes are only used to read bionic's static-initializer type bits.
#include <cstdlib>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>

#include "core/cpu.h"
#include "core/hle.h"
#include "core/log.h"
#include "core/perf.h"
#include "core/profiler.h"
#include "core/runtime.h"
#include "platform/platform.h"

using namespace m72;

namespace {
constexpr int kEBUSY = 16, kEDEADLK = 35, kEPERM = 1, kETIMEDOUT = 110, kEAGAIN = 11, kESRCH = 3;

struct GuestMutex {
    std::mutex m;
    std::condition_variable cv;
    std::uint32_t owner = 0;
    int count = 0;
    int type = 0;   // 0 normal, 1 recursive, 2 errorcheck

    int lock(std::uint32_t me) {
        std::unique_lock lk(m);
        if (owner == me) {
            if (type == 1) { ++count; return 0; }
            if (type == 2) return kEDEADLK;
        }
        cv.wait(lk, [&] { return owner == 0; });
        owner = me;
        count = 1;
        return 0;
    }
    int trylock(std::uint32_t me) {
        std::lock_guard lk(m);
        if (owner == 0) { owner = me; count = 1; return 0; }
        if (owner == me && type == 1) { ++count; return 0; }
        return kEBUSY;
    }
    int unlock(std::uint32_t me) {
        std::lock_guard lk(m);
        if (owner != me && type == 2) return kEPERM;
        if (--count > 0) return 0;
        owner = 0;
        count = 0;
        cv.notify_one();
        return 0;
    }
};

struct GuestCond {
    std::mutex m;
    std::condition_variable cv;
    std::uint64_t seq = 0;
};

struct GuestSem {
    std::mutex m;
    std::condition_variable cv;
    std::int64_t value = 0;
};

struct GuestRwLock {
    std::mutex m;
    std::condition_variable cv;
    int readers = 0;
    std::uint32_t writer = 0;
};

template <class T>
struct Registry {
    std::mutex mu;
    std::unordered_map<gaddr, std::unique_ptr<T>> map;
    T& get(gaddr a, const std::function<void(T&)>& init = nullptr) {
        std::lock_guard lk(mu);
        auto& p = map[a];
        if (!p) {
            p = std::make_unique<T>();
            if (init) init(*p);
        }
        return *p;
    }
    void erase(gaddr a) {
        std::lock_guard lk(mu);
        map.erase(a);
    }
};
Registry<GuestMutex> g_mutexes;
Registry<GuestCond> g_conds;
Registry<GuestSem> g_sems;
Registry<GuestRwLock> g_rwlocks;

std::uint32_t me() { return this_thread().tid; }

GuestMutex& mutex_at(CallCtx& c, gaddr a) {
    return g_mutexes.get(a, [&](GuestMutex& m) { m.type = static_cast<int>((c.mem.r32(a) >> 14) & 3); });
}

std::chrono::system_clock::time_point abstime(CallCtx& c, gaddr ts) {
    const auto sec = static_cast<std::int64_t>(c.mem.r64(ts)), nsec = static_cast<std::int64_t>(c.mem.r64(ts + 8));
    return std::chrono::system_clock::time_point(std::chrono::seconds(sec)) +
           std::chrono::duration_cast<std::chrono::system_clock::duration>(std::chrono::nanoseconds(nsec));
}
}  // namespace

// ------------------------------------------------------------------------------ mutex
HLE_FN(pthread_mutexattr_init) { c.mem.w32(c.x(0), 0); c.ret(0); }
HLE_FN(pthread_mutexattr_destroy) { c.ret(0); }
HLE_FN(pthread_mutexattr_settype) { c.mem.w32(c.x(0), static_cast<std::uint32_t>(c.x(1) & 3)); c.ret(0); }
HLE_FN(pthread_mutex_init) {
    const int type = c.x(1) ? static_cast<int>(c.mem.r32(c.x(1)) & 3) : 0;
    c.mem.w32(c.x(0), static_cast<std::uint32_t>(type << 14));
    g_mutexes.erase(c.x(0));
    mutex_at(c, c.x(0)).type = type;
    c.ret(0);
}
HLE_FN(pthread_mutex_destroy) { g_mutexes.erase(c.x(0)); c.ret(0); }
HLE_FN(pthread_mutex_lock) { c.ret(static_cast<std::uint64_t>(mutex_at(c, c.x(0)).lock(me()))); }
HLE_FN(pthread_mutex_trylock) { c.ret(static_cast<std::uint64_t>(mutex_at(c, c.x(0)).trylock(me()))); }
HLE_FN(pthread_mutex_unlock) { c.ret(static_cast<std::uint64_t>(mutex_at(c, c.x(0)).unlock(me()))); }

// ------------------------------------------------------------------------------ condition variables
HLE_FN(pthread_condattr_init) { c.ret(0); }
HLE_FN(pthread_condattr_destroy) { c.ret(0); }
HLE_FN(pthread_condattr_setclock) { c.ret(0); }
HLE_FN(pthread_cond_init) { g_conds.erase(c.x(0)); c.ret(0); }
HLE_FN(pthread_cond_destroy) { g_conds.erase(c.x(0)); c.ret(0); }

static int cond_wait(CallCtx& c, gaddr cond, gaddr mtx, const std::chrono::system_clock::time_point* deadline) {
    GuestCond& cv = g_conds.get(cond);
    GuestMutex& gm = mutex_at(c, mtx);
    const std::uint32_t self = me();
    std::unique_lock ck(cv.m);                  // held while releasing the guest mutex: no lost wakeups
    int saved;
    {
        std::lock_guard lk(gm.m);
        saved = gm.count;
        gm.owner = 0;
        gm.count = 0;
        gm.cv.notify_one();
    }
    const std::uint64_t seq0 = cv.seq;
    bool signalled = true;
    if (deadline) signalled = cv.cv.wait_until(ck, *deadline, [&] { return cv.seq != seq0; });
    else cv.cv.wait(ck, [&] { return cv.seq != seq0; });
    ck.unlock();
    {
        std::unique_lock lk(gm.m);
        gm.cv.wait(lk, [&] { return gm.owner == 0; });
        gm.owner = self;
        gm.count = saved;
    }
    return signalled ? 0 : kETIMEDOUT;
}
HLE_FN(pthread_cond_wait) { c.ret(static_cast<std::uint64_t>(cond_wait(c, c.x(0), c.x(1), nullptr))); }
HLE_FN(pthread_cond_timedwait) {
    auto dl = abstime(c, c.x(2));
    c.ret(static_cast<std::uint64_t>(cond_wait(c, c.x(0), c.x(1), &dl)));
}
HLE_FN(pthread_cond_signal) {
    GuestCond& cv = g_conds.get(c.x(0));
    std::lock_guard lk(cv.m);
    ++cv.seq;
    cv.cv.notify_one();
    c.ret(0);
}
HLE_FN(pthread_cond_broadcast) {
    GuestCond& cv = g_conds.get(c.x(0));
    std::lock_guard lk(cv.m);
    ++cv.seq;
    cv.cv.notify_all();
    c.ret(0);
}

// ------------------------------------------------------------------------------ rwlocks
HLE_FN(pthread_rwlock_init) { g_rwlocks.erase(c.x(0)); c.ret(0); }
HLE_FN(pthread_rwlock_destroy) { g_rwlocks.erase(c.x(0)); c.ret(0); }
HLE_FN(pthread_rwlock_rdlock) {
    auto& l = g_rwlocks.get(c.x(0));
    std::unique_lock lk(l.m);
    l.cv.wait(lk, [&] { return l.writer == 0; });
    ++l.readers;
    c.ret(0);
}
HLE_FN(pthread_rwlock_wrlock) {
    auto& l = g_rwlocks.get(c.x(0));
    std::unique_lock lk(l.m);
    l.cv.wait(lk, [&] { return l.writer == 0 && l.readers == 0; });
    l.writer = me();
    c.ret(0);
}
HLE_FN(pthread_rwlock_unlock) {
    auto& l = g_rwlocks.get(c.x(0));
    std::lock_guard lk(l.m);
    if (l.writer == me()) l.writer = 0;
    else if (l.readers > 0) --l.readers;
    l.cv.notify_all();
    c.ret(0);
}

// ------------------------------------------------------------------------------ semaphores
HLE_FN(sem_init) {
    g_sems.erase(c.x(0));
    g_sems.get(c.x(0)).value = static_cast<std::uint32_t>(c.x(2));
    c.ret(0);
}
HLE_FN(sem_destroy) { g_sems.erase(c.x(0)); c.ret(0); }
HLE_FN(sem_post) {
    auto& s = g_sems.get(c.x(0));
    std::lock_guard lk(s.m);
    ++s.value;
    s.cv.notify_one();
    c.ret(0);
}
HLE_FN(sem_wait) {
    auto& s = g_sems.get(c.x(0));
    std::unique_lock lk(s.m);
    s.cv.wait(lk, [&] { return s.value > 0; });
    --s.value;
    c.ret(0);
}
HLE_FN(sem_trywait) {
    auto& s = g_sems.get(c.x(0));
    std::lock_guard lk(s.m);
    if (s.value <= 0) return c.ret_err(kEAGAIN);
    --s.value;
    c.ret(0);
}
HLE_FN(sem_timedwait) {
    auto& s = g_sems.get(c.x(0));
    const auto dl = abstime(c, c.x(1));
    std::unique_lock lk(s.m);
    if (!s.cv.wait_until(lk, dl, [&] { return s.value > 0; })) return c.ret_err(kETIMEDOUT);
    --s.value;
    c.ret(0);
}

// ------------------------------------------------------------------------------ thread-specific data, once
static std::atomic<std::uint32_t> g_next_key{1};
static thread_local std::unordered_map<std::uint32_t, std::uint64_t> t_specific;
HLE_FN(pthread_key_create) { c.mem.w32(c.x(0), g_next_key.fetch_add(1)); c.ret(0); }
HLE_FN(pthread_key_delete) { c.ret(0); }
HLE_FN(pthread_getspecific) {
    auto it = t_specific.find(static_cast<std::uint32_t>(c.x(0)));
    c.ret(it == t_specific.end() ? 0 : it->second);
}
HLE_FN(pthread_setspecific) { t_specific[static_cast<std::uint32_t>(c.x(0))] = c.x(1); c.ret(0); }

static std::recursive_mutex g_once_mu;
HLE_FN(pthread_once) {
    std::lock_guard lk(g_once_mu);
    if (c.mem.r32(c.x(0)) == 0) {
        c.mem.w32(c.x(0), 1);
        guest_call(c.x(1));
    }
    c.ret(0);
}

// ------------------------------------------------------------------------------ threads
namespace {
struct HostThread {
    std::thread th;
    std::mutex m;
    std::condition_variable cv;
    bool done = false;
    bool detached = false;      // nobody will join it: forgotten when it ends
    std::uint64_t retval = 0;
};
std::mutex g_threads_mu;
std::unordered_map<std::uint64_t, std::shared_ptr<HostThread>> g_threads;
std::atomic<std::uint64_t> g_next_pthread{0x7000};
}  // namespace

HLE_FN(pthread_create) {
    const gaddr out = c.x(0), start = c.x(2), arg = c.x(3);
    std::uint64_t stack = 1 << 20;   // (the game asks for 4 KiB to 1 MiB)
    auto ht = std::make_shared<HostThread>();
    ht->detached = c.x(1) && (c.mem.r32(c.x(1)) & 1);   // pthread_attr_setdetachstate
    const std::uint64_t handle = g_next_pthread.fetch_add(0x10);
    std::string name = c.rt.sym(start);
    name = name.substr(name.find('!') + 1);
    if (name.size() > 40) name.resize(40);
    {
        std::lock_guard lk(g_threads_mu);
        g_threads[handle] = ht;
    }
    if (out) c.mem.w64(out, handle);
    LOG_I("pthread_create(%s, arg=%#llx) -> %#llx", c.rt.sym(start).c_str(), (unsigned long long)arg,
          (unsigned long long)handle);
    ht->th = std::thread([ht, handle, start, arg, stack, name] {
        platform::set_thread_name(name.c_str());
        profiler::register_current_thread(name.c_str());
        attach_guest_thread(name.c_str(), stack);
        std::uint64_t r = guest_call(start, {arg});
        if (this_thread().exit_value) r = this_thread().exit_value;
        profiler::unregister_current_thread();
        detach_guest_thread();   // frees its guest stack and TLS
        bool forget;
        {
            std::lock_guard lk(ht->m);
            ht->retval = r;
            ht->done = true;
            forget = ht->detached;
            ht->cv.notify_all();
        }
        if (forget) {
            std::lock_guard lk(g_threads_mu);
            g_threads.erase(handle);
        }
        LOG_I("guest thread %s exited", name.c_str());
    });
    ht->th.detach();
    c.ret(0);
}
HLE_FN(pthread_join) {
    std::shared_ptr<HostThread> ht;
    {
        std::lock_guard lk(g_threads_mu);
        auto it = g_threads.find(c.x(0));
        if (it == g_threads.end()) return c.ret(kESRCH);
        ht = it->second;
    }
    {
        std::unique_lock lk(ht->m);
        ht->cv.wait(lk, [&] { return ht->done; });
        if (c.x(1)) c.mem.w64(c.x(1), ht->retval);
    }
    {
        std::lock_guard lk(g_threads_mu);   // joined: the handle is gone
        g_threads.erase(c.x(0));
    }
    c.ret(0);
}
HLE_FN(pthread_detach) {
    std::shared_ptr<HostThread> ht;
    {
        std::lock_guard lk(g_threads_mu);
        auto it = g_threads.find(c.x(0));
        if (it != g_threads.end()) ht = it->second;
    }
    if (ht) {
        bool done;
        {
            std::lock_guard lk(ht->m);
            ht->detached = true;
            done = ht->done;
        }
        if (done) {
            std::lock_guard lk(g_threads_mu);
            g_threads.erase(c.x(0));
        }
    }
    c.ret(0);
}
HLE_FN(pthread_exit) {
    this_thread().exit_value = c.x(0);
    c.cpu.on_thread_exit();
}
HLE_FN(pthread_self) { c.ret(this_thread().tid); }
HLE_FN(pthread_equal) { c.ret(c.x(0) == c.x(1) ? 1 : 0); }
HLE_FN(pthread_attr_init) { std::memset(c.mem.ptr(c.x(0)), 0, 56); c.ret(0); }
HLE_FN(pthread_attr_destroy) { c.ret(0); }
HLE_FN(pthread_attr_setdetachstate) {   // bionic keeps it in the attribute's flags word (bit 0 = detached)
    const std::uint32_t flags = c.mem.r32(c.x(0));
    c.mem.w32(c.x(0), c.x(1) == 1 ? flags | 1u : flags & ~1u);
    c.ret(0);
}
HLE_FN(pthread_attr_setstacksize) { c.ret(0); }
HLE_FN(pthread_setname_np) { c.ret(0); }
HLE_FN(sched_yield) { std::this_thread::yield(); c.ret(0); }
HLE_FN(nanosleep) {
    const auto sec = static_cast<std::int64_t>(c.mem.r64(c.x(0))), ns = static_cast<std::int64_t>(c.mem.r64(c.x(0) + 8));
    platform::sleep_ns(sec * 1000000000 + ns);   // precise: the game paces its frames with this
    c.ret(0);
}
HLE_FN(usleep) {
    // the game's script thread waiting (counted for the "hitch" log lines)
    static thread_local const bool counted = this_thread().name.find("PythonThread") != std::string::npos;
    const std::int64_t t0 = counted ? perf::now_ns() : 0;
    platform::sleep_ns(static_cast<std::int64_t>(c.x(0) & 0xFFFFFFFF) * 1000);
    if (counted) {
        perf::counters().ns[perf::kSleep] += perf::now_ns() - t0;
        ++perf::counters().count[perf::kSleep];
    }
    c.ret(0);
}
HLE_FN(sleep) { std::this_thread::sleep_for(std::chrono::seconds(c.x(0) & 0xFFFFFFFF)); c.ret(0); }
