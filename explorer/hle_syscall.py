"""Raw Linux/arm64 system calls (`svc #0`, number in x8). The protection code in libmobageemoji.so
bypasses libc and calls the kernel directly, mostly to read /proc. Files go through the same
read-only overlay VFS as libc; a few /proc files are synthesized to describe a clean process."""
import os
import struct

from unicorn import UC_HOOK_INTR
from emu import XREG, MASK64
from hle_libc import _fds, _vfs, s32, s64

ENOENT, EBADF, EPERM, ENOSYS, EACCES = 2, 9, 1, 38, 13
AT_FDCWD = -100
PKG = "com.dena.a12021245"


class MemFile:
    """In-memory read-only file used for synthesized /proc entries."""

    def __init__(self, data, name):
        self.data, self.pos, self.name = data, 0, name

    def read(self, n=-1):
        d = self.data[self.pos:] if n < 0 else self.data[self.pos:self.pos + n]
        self.pos += len(d)
        return d

    def seek(self, off, whence=0):
        self.pos = off if whence == 0 else (self.pos + off if whence == 1 else len(self.data) + off)
        return self.pos

    def tell(self):
        return self.pos

    def close(self):
        pass


def proc_file(emu, path):
    p = path.replace("/proc/self/", "/proc/PID/").replace(f"/proc/{10123}/", "/proc/PID/")
    if p == "/proc/PID/maps":
        lines = []
        for lib in emu.libs:
            lines.append(f"{lib.base:012x}-{lib.base + lib.size:012x} r-xp 00000000 fd:00 1234 "
                         f"/data/app/{PKG}/lib/arm64/{lib.name}")
        lines.append("7ff0000000-7ff0021000 rw-p 00000000 00:00 0 [stack]")
        return ("\n".join(lines) + "\n").encode()
    if p == "/proc/PID/status":
        return (f"Name:\t{PKG[:15]}\nState:\tS (sleeping)\nTgid:\t10123\nPid:\t10123\nPPid:\t1\n"
                "TracerPid:\t0\nUid:\t10123\t10123\t10123\t10123\nGid:\t10123\t10123\t10123\t10123\n").encode()
    if p == "/proc/PID/cmdline":
        return PKG.encode() + b"\0"
    if p.startswith("/proc/PID/task/") and p.endswith("/status"):
        return b"Name:\tm72port\nState:\tS (sleeping)\nTracerPid:\t0\n"
    if p == "/proc/PID/mounts" or p == "/proc/mounts":
        return b"/dev/root / ext4 ro,seclabel,relatime 0 0\n"
    return None


def sys_openat(emu, dirfd, path_p, flags, mode, *a):
    path = emu.cstr(path_p)
    data = proc_file(emu, path) if path.startswith("/proc/") else None
    fds = _fds(emu)
    if data is not None:
        fd = max([2] + list(fds)) + 1
        fds[fd] = MemFile(data, path)
        emu.log.write(f"  [syscall] openat({path!r}) -> synthesized fd {fd}\n")
        return fd
    if path.startswith(("/proc/", "/sys/", "/system/", "/sbin/", "/su", "/data/local", "/dev/")):
        emu.log.write(f"  [syscall] openat({path!r}) -> ENOENT\n")
        return -ENOENT
    hp = _vfs(emu).resolve(path)
    if os.path.isdir(hp):
        fd = max([2] + list(fds)) + 1
        fds[fd] = MemFile(b"", hp)
        return fd
    try:
        f = open(hp, "rb")
    except OSError:
        emu.log.write(f"  [syscall] openat({path!r}) -> ENOENT\n")
        return -ENOENT
    fd = max([2] + list(fds)) + 1
    fds[fd] = f
    emu.log.write(f"  [syscall] openat({path!r}) -> fd {fd}\n")
    return fd


def sys_read(emu, fd, buf, n, *a):
    f = _fds(emu).get(s32(fd))
    if not f:
        return -EBADF
    d = f.read(n)
    emu.w(buf, d)
    return len(d)


def sys_close(emu, fd, *a):
    f = _fds(emu).pop(s32(fd), None)
    if f:
        f.close()
    return 0


def sys_lseek(emu, fd, off, whence, *a):
    f = _fds(emu).get(s32(fd))
    return f.seek(s64(off), whence) if f else -EBADF


def sys_readlinkat(emu, dirfd, path_p, buf, n, *a):
    path = emu.cstr(path_p)
    if path.startswith("/proc/self/fd/"):
        f = _fds(emu).get(int(path.rsplit("/", 1)[1]) if path.rsplit("/", 1)[1].isdigit() else -1)
        target = getattr(f, "name", "/dev/null")
    elif path == "/proc/self/exe":
        target = "/system/bin/app_process64"
    else:
        return -ENOENT
    b = str(target).encode()[:n]
    emu.w(buf, b)
    return len(b)


def sys_faccessat(emu, dirfd, path_p, mode, *a):
    path = emu.cstr(path_p)
    if path.startswith(("/system/", "/sbin/", "/su", "/data/local", "/proc/")):
        emu.log.write(f"  [syscall] faccessat({path!r}) -> ENOENT\n")
        return -ENOENT
    return 0 if os.path.exists(_vfs(emu).resolve(path)) else -ENOENT


def sys_getdents64(emu, fd, buf, n, *a):
    return 0   # empty directory listing (e.g. /proc/self/task, /proc/self/fd)


SYSCALLS = {
    56: sys_openat, 63: sys_read, 57: sys_close, 62: sys_lseek, 78: sys_readlinkat, 48: sys_faccessat,
    61: sys_getdents64,
    172: lambda emu, *a: 10123,                     # getpid
    173: lambda emu, *a: 1,                         # getppid
    178: lambda emu, *a: emu.sched.cur.tid if emu.sched and emu.sched.cur else 10123,  # gettid
    174: lambda emu, *a: 10123, 175: lambda emu, *a: 10123, 176: lambda emu, *a: 10123, 177: lambda emu, *a: 10123,
    117: lambda emu, *a: -EPERM,                    # ptrace: refuse like a non-debuggable process would
    129: lambda emu, *a: 0, 131: lambda emu, *a: 0,  # kill/tgkill (no-op)
    167: lambda emu, *a: 0,                         # prctl
    113: lambda emu, clk, ts, *a: (emu.w(ts, struct.pack("<qq", *divmod(__import__("time").time_ns(), 10**9))), 0)[1],
}


def install(emu):
    def on_intr(uc, intno, user):
        pc = uc.reg_read(__import__("unicorn").arm64_const.UC_ARM64_REG_PC)
        if intno != 2:
            emu.log.write(f"!! CPU exception intno={intno} at {emu.sym(pc)}\n")
            uc.emu_stop()
            return
        nr = uc.reg_read(XREG[8])
        args = [uc.reg_read(XREG[i]) for i in range(6)]
        fn = SYSCALLS.get(nr)
        if fn is None:
            emu.log.write(f"!! unimplemented syscall {nr} args={[hex(a) for a in args[:4]]} at {emu.sym(pc)}\n")
            r = -ENOSYS
        else:
            r = fn(emu, *args)
        uc.reg_write(XREG[0], r & MASK64)

    emu.uc.hook_add(UC_HOOK_INTR, on_intr)
