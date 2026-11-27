"""Guest threads for the boot explorer: a preemptive round-robin scheduler on one Unicorn CPU.

* Each guest thread keeps a saved Unicorn context. The scheduler runs a thread for SLICE instructions
  (preemption) or until it blocks inside an HLE call.
* Blocking HLE calls are *re-entrant*: they save the context with PC still on the import thunk and stop
  emulation. When the thread is resumed the thunk hook fires again and the HLE function re-checks its
  condition (`t.pending` carries state across the retry).
* Host-driven threads (the emulated Java UI thread) run a queue of guest calls one after another.
Also implements pthread sync objects, pipes and ALooper here because they all share wait/wake logic.
"""
import collections
import struct
import time

from emu import HLE, XREG, SP, PC, LR, MASK64, align_up
from hle_libc import set_errno, s32, s64, _fds

fn = HLE.fn
SLICE = 200_000          # instructions per time slice
EBUSY, ETIMEDOUT, EDEADLK, EAGAIN = 16, 110, 35, 11


class GThread:
    _next = 1

    def __init__(self, name):
        self.tid = 1000 + GThread._next
        GThread._next += 1
        self.name = name
        self.ctx = None
        self.init_regs = None
        self.state = "ready"          # ready | blocked | idle | done
        self.wait = None              # (kind, key, deadline)
        self.pending = None           # per-HLE retry state
        self.calls = collections.deque()  # host-queued guest calls: (callable -> (fn, args), on_done)
        self.on_done = None
        self.retval = 0
        self.joiners = []
        self.tls = 0
        self.insns = 0

    def __repr__(self):
        return f"<{self.name} tid={self.tid} {self.state} wait={self.wait}>"


class Scheduler:
    def __init__(self, emu):
        self.emu = emu
        self.threads = []
        self.cur = None
        self.stop_reason = None
        self.mutexes = {}     # addr -> {"type", "owner", "count"}
        self.conds = {}       # addr -> [threads]
        self.sems = {}        # addr -> value
        self.switches = 0
        self.thread_exit = emu.thunk("__thread_exit__")
        emu.sched = self

    # ---------------------------------------------------------------- thread creation
    def new_thread(self, name, start=None, arg=0, stack_size=1 << 20):
        emu = self.emu
        t = GThread(name)
        stack = emu.mmap_alloc(stack_size + 0x1000)
        t.tls = emu.heap.malloc(0x1000, 0x1000)
        emu.w(t.tls, b"\0" * 0x1000)
        emu.w64(t.tls + 0x28, 0x5AFE5AFE12345678)       # TLS_SLOT_STACK_GUARD
        emu.w64(t.tls + 0x08, t.tid)                     # TLS_SLOT_THREAD_ID (opaque)
        t.init_regs = {"sp": (stack + stack_size + 0x1000 - 0x100) & ~0xF, "tls": t.tls}
        if start is not None:
            t.init_regs.update(pc=start, x0=arg, lr=self.thread_exit)
        else:
            t.state = "idle"
        self.threads.append(t)
        return t

    def queue_call(self, t, make_call, on_done=None):
        """make_call() -> (fn_addr, [args]) evaluated lazily when the call starts."""
        t.calls.append((make_call, on_done))
        if t.state == "idle":
            t.state = "ready"
            t.need_call = True

    # ---------------------------------------------------------------- context switching
    def _switch_in(self, t):
        uc = self.emu.uc
        self.cur = t
        self.emu.state["cur_thread"] = t.tid
        if t.ctx is not None:
            uc.context_restore(t.ctx)
        r = t.init_regs
        if r:                                   # first time this thread runs
            from unicorn.arm64_const import UC_ARM64_REG_TPIDR_EL0
            uc.reg_write(SP, r["sp"])
            uc.reg_write(UC_ARM64_REG_TPIDR_EL0, r["tls"])
            if "pc" in r:                       # pthread start routine
                uc.reg_write(XREG[0], r["x0"])
                uc.reg_write(LR, r["lr"])
                uc.reg_write(PC, r["pc"])
            t.init_regs = None
        if getattr(t, "need_call", False):      # host-driven thread: begin next queued call
            t.need_call = False
            self._start_next_call(t)

    def _start_next_call(self, t):
        uc = self.emu.uc
        make_call, on_done = t.calls.popleft()
        f, args = make_call()
        for i, v in enumerate(args):
            uc.reg_write(XREG[i], v & MASK64)
        uc.reg_write(LR, self.emu.magic_ret)
        uc.reg_write(PC, f)
        t.on_done = on_done
        self.emu.log.write(f"[{t.name}] call {self.emu.sym(f)}({', '.join(hex(a) for a in args)})\n")

    def _pick(self):
        n = len(self.threads)
        start = (self.threads.index(self.cur) + 1) if self.cur in self.threads else 0
        for i in range(n):
            t = self.threads[(start + i) % n]
            if t.state == "ready":
                return t
        return None

    def run(self, until=lambda: False, max_seconds=600):
        uc, emu = self.emu.uc, self.emu
        t_end = time.time() + max_seconds
        while not until():
            if time.time() > t_end:
                emu.log.write("!! scheduler time budget exhausted\n")
                return "timeout"
            t = self._pick()
            if t is None:
                if self._wake_timed():
                    continue
                emu.log.write("!! all threads blocked (deadlock or waiting for host input):\n")
                for th in self.threads:
                    emu.log.write(f"     {th!r} pc={emu.sym(self._pc_of(th))}\n")
                return "blocked"
            self._switch_in(t)
            self.stop_reason = None
            self.switches += 1
            pc = uc.reg_read(PC)
            uc.emu_start(pc, MASK64, count=SLICE)
            if self.stop_reason == "block":
                pass
            elif self.stop_reason == "exit":
                t.state = "done"
                for j in t.joiners:
                    self.wake(j)
                emu.log.write(f"[{t.name}] exited retval={t.retval:#x}\n")
            elif self.stop_reason == "call_done":
                r = uc.reg_read(XREG[0])
                t.ctx = uc.context_save()
                cb, t.on_done = t.on_done, None
                if cb:
                    cb(r)
                if t.calls:
                    t.state, t.need_call = "ready", True
                else:
                    t.state = "idle"
            elif self.stop_reason == "halt":
                return "halt"
            else:
                t.ctx = uc.context_save()   # preempted
        return "until"

    def _pc_of(self, t):
        if t.ctx is None:
            return (t.init_regs or {}).get("pc", 0)
        cur = self.emu.uc.context_save()
        self.emu.uc.context_restore(t.ctx)
        pc = self.emu.uc.reg_read(PC)
        self.emu.uc.context_restore(cur)
        return pc

    # ---------------------------------------------------------------- blocking primitives
    def block(self, kind, key, timeout_s=None):
        """Called from inside an HLE function. Parks the current thread; the HLE call will be retried."""
        t = self.cur
        if self.emu.nest > 0:
            # cannot switch away from a nested host->guest call; spin by returning to the caller
            self.emu.log.write(f"!! block({kind}) inside nested call from {self.emu.sym(self.emu.reg(LR))}"
                               f" -> not blocking\n")
            return False
        t.state = "blocked"
        t.wait = (kind, key, time.time() + timeout_s if timeout_s is not None else None)
        t.ctx = self.emu.uc.context_save()
        self.stop_reason = "block"
        self.emu.uc.emu_stop()
        return True

    def yield_now(self):
        t = self.cur
        if self.emu.nest > 0:
            return False
        t.pending = ("yield",)
        t.state = "ready"
        t.wait = None
        t.ctx = self.emu.uc.context_save()
        self.stop_reason = "block"
        self.emu.uc.emu_stop()
        return True

    def wake(self, t, reason="signal"):
        if t.state == "blocked":
            t.state = "ready"
            t.wait = None
            t.wake_reason = reason

    def wake_all(self, kind, key):
        for t in self.threads:
            if t.state == "blocked" and t.wait and t.wait[0] == kind and t.wait[1] == key:
                self.wake(t)

    def _wake_timed(self):
        timed = [t for t in self.threads if t.state == "blocked" and t.wait and t.wait[2] is not None]
        if not timed:
            return False
        t = min(timed, key=lambda x: x.wait[2])
        self.wake(t, "timeout")
        return True


def S(emu):
    return emu.sched


# ======================================================================== pthread threads
@fn("pthread_create", sig="pppp")
def _pthread_create(emu, tp, attr, start, arg):
    s = S(emu)
    t = s.new_thread(f"thread{len(s.threads)}:{emu.sym(start).split('!')[-1][:40]}", start, arg)
    if tp:
        emu.w64(tp, t.tid)
    emu.log.write(f"  pthread_create(start={emu.sym(start)}, arg={arg:#x}) -> {t.name}\n")
    return 0


@fn("pthread_exit", sig="p", ret="v")
def _pthread_exit(emu, rv):
    s = S(emu)
    s.cur.retval = rv
    s.stop_reason = "exit"
    emu.uc.emu_stop()


@fn("pthread_self", ret="i")
def _pthread_self(emu):
    return S(emu).cur.tid if S(emu).cur else 1000


@fn("gettid", ret="i")
def _gettid(emu):
    return _pthread_self(emu)


@fn("pthread_join", sig="pp")
def _pthread_join(emu, tid, retp):
    s = S(emu)
    t = next((x for x in s.threads if x.tid == tid), None)
    if t is None:
        return 3  # ESRCH
    if t.state != "done":
        t.joiners.append(s.cur)
        s.block("join", tid)
        return None
    if retp:
        emu.w64(retp, t.retval)
    return 0


@fn("pthread_detach", sig="p")
def _pthread_detach(emu, tid):
    return 0


# ======================================================================== mutexes
def _mutex(emu, m):
    s = S(emu)
    mx = s.mutexes.get(m)
    if mx is None:
        typ = (emu.r32(m) >> 14) & 3          # bionic static initializers encode the type here
        mx = s.mutexes[m] = {"type": typ, "owner": None, "count": 0}
    return mx


@fn("pthread_mutexattr_init", sig="p")
def _mattr_init(emu, a):
    emu.w32(a, 0)
    return 0


@fn("pthread_mutexattr_settype", sig="pi")
def _mattr_settype(emu, a, typ):
    emu.w32(a, typ & 3)
    return 0


@fn("pthread_mutexattr_destroy", "pthread_condattr_init", "pthread_condattr_destroy",
    "pthread_condattr_setclock", sig="p")
def _attr_nop(emu, a):
    return 0


@fn("pthread_mutex_init", sig="pp")
def _mutex_init(emu, m, attr):
    typ = emu.r32(attr) & 3 if attr else 0
    emu.w32(m, typ << 14)
    S(emu).mutexes[m] = {"type": typ, "owner": None, "count": 0}
    return 0


@fn("pthread_mutex_destroy", sig="p")
def _mutex_destroy(emu, m):
    S(emu).mutexes.pop(m, None)
    return 0


def mutex_try(emu, m):
    s, mx = S(emu), _mutex(emu, m)
    me = s.cur.tid if s.cur else 0
    if mx["owner"] is None:
        mx["owner"], mx["count"] = me, 1
        return 0
    if mx["owner"] == me:
        if mx["type"] == 1:      # recursive
            mx["count"] += 1
            return 0
        return EDEADLK if mx["type"] == 2 else EBUSY
    return EBUSY


def mutex_release(emu, m):
    s, mx = S(emu), _mutex(emu, m)
    if mx["count"] > 1:
        mx["count"] -= 1
        return
    mx["owner"], mx["count"] = None, 0
    s.wake_all("mutex", m)


@fn("pthread_mutex_lock", sig="p")
def _mutex_lock(emu, m):
    r = mutex_try(emu, m)
    if r == EBUSY:
        if S(emu).block("mutex", m):
            return None
        return 0  # nested-call fallback: pretend we got it
    return r


@fn("pthread_mutex_trylock", sig="p")
def _mutex_trylock(emu, m):
    return mutex_try(emu, m)


@fn("pthread_mutex_unlock", sig="p")
def _mutex_unlock(emu, m):
    mutex_release(emu, m)
    return 0


# ======================================================================== condition variables
@fn("pthread_cond_init", "pthread_cond_destroy", sig="pp")
def _cond_init(emu, c, a):
    return 0


def _cond_wait_common(emu, c, m, timeout_s):
    s = S(emu)
    t = s.cur
    p = t.pending
    if p and p[0] == "cond" and p[1] == c:
        # resumed: either signalled or timed out -> re-acquire the mutex
        timed_out = p[3] or getattr(t, "wake_reason", None) == "timeout"
        t.pending = ("cond", c, m, timed_out)
        if mutex_try(emu, m) == EBUSY:
            s.block("mutex", m)
            return None
        t.pending = None
        return ETIMEDOUT if timed_out and timeout_s is not None else 0
    mutex_release(emu, m)
    t.pending = ("cond", c, m, False)
    t.wake_reason = None
    if not s.block("cond", c, timeout_s):
        t.pending = None
        mutex_try(emu, m)
        return 0
    return None


@fn("pthread_cond_wait", sig="pp")
def _cond_wait(emu, c, m):
    return _cond_wait_common(emu, c, m, None)


@fn("pthread_cond_timedwait", sig="ppp")
def _cond_timedwait(emu, c, m, abstime):
    sec, nsec = struct.unpack("<qq", emu.mem(abstime, 16))
    return _cond_wait_common(emu, c, m, max(0.0, sec + nsec / 1e9 - time.time()))


@fn("pthread_cond_signal", sig="p")
def _cond_signal(emu, c):
    for t in S(emu).threads:
        if t.state == "blocked" and t.wait and t.wait[:2] == ("cond", c):
            S(emu).wake(t)
            break
    return 0


@fn("pthread_cond_broadcast", sig="p")
def _cond_broadcast(emu, c):
    S(emu).wake_all("cond", c)
    return 0


# ======================================================================== semaphores
@fn("sem_init", sig="pii")
def _sem_init(emu, sem, pshared, val):
    S(emu).sems[sem] = val & 0xFFFFFFFF
    return 0


@fn("sem_destroy", sig="p")
def _sem_destroy(emu, sem):
    S(emu).sems.pop(sem, None)
    return 0


@fn("sem_post", sig="p")
def _sem_post(emu, sem):
    s = S(emu)
    s.sems[sem] = s.sems.get(sem, 0) + 1
    s.wake_all("sem", sem)
    return 0


def _sem_wait_common(emu, sem, timeout_s, try_only=False):
    s = S(emu)
    t = s.cur
    if s.sems.get(sem, 0) > 0:
        s.sems[sem] -= 1
        t.pending = None
        return 0
    if try_only:
        set_errno(emu, EAGAIN)
        return MASK64
    if t.pending and t.pending[0] == "sem" and getattr(t, "wake_reason", None) == "timeout":
        t.pending = None
        set_errno(emu, ETIMEDOUT)
        return MASK64
    t.pending = ("sem", sem)
    t.wake_reason = None
    return None if s.block("sem", sem, timeout_s) else 0


@fn("sem_wait", sig="p")
def _sem_wait(emu, sem):
    return _sem_wait_common(emu, sem, None)


@fn("sem_trywait", sig="p")
def _sem_trywait(emu, sem):
    return _sem_wait_common(emu, sem, None, try_only=True)


@fn("sem_timedwait", sig="pp")
def _sem_timedwait(emu, sem, abstime):
    sec, nsec = struct.unpack("<qq", emu.mem(abstime, 16))
    return _sem_wait_common(emu, sem, max(0.0, sec + nsec / 1e9 - time.time()))


# ======================================================================== sleeping / yielding
def _yielding(emu):
    t = S(emu).cur
    if t and t.pending == ("yield",):
        t.pending = None
        return 0
    return None if S(emu).yield_now() else 0


@fn("nanosleep", sig="pp")
def _nanosleep(emu, req, rem):
    return _yielding(emu)


@fn("usleep", "sleep", "sched_yield", sig="i")
def _usleep(emu, n):
    return _yielding(emu)


# ======================================================================== pipes
class Pipe:
    def __init__(self):
        self.buf = bytearray()
        self.closed_w = False


class PipeEnd:
    def __init__(self, pipe, is_read):
        self.pipe, self.is_read = pipe, is_read
        self.name = "<pipe>"

    def close(self):
        if not self.is_read:
            self.pipe.closed_w = True


@fn("pipe", sig="p")
def _pipe(emu, fdsp):
    p = Pipe()
    fds = _fds(emu)
    r = max([2] + list(fds)) + 1
    fds[r] = PipeEnd(p, True)
    w = r + 1
    fds[w] = PipeEnd(p, False)
    emu.w(fdsp, struct.pack("<ii", r, w))
    return 0


def pipe_readable(emu, fd):
    f = _fds(emu).get(fd)
    return isinstance(f, PipeEnd) and f.is_read and bool(f.pipe.buf)


def hook_fd_io():
    """Wrap read()/write() from hle_libc so pipes work and wake waiters."""
    read_fn, rsig, rret = HLE.table["read"]
    write_fn, wsig, wret = HLE.table["write"]

    def read(emu, fd, buf, n):
        f = _fds(emu).get(s32(fd))
        if isinstance(f, PipeEnd):
            if not f.pipe.buf:
                if f.pipe.closed_w:
                    return 0
                return None if S(emu).block("pipe", id(f.pipe)) else 0
            d = bytes(f.pipe.buf[:n])
            del f.pipe.buf[:n]
            emu.w(buf, d)
            return len(d)
        return read_fn(emu, fd, buf, n)

    def write(emu, fd, buf, n):
        f = _fds(emu).get(s32(fd))
        if isinstance(f, PipeEnd):
            f.pipe.buf += emu.mem(buf, n)
            S(emu).wake_all("pipe", id(f.pipe))
            S(emu).wake_all("looper", None)
            return n
        return write_fn(emu, fd, buf, n)

    HLE.table["read"] = (read, rsig, rret)
    HLE.table["write"] = (write, wsig, wret)


hook_fd_io()


# ======================================================================== ALooper
ALOOPER_POLL_TIMEOUT, ALOOPER_POLL_CALLBACK = -3, -2


class Looper:
    def __init__(self, ptr):
        self.ptr = ptr
        self.fds = {}        # fd -> (ident, events, callback, data)
        self.queues = {}     # AInputQueue ptr -> (ident, callback, data)


def _loopers(emu):
    return emu.state.setdefault("loopers", {})


@fn("ALooper_prepare", sig="i")
def _alooper_prepare(emu, opts):
    s = S(emu)
    loopers = _loopers(emu)
    key = s.cur.tid
    if key not in loopers:
        ptr = emu.alloc_data(64)
        loopers[key] = Looper(ptr)
        emu.state.setdefault("looper_by_ptr", {})[ptr] = loopers[key]
    return loopers[key].ptr


@fn("ALooper_forThread", ret="i")
def _alooper_for_thread(emu):
    lp = _loopers(emu).get(S(emu).cur.tid)
    return lp.ptr if lp else 0


@fn("ALooper_addFd", sig="piiipp")
def _alooper_addfd(emu, looper, fd, ident, events, cb, data):
    lp = emu.state["looper_by_ptr"][looper]
    lp.fds[s32(fd)] = (s32(ident), events, cb, data)
    return 1


@fn("ALooper_removeFd", sig="pi")
def _alooper_removefd(emu, looper, fd):
    lp = emu.state["looper_by_ptr"].get(looper)
    if lp:
        lp.fds.pop(s32(fd), None)
    return 1


@fn("ALooper_wake", sig="p", ret="v")
def _alooper_wake(emu, looper):
    S(emu).wake_all("looper", None)


@fn("ALooper_pollAll", "ALooper_pollOnce", sig="ippp")
def _alooper_pollall(emu, timeout, outfd, outevents, outdata):
    timeout = s32(timeout)
    s = S(emu)
    t = s.cur
    lp = _loopers(emu).get(t.tid)
    if lp is not None:
        for fd, (ident, events, cb, data) in lp.fds.items():
            if pipe_readable(emu, fd):
                t.pending = None
                if outfd:
                    emu.w32(outfd, fd)
                if outevents:
                    emu.w32(outevents, 1)
                if outdata:
                    emu.w64(outdata, data)
                return ident
        iq = emu.state.get("input_queue")
        for q, (ident, cb, data) in lp.queues.items():
            if iq is not None and iq.ptr == q and iq.events:
                t.pending = None
                if outdata:
                    emu.w64(outdata, data)
                return ident
    if timeout == 0:
        return ALOOPER_POLL_TIMEOUT
    if t.pending and t.pending[0] == "looper" and getattr(t, "wake_reason", None) == "timeout":
        t.pending = None
        return ALOOPER_POLL_TIMEOUT
    t.pending = ("looper",)
    t.wake_reason = None
    return None if s.block("looper", None, timeout / 1000 if timeout > 0 else None) else ALOOPER_POLL_TIMEOUT
