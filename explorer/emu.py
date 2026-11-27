"""Core of the Phase-1 boot explorer: an AArch64 Unicorn instance plus an HLE (high-level emulation)
dispatcher for imported functions.

Every imported function is bound to a 4-byte "thunk" (a `ret` instruction) inside THUNK region.
A code hook restricted to that region fires before the `ret` executes, runs the Python HLE
implementation, writes the return value to X0/S0/D0, and then the `ret` returns to the caller.
"""
import bisect
import struct
import sys

from unicorn import (Uc, UcError, UC_ARCH_ARM64, UC_MODE_ARM, UC_HOOK_CODE, UC_HOOK_MEM_INVALID,
                     UC_PROT_ALL, UC_PROT_READ, UC_PROT_EXEC, UC_PROT_WRITE)
from unicorn import arm64_const as A

PAGE = 0x1000


def align_up(x, a=PAGE):
    return (x + a - 1) & ~(a - 1)


def align_down(x, a=PAGE):
    return x & ~(a - 1)


# ---- guest memory layout ---------------------------------------------------------------------
THUNK_BASE, THUNK_SIZE = 0x0F000000, 0x00010000      # 16384 thunks
DATA_BASE, DATA_SIZE = 0x0F100000, 0x00100000        # imported data objects, fake structs
TLS_BASE, TLS_SIZE = 0x0F200000, 0x00010000
LIB_BASE = 0x10000000                                # guest .so images
HEAP_BASE, HEAP_SIZE = 0x100000000, 0x80000000     # malloc arena (2 GiB, above 4 GiB)
MMAP_BASE, MMAP_SIZE = 0x180000000, 0x80000000     # mmap arena (2 GiB): mmap(), asset buffers, stacks
STACK_BASE, STACK_SIZE = 0xB0000000, 0x00800000     # main thread stack (8 MiB)

XREG = [getattr(A, f"UC_ARM64_REG_X{i}") for i in range(31)]
DREG = [getattr(A, f"UC_ARM64_REG_D{i}") for i in range(8)]
SREG = [getattr(A, f"UC_ARM64_REG_S{i}") for i in range(8)]
SP, PC, LR = A.UC_ARM64_REG_SP, A.UC_ARM64_REG_PC, A.UC_ARM64_REG_X30
MASK64 = (1 << 64) - 1

RET_INSN = struct.pack("<I", 0xD65F03C0)


class GuestHeap:
    """Guest malloc arena with host-side bookkeeping.
    * small blocks (<= 64 KiB): segregated size classes (4 classes per power of two), LIFO reuse
    * large blocks: page-granular, address-ordered first fit with coalescing of neighbours
    """
    SMALL_MAX = 1 << 16

    def __init__(self, base, size):
        self.base, self.end, self.top = base, base + size, base
        self.sizes = {}            # ptr -> usable size
        self.small_free = {}       # class size -> [ptr]
        self.large_free = []       # sorted [(start, size)]

    @staticmethod
    def size_class(n):
        n = max(n, 16)
        if n <= 128:
            return (n + 15) & ~15
        p = 1 << (n - 1).bit_length()       # next power of two
        step = p // 8                        # 4 classes between p/2 and p
        return (n + step - 1) // step * step

    def _bump(self, n, align):
        p = (self.top + align - 1) & ~(align - 1)
        if p + n > self.end:
            raise MemoryError("guest heap exhausted")
        self.top = p + n
        return p

    def malloc(self, n, align=16):
        if n <= self.SMALL_MAX and align <= 16:
            c = self.size_class(n)
            lst = self.small_free.get(c)
            p = lst.pop() if lst else self._bump(c, 16)
            self.sizes[p] = c
            return p
        size = align_up(max(n, 16), PAGE)
        align = max(align, PAGE)
        for i, (s, sz) in enumerate(self.large_free):
            a = (s + align - 1) & ~(align - 1)
            if a + size <= s + sz:
                del self.large_free[i]
                if a > s:
                    self._insert_free(s, a - s)
                if a + size < s + sz:
                    self._insert_free(a + size, s + sz - a - size)
                self.sizes[a] = -size          # negative marks a large block
                return a
        p = self._bump(size, align)
        self.sizes[p] = -size
        return p

    def _insert_free(self, s, sz):
        lf = self.large_free
        i = bisect.bisect(lf, (s, 0))
        if i > 0 and lf[i - 1][0] + lf[i - 1][1] == s:          # merge with previous
            s, sz = lf[i - 1][0], lf[i - 1][1] + sz
            del lf[i - 1]
            i -= 1
        if i < len(lf) and s + sz == lf[i][0]:                   # merge with next
            sz += lf[i][1]
            del lf[i]
        lf.insert(i, (s, sz))

    def free(self, p):
        n = self.sizes.pop(p, None)
        if n is None:
            return
        if n > 0:
            self.small_free.setdefault(n, []).append(p)
        else:
            self._insert_free(p, -n)

    def usable(self, p):
        return abs(self.sizes.get(p, 0))

    def in_use_bytes(self):
        return sum(abs(v) for v in self.sizes.values())


class Args:
    """AAPCS64 argument reader (named + variadic). Ints from X0-X7, floats from V0-V7, then stack."""

    def __init__(self, emu, ngrn=0, nsrn=0, stack=None):
        self.emu, self.ngrn, self.nsrn = emu, ngrn, nsrn
        self.stack = emu.reg(SP) if stack is None else stack

    def i(self):
        if self.ngrn < 8:
            v = self.emu.uc.reg_read(XREG[self.ngrn])
            self.ngrn += 1
            return v
        v = self.emu.r64(self.stack)
        self.stack += 8
        return v

    def d(self):
        if self.nsrn < 8:
            v = self.emu.uc.reg_read(DREG[self.nsrn])
            self.nsrn += 1
            return struct.unpack("<d", struct.pack("<Q", v & MASK64))[0]
        v = self.emu.r64(self.stack)
        self.stack += 8
        return struct.unpack("<d", struct.pack("<Q", v))[0]

    def f(self):
        if self.nsrn < 8:
            v = self.emu.uc.reg_read(SREG[self.nsrn])
            self.nsrn += 1
            return struct.unpack("<f", struct.pack("<I", v & 0xFFFFFFFF))[0]
        v = self.emu.r32(self.stack)
        self.stack += 8
        return struct.unpack("<f", struct.pack("<I", v))[0]


class VaList:
    """Reader over an AAPCS64 `va_list` struct {__stack, __gr_top, __vr_top, __gr_offs, __vr_offs}."""

    def __init__(self, emu, ptr):
        self.emu = emu
        self.stack = emu.r64(ptr)
        self.gr_top = emu.r64(ptr + 8)
        self.vr_top = emu.r64(ptr + 16)
        self.gr_offs = struct.unpack("<i", emu.mem(ptr + 24, 4))[0]
        self.vr_offs = struct.unpack("<i", emu.mem(ptr + 28, 4))[0]

    def i(self):
        if self.gr_offs < 0:
            v = self.emu.r64(self.gr_top + self.gr_offs)
            self.gr_offs += 8
            return v
        v = self.emu.r64(self.stack)
        self.stack += 8
        return v

    def d(self):
        if self.vr_offs < 0:
            v = self.emu.r64(self.vr_top + self.vr_offs)
            self.vr_offs += 16
        else:
            v = self.emu.r64(self.stack)
            self.stack += 8
        return struct.unpack("<d", struct.pack("<Q", v))[0]


class HLE:
    """Registry of host implementations: name -> (fn, signature, return kind)."""
    table = {}

    @classmethod
    def fn(cls, *names, sig="", ret="i"):
        def deco(f):
            for n in names:
                cls.table[n] = (f, sig, ret)
            return f
        return deco


class Emu:
    def __init__(self, log=sys.stdout, trace_imports=True):
        self.log = log
        self.trace_imports = trace_imports
        uc = self.uc = Uc(UC_ARCH_ARM64, UC_MODE_ARM)
        try:
            uc.ctl_set_cpu_model(A.UC_CPU_ARM64_MAX)
        except Exception:
            pass
        uc.mem_map(THUNK_BASE, THUNK_SIZE, UC_PROT_READ | UC_PROT_EXEC)
        uc.mem_write(THUNK_BASE, RET_INSN * (THUNK_SIZE // 4))
        uc.mem_map(DATA_BASE, DATA_SIZE, UC_PROT_ALL)
        uc.mem_map(TLS_BASE, TLS_SIZE, UC_PROT_ALL)
        uc.mem_map(HEAP_BASE, HEAP_SIZE, UC_PROT_ALL)
        uc.mem_map(MMAP_BASE, MMAP_SIZE, UC_PROT_ALL)
        uc.mem_map(STACK_BASE, STACK_SIZE, UC_PROT_ALL)
        uc.reg_write(SP, STACK_BASE + STACK_SIZE - 0x1000)
        uc.reg_write(A.UC_ARM64_REG_TPIDR_EL0, TLS_BASE + 0x100)
        try:
            uc.reg_write(A.UC_ARM64_REG_CPACR_EL1, 3 << 20)  # enable FP/SIMD
        except Exception:
            pass
        self.heap = GuestHeap(HEAP_BASE, HEAP_SIZE)
        self.mmap_heap = GuestHeap(MMAP_BASE, MMAP_SIZE)
        self.mmap_top = MMAP_BASE
        self.data_top = DATA_BASE
        self.thunks = []           # idx -> name
        self.thunk_idx = {}        # name -> idx
        self.unimpl_counts = {}
        self.call_counts = {}
        self.libs = []
        self._sym_addrs, self._sym_names = [], []
        self.magic_ret = self.thunk("__host_return__")
        self.state = {}            # per-subsystem HLE state
        self.nest = 0              # depth of host->guest calls made from inside HLE functions
        self.sched = None          # sched.Scheduler once threads are in use
        uc.hook_add(UC_HOOK_CODE, self._on_thunk, begin=THUNK_BASE, end=THUNK_BASE + THUNK_SIZE - 1)
        uc.hook_add(UC_HOOK_MEM_INVALID, self._on_bad_mem)

    # ---- memory helpers ----------------------------------------------------------------------
    def mem(self, addr, n):
        return bytes(self.uc.mem_read(addr, n))

    def w(self, addr, data):
        self.uc.mem_write(addr, bytes(data))

    def r64(self, a):
        return struct.unpack("<Q", self.mem(a, 8))[0]

    def r32(self, a):
        return struct.unpack("<I", self.mem(a, 4))[0]

    def w64(self, a, v):
        self.w(a, struct.pack("<Q", v & MASK64))

    def w32(self, a, v):
        self.w(a, struct.pack("<I", v & 0xFFFFFFFF))

    def cstr(self, a, limit=1 << 20, enc="utf-8"):
        if not a:
            return None
        out = bytearray()
        while len(out) < limit:
            chunk = self.mem(a + len(out), 256 - ((a + len(out)) & 0xFF))
            z = chunk.find(b"\0")
            if z >= 0:
                out += chunk[:z]
                break
            out += chunk
        return out.decode(enc, "replace") if enc else bytes(out)

    def alloc_data(self, n, align=16):
        p = (self.data_top + align - 1) & ~(align - 1)
        self.data_top = p + n
        assert self.data_top <= DATA_BASE + DATA_SIZE
        return p

    def mmap_alloc(self, n):
        """Page-granular allocation in the mmap arena (reuses freed ranges, coalescing)."""
        p = self.mmap_heap.malloc(align_up(max(n, 1)), PAGE)
        self.mmap_top = max(self.mmap_top, self.mmap_heap.top)
        return p

    def mmap_free(self, p):
        self.mmap_heap.free(p)

    def new_cstr(self, s):
        b = s.encode("utf-8") + b"\0" if isinstance(s, str) else bytes(s) + b"\0"
        p = self.heap.malloc(len(b))
        self.w(p, b)
        return p

    def reg(self, r):
        return self.uc.reg_read(r)

    # ---- thunks / symbols --------------------------------------------------------------------
    def thunk(self, name):
        if name in self.thunk_idx:
            return THUNK_BASE + 4 * self.thunk_idx[name]
        idx = len(self.thunks)
        assert idx < THUNK_SIZE // 4
        self.thunks.append(name)
        self.thunk_idx[name] = idx
        return THUNK_BASE + 4 * idx

    def add_symbols(self, lib):
        for addr, name in lib.func_symbols:
            i = bisect.bisect(self._sym_addrs, addr)
            self._sym_addrs.insert(i, addr)
            self._sym_names.insert(i, name)

    def sym(self, addr):
        if THUNK_BASE <= addr < THUNK_BASE + THUNK_SIZE:
            i = (addr - THUNK_BASE) // 4
            return f"<hle:{self.thunks[i] if i < len(self.thunks) else '?'}>"
        i = bisect.bisect(self._sym_addrs, addr) - 1
        lib = next((l for l in self.libs if l.base <= addr < l.base + l.size), None)
        if i < 0 or lib is None:
            return hex(addr)
        return f"{lib.name}!{self._sym_names[i]}+{addr - self._sym_addrs[i]:#x}"

    def lib_offset(self, addr):
        lib = next((l for l in self.libs if l.base <= addr < l.base + l.size), None)
        return f"{lib.name}+{addr - lib.base:#x}" if lib else hex(addr)

    # ---- hooks -------------------------------------------------------------------------------
    def _on_bad_mem(self, uc, access, addr, size, value, user):
        pc = uc.reg_read(PC)
        self.log.write(f"!! invalid memory access type={access} addr={addr:#x} size={size} "
                       f"pc={pc:#x} {self.sym(pc)} ({self.lib_offset(pc)}) lr={self.sym(uc.reg_read(LR))}\n")
        return False

    def _on_thunk(self, uc, addr, size, user):
        idx = (addr - THUNK_BASE) // 4
        name = self.thunks[idx]
        if name == "__host_return__":
            if self.nest == 0 and self.sched is not None:
                self.sched.stop_reason = "call_done"   # a host-queued call on a scheduled thread finished
            uc.emu_stop()
            return
        if name == "__thread_exit__":
            self.sched.cur.retval = uc.reg_read(XREG[0])
            self.sched.stop_reason = "exit"
            uc.emu_stop()
            return
        self.call_counts[name] = self.call_counts.get(name, 0) + 1
        ent = HLE.table.get(name)
        if ent is None:
            n = self.unimpl_counts[name] = self.unimpl_counts.get(name, 0) + 1
            if n <= 3:
                x = [uc.reg_read(XREG[i]) for i in range(4)]
                self.log.write(f"UNIMPL {name}({', '.join(hex(v) for v in x)}) from {self.sym(uc.reg_read(LR))}\n")
            uc.reg_write(XREG[0], 0)
            return
        fn, sig, ret = ent
        a = Args(self)
        args = []
        for ch in sig:
            if ch in "ip":
                args.append(a.i())
            elif ch == "f":
                args.append(a.f())
            elif ch == "d":
                args.append(a.d())
            elif ch == "v":
                args.append(a)  # variadic tail reader
        try:
            r = fn(self, *args)
        except Exception as e:
            self.log.write(f"!! HLE {name} raised {e!r} (lr={self.sym(uc.reg_read(LR))})\n")
            raise
        if self.trace_imports and name not in self.quiet:
            self.log.write(f"  {name}({', '.join(self._fmt(v) for v in args if not isinstance(v, Args))}) = "
                           f"{self._fmt(r)}   <- {self.sym(uc.reg_read(LR))}\n")
        if r is None or ret == "v":
            return
        if ret == "f":
            uc.reg_write(SREG[0], struct.unpack("<I", struct.pack("<f", r))[0])
        elif ret == "d":
            uc.reg_write(DREG[0], struct.unpack("<Q", struct.pack("<d", r))[0])
        else:
            uc.reg_write(XREG[0], int(r) & MASK64)

    quiet = set()

    @staticmethod
    def _fmt(v):
        if isinstance(v, int):
            return hex(v) if v > 9 else str(v)
        if isinstance(v, float):
            return f"{v:g}"
        return repr(v)

    # ---- calling guest code ------------------------------------------------------------------
    def call(self, addr, *args, fargs=(), sp=None, max_insns=0):
        """Run guest function `addr` to completion and return X0. Re-entrant (nested emu_start)."""
        uc = self.uc
        ctx = uc.context_save()
        self.nest += 1
        try:
            for i, v in enumerate(args):
                uc.reg_write(XREG[i], v & MASK64)
            for i, v in enumerate(fargs):
                uc.reg_write(DREG[i], struct.unpack("<Q", struct.pack("<d", v))[0])
            cur_sp = uc.reg_read(SP) if sp is None else sp
            uc.reg_write(SP, (cur_sp - 0x200) & ~0xF)
            uc.reg_write(LR, self.magic_ret)
            # NB: never pass magic_ret as `until`: Unicorn bakes the exit address into cached translation
            # blocks, which would later make the thunk a silent stop point. The thunk hook stops us instead.
            uc.emu_start(addr, MASK64, count=max_insns)
            r = uc.reg_read(XREG[0])
        finally:
            self.nest -= 1
            uc.context_restore(ctx)
        return r
