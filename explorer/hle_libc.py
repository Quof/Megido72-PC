"""HLE implementations of bionic libc / libm / libdl / pthread for the boot explorer."""
import math
import os
import shutil
import struct
import time

from emu import HLE, VaList, MASK64, XREG, TLS_BASE

fn = HLE.fn
ENOENT, EBADF, EINVAL, EAGAIN, EEXIST, ENOSYS, ETIMEDOUT = 2, 9, 22, 11, 17, 38, 110


def s64(v):
    v &= MASK64
    return v - (1 << 64) if v >> 63 else v


def s32(v):
    v &= 0xFFFFFFFF
    return v - (1 << 32) if v >> 31 else v


# ============================================================================ errno / misc
ERRNO_ADDR = TLS_BASE + 0x800


def set_errno(emu, e):
    emu.w32(ERRNO_ADDR, e)


@fn("__errno", ret="i")
def _errno(emu):
    return ERRNO_ADDR


@fn("__stack_chk_fail", ret="v")
def _scf(emu):
    raise RuntimeError("__stack_chk_fail (stack smashing detected)")


@fn("abort", ret="v")
def _abort(emu):
    raise RuntimeError("guest called abort()")


@fn("exit", "_exit", sig="i", ret="v")
def _exit(emu, code):
    raise SystemExit(f"guest exit({s32(code)})")


@fn("__cxa_atexit", sig="ppp")
def _cxa_atexit(emu, f, arg, dso):
    emu.state.setdefault("atexit", []).append((f, arg))
    return 0


@fn("__cxa_finalize", sig="p", ret="v")
def _cxa_finalize(emu, dso):
    return None


@fn("getauxval", sig="i")
def _getauxval(emu, t):
    return {6: 4096}.get(t, 0)  # AT_PAGESZ; AT_HWCAP(16)/AT_HWCAP2(26) = 0 -> generic code paths


@fn("sysconf", sig="i")
def _sysconf(emu, n):
    return {0x28: 4096, 0x27: 4096, 0x60: 4, 0x61: 4, 0x6: 100, 0x8: 1024}.get(n, 0)


@fn("getenv", sig="p")
def _getenv(emu, name):
    n = emu.cstr(name)
    env = emu.state.setdefault("env", {})
    v = env.get(n)
    if v is None:
        return 0
    if isinstance(v, str):
        v = env[n] = emu.new_cstr(v)
    return v


@fn("putenv", sig="p")
def _putenv(emu, s):
    k, _, v = emu.cstr(s).partition("=")
    emu.state.setdefault("env", {})[k] = v
    return 0


@fn("getpid", "getuid", "geteuid", "getegid", ret="i")
def _getpid(emu):
    return 10123


@fn("prctl", "mlock", "madvise", "umask", "flock", "fsync", "setvbuf", sig="iiiii")
def _zero5(emu, *a):
    return 0


@fn("__android_log_print", sig="iiiv")
def _alog(emu, prio, tag, fmt, va):
    msg = format_printf(emu, emu.cstr(fmt), va)
    emu.log.write(f"[logcat {prio} {emu.cstr(tag)}] {msg.rstrip()}\n")
    return 1


@fn("__android_log_vprint", sig="iiip")
def _alogv(emu, prio, tag, fmt, va):
    msg = format_printf(emu, emu.cstr(fmt), VaList(emu, va))
    emu.log.write(f"[logcat {prio} {emu.cstr(tag)}] {msg.rstrip()}\n")
    return 1


@fn("__android_log_write", sig="iii")
def _alogw(emu, prio, tag, text):
    emu.log.write(f"[logcat {prio} {emu.cstr(tag)}] {emu.cstr(text).rstrip()}\n")
    return 1


# ============================================================================ memory
@fn("malloc", sig="i")
def _malloc(emu, n):
    return emu.heap.malloc(n)


@fn("calloc", sig="ii")
def _calloc(emu, n, sz):
    tot = n * sz
    p = emu.heap.malloc(tot)
    emu.w(p, b"\0" * emu.heap.usable(p))
    return p


@fn("realloc", sig="pi")
def _realloc(emu, p, n):
    if not p:
        return emu.heap.malloc(n)
    old = emu.heap.usable(p)
    if n <= old:
        return p
    q = emu.heap.malloc(n)
    emu.w(q, emu.mem(p, old))
    emu.heap.free(p)
    return q


@fn("free", sig="p", ret="v")
def _free(emu, p):
    if p:
        emu.heap.free(p)


@fn("memalign", sig="ii")
def _memalign(emu, al, n):
    return emu.heap.malloc(n, max(al, 16))


@fn("posix_memalign", sig="pii")
def _pmemalign(emu, out, al, n):
    emu.w64(out, emu.heap.malloc(n, max(al, 16)))
    return 0


@fn("mmap", sig="iiiiii")
def _mmap(emu, addr, length, prot, flags, fd, off):
    try:
        p = emu.mmap_alloc(length)
    except MemoryError:
        set_errno(emu, 12)
        return MASK64  # MAP_FAILED
    emu.w(p, b"\0" * min(length, 1 << 26)) if s32(fd) < 0 else None
    if s32(fd) >= 0:
        f = emu.state.get("fds", {}).get(s32(fd))
        if f:
            f.seek(off)
            emu.w(p, f.read(length))
    return p


@fn("munmap", sig="ii")
def _munmap(emu, addr, length):
    emu.mmap_free(addr)
    return 0


@fn("mprotect", sig="iii")
def _mprotect(emu, *a):
    return 0


@fn("memcpy", "memmove", sig="ppi")
def _memcpy(emu, d, s, n):
    if n:
        emu.w(d, emu.mem(s, n))
    return d


@fn("memset", sig="pii")
def _memset(emu, d, c, n):
    if n:
        emu.w(d, bytes([c & 0xFF]) * n)
    return d


@fn("memcmp", sig="ppi")
def _memcmp(emu, a, b, n):
    x, y = emu.mem(a, n), emu.mem(b, n)
    for i in range(n):
        if x[i] != y[i]:
            return (x[i] - y[i]) & MASK64
    return 0


@fn("memchr", sig="pii")
def _memchr(emu, p, c, n):
    i = emu.mem(p, n).find(bytes([c & 0xFF]))
    return p + i if i >= 0 else 0


# ============================================================================ strings
@fn("strlen", sig="p")
def _strlen(emu, p):
    return len(emu.cstr(p, enc=None))


def _cmp(a, b):
    return 0 if a == b else (-1 & MASK64 if a < b else 1)


@fn("strcmp", sig="pp")
def _strcmp(emu, a, b):
    return _cmp(emu.cstr(a, enc=None), emu.cstr(b, enc=None))


@fn("strncmp", sig="ppi")
def _strncmp(emu, a, b, n):
    return _cmp(emu.cstr(a, enc=None)[:n], emu.cstr(b, enc=None)[:n])


@fn("strcpy", sig="pp")
def _strcpy(emu, d, s):
    emu.w(d, emu.cstr(s, enc=None) + b"\0")
    return d


@fn("strncpy", sig="ppi")
def _strncpy(emu, d, s, n):
    b = emu.cstr(s, enc=None)[:n]
    emu.w(d, b + b"\0" * (n - len(b)))
    return d


@fn("strcat", sig="pp")
def _strcat(emu, d, s):
    emu.w(d + len(emu.cstr(d, enc=None)), emu.cstr(s, enc=None) + b"\0")
    return d


@fn("strncat", sig="ppi")
def _strncat(emu, d, s, n):
    emu.w(d + len(emu.cstr(d, enc=None)), emu.cstr(s, enc=None)[:n] + b"\0")
    return d


@fn("strchr", sig="pi")
def _strchr(emu, p, c):
    b = emu.cstr(p, enc=None) + b"\0"
    i = b.find(bytes([c & 0xFF]))
    return p + i if i >= 0 else 0


@fn("strrchr", sig="pi")
def _strrchr(emu, p, c):
    b = emu.cstr(p, enc=None) + b"\0"
    i = b.rfind(bytes([c & 0xFF]))
    return p + i if i >= 0 else 0


@fn("strstr", sig="pp")
def _strstr(emu, h, n):
    i = emu.cstr(h, enc=None).find(emu.cstr(n, enc=None))
    return h + i if i >= 0 else 0


@fn("strspn", sig="pp")
def _strspn(emu, s, acc):
    b, a = emu.cstr(s, enc=None), set(emu.cstr(acc, enc=None))
    i = 0
    while i < len(b) and b[i] in a:
        i += 1
    return i


@fn("strcspn", sig="pp")
def _strcspn(emu, s, rej):
    b, r = emu.cstr(s, enc=None), set(emu.cstr(rej, enc=None))
    i = 0
    while i < len(b) and b[i] not in r:
        i += 1
    return i


@fn("strpbrk", sig="pp")
def _strpbrk(emu, s, acc):
    b, a = emu.cstr(s, enc=None), set(emu.cstr(acc, enc=None))
    for i, ch in enumerate(b):
        if ch in a:
            return s + i
    return 0


@fn("strtok_r", sig="ppp")
def _strtok_r(emu, s, delim, save):
    if not s:
        s = emu.r64(save)
        if not s:
            return 0
    d = set(emu.cstr(delim, enc=None))
    b = emu.cstr(s, enc=None)
    i = 0
    while i < len(b) and b[i] in d:
        i += 1
    if i == len(b):
        emu.w64(save, 0)
        return 0
    j = i
    while j < len(b) and b[j] not in d:
        j += 1
    if j < len(b):
        emu.w(s + j, b"\0")
        emu.w64(save, s + j + 1)
    else:
        emu.w64(save, 0)
    return s + i


def _strtol_impl(emu, p, endp, base, signed):
    b = emu.cstr(p, enc=None)
    i = 0
    while i < len(b) and b[i:i + 1].isspace():
        i += 1
    neg = False
    if i < len(b) and b[i:i + 1] in (b"+", b"-"):
        neg = b[i:i + 1] == b"-"
        i += 1
    if base in (0, 16) and b[i:i + 2].lower() == b"0x":
        i += 2
        base = 16
    elif base == 0:
        base = 8 if b[i:i + 1] == b"0" else 10
    start, val = i, 0
    digits = "0123456789abcdefghijklmnopqrstuvwxyz"[:base]
    while i < len(b) and chr(b[i]).lower() in digits:
        val = val * base + digits.index(chr(b[i]).lower())
        i += 1
    if endp:
        emu.w64(endp, p + (i if i > start else 0))
    val = -val if neg else val
    if signed:
        val = max(min(val, (1 << 63) - 1), -(1 << 63))
    return val & MASK64


@fn("strtol", "strtoll", sig="ppi")
def _strtol(emu, p, endp, base):
    return _strtol_impl(emu, p, endp, s32(base), True)


@fn("strtoul", "strtoull", sig="ppi")
def _strtoul(emu, p, endp, base):
    return _strtol_impl(emu, p, endp, s32(base), False)


@fn("atoi", sig="p")
def _atoi(emu, p):
    return _strtol_impl(emu, p, 0, 10, True) & 0xFFFFFFFF


@fn("strtod", sig="pp", ret="d")
def _strtod(emu, p, endp):
    import re
    b = emu.cstr(p)
    m = re.match(r"\s*[+-]?(\d+\.?\d*([eE][+-]?\d+)?|\.\d+([eE][+-]?\d+)?|inf|nan)", b, re.I)
    if endp:
        emu.w64(endp, p + (m.end() if m else 0))
    return float(m.group(0)) if m else 0.0


@fn("strerror", sig="i")
def _strerror(emu, e):
    return emu.new_cstr(f"errno {s32(e)}")


for _n, _f in [("isalnum", bytes.isalnum), ("isalpha", bytes.isalpha), ("islower", bytes.islower),
               ("isupper", bytes.isupper), ("isspace", bytes.isspace), ("isxdigit", None),
               ("isprint", None), ("ispunct", None)]:
    def _mk(f, n):
        def impl(emu, c):
            c &= 0xFFFFFFFF
            if c > 255:
                return 0
            ch = bytes([c])
            if n == "isxdigit":
                return int(ch in b"0123456789abcdefABCDEF")
            if n == "isprint":
                return int(32 <= c < 127)
            if n == "ispunct":
                return int(33 <= c < 127 and not ch.isalnum())
            return int(f(ch))
        return impl
    HLE.table[_n] = (_mk(_f, _n), "i", "i")


@fn("tolower", sig="i")
def _tolower(emu, c):
    return c + 32 if 65 <= c <= 90 else c


@fn("toupper", sig="i")
def _toupper(emu, c):
    return c - 32 if 97 <= c <= 122 else c


@fn("wcslen", sig="p")
def _wcslen(emu, p):
    n = 0
    while emu.r32(p + 4 * n):
        n += 1
    return n


@fn("wmemcpy", "wmemmove", sig="ppi")
def _wmemcpy(emu, d, s, n):
    if n:
        emu.w(d, emu.mem(s, 4 * n))
    return d


@fn("wmemset", sig="pii")
def _wmemset(emu, d, c, n):
    if n:
        emu.w(d, struct.pack("<I", c & 0xFFFFFFFF) * n)
    return d


@fn("wmemcmp", sig="ppi")
def _wmemcmp(emu, a, b, n):
    for i in range(n):
        x, y = emu.r32(a + 4 * i), emu.r32(b + 4 * i)
        if x != y:
            return (-1 & MASK64) if x < y else 1
    return 0


@fn("wmemchr", sig="pii")
def _wmemchr(emu, p, c, n):
    for i in range(n):
        if emu.r32(p + 4 * i) == c & 0xFFFFFFFF:
            return p + 4 * i
    return 0


# ============================================================================ printf engine
def format_printf(emu, fmt, args):
    """fmt: str. args: object with .i() and .d() (Args or VaList)."""
    out, i, n = [], 0, len(fmt)
    while i < n:
        c = fmt[i]
        if c != "%":
            out.append(c)
            i += 1
            continue
        i += 1
        if i < n and fmt[i] == "%":
            out.append("%")
            i += 1
            continue
        flags = ""
        while i < n and fmt[i] in "-+ #0'":
            flags += fmt[i] if fmt[i] != "'" else ""
            i += 1
        width = ""
        if i < n and fmt[i] == "*":
            width = str(s32(args.i()))
            i += 1
        while i < n and fmt[i].isdigit():
            width += fmt[i]
            i += 1
        prec = None
        if i < n and fmt[i] == ".":
            i += 1
            prec = ""
            if i < n and fmt[i] == "*":
                prec = str(s32(args.i()))
                i += 1
            while i < n and fmt[i].isdigit():
                prec += fmt[i]
                i += 1
            prec = prec or "0"
        length = ""
        while i < n and fmt[i] in "hlLqjzt":
            length += fmt[i]
            i += 1
        if i >= n:
            break
        conv = fmt[i]
        i += 1
        spec = "%" + flags + width + ("." + prec if prec is not None else "")
        if conv in "di":
            v = args.i()
            v = s64(v) if length in ("l", "ll", "q", "j", "z", "t") else s32(v)
            if length == "hh":
                v = struct.unpack("<b", struct.pack("<B", v & 0xFF))[0]
            elif length == "h":
                v = struct.unpack("<h", struct.pack("<H", v & 0xFFFF))[0]
            out.append((spec + "d") % v)
        elif conv in "uxXo":
            v = args.i()
            if length not in ("l", "ll", "q", "j", "z", "t"):
                v &= 0xFFFFFFFF
            if length == "hh":
                v &= 0xFF
            elif length == "h":
                v &= 0xFFFF
            out.append((spec + ("d" if conv == "u" else conv)) % v)
        elif conv == "c":
            out.append((spec + "s") % chr(args.i() & 0xFF))
        elif conv == "s":
            p = args.i()
            if length == "l":
                s = ""
                k = 0
                while p:
                    ch = emu.r32(p + 4 * k)
                    if not ch:
                        break
                    s += chr(ch)
                    k += 1
            else:
                s = emu.cstr(p) if p else "(null)"
            out.append((spec + "s") % s)
        elif conv == "p":
            out.append("0x%x" % args.i())
        elif conv in "fFeEgGaA":
            v = args.d()
            if conv in "aA":
                out.append(float.hex(v))
            else:
                out.append((spec + conv) % v)
        elif conv == "n":
            args.i()
        else:
            out.append("%" + conv)
    return "".join(out)


class _BufArgs:
    pass


def _write_str(emu, buf, size, s):
    b = s.encode("utf-8", "replace")
    if size:
        w = b[: size - 1]
        emu.w(buf, w + b"\0")
    return len(b)


@fn("snprintf", sig="pipv")
def _snprintf(emu, buf, size, fmt, va):
    return _write_str(emu, buf, size, format_printf(emu, emu.cstr(fmt), va))


@fn("sprintf", sig="ppv")
def _sprintf(emu, buf, fmt, va):
    return _write_str(emu, buf, 1 << 30, format_printf(emu, emu.cstr(fmt), va))


@fn("vsnprintf", sig="pipp")
def _vsnprintf(emu, buf, size, fmt, va):
    return _write_str(emu, buf, size, format_printf(emu, emu.cstr(fmt), VaList(emu, va)))


@fn("vsprintf", sig="ppp")
def _vsprintf(emu, buf, fmt, va):
    return _write_str(emu, buf, 1 << 30, format_printf(emu, emu.cstr(fmt), VaList(emu, va)))


@fn("printf", sig="pv")
def _printf(emu, fmt, va):
    s = format_printf(emu, emu.cstr(fmt), va)
    emu.log.write("[stdout] " + s)
    return len(s)


@fn("puts", sig="p")
def _puts(emu, s):
    emu.log.write("[stdout] " + emu.cstr(s) + "\n")
    return 1


def scan_format(emu, data, fmt, args):
    """C scanf over bytes `data`. Returns (assigned_count_or_-1, bytes_consumed)."""
    i, k, n, count = 0, 0, len(data), 0
    ws = b" \t\n\r\v\f"

    def skip_ws():
        nonlocal i
        while i < n and data[i] in ws:
            i += 1

    while k < len(fmt):
        c = fmt[k]
        if c in " \t\n\r":
            skip_ws()
            k += 1
            continue
        if c != "%":
            if i >= n:
                return (count if count else -1), i
            if data[i] != ord(c):
                return count, i
            i += 1
            k += 1
            continue
        k += 1
        if fmt[k] == "%":
            skip_ws()
            if i < n and data[i] == 0x25:
                i += 1
                k += 1
                continue
            return count, i
        suppress = fmt[k] == "*"
        if suppress:
            k += 1
        width = ""
        while fmt[k].isdigit():
            width += fmt[k]
            k += 1
        width = int(width) if width else None
        length = ""
        while fmt[k] in "hlLqjzt":
            length += fmt[k]
            k += 1
        conv = fmt[k]
        k += 1
        if conv == "n":
            if not suppress:
                emu.w32(args.i(), i)
            continue
        if conv not in "c[":
            skip_ws()
        if i >= n:
            return (count if count else -1), i
        lim = n if width is None else min(n, i + width)
        start = i
        if conv in "diuxXop":
            base = {"d": 10, "u": 10, "i": 0, "x": 16, "X": 16, "p": 16, "o": 8}[conv]
            j = i
            if j < lim and data[j] in b"+-":
                j += 1
            if base in (0, 16) and data[j:j + 2].lower() == b"0x" and j + 2 <= lim:
                j += 2
                base = 16
            elif base == 0:
                base = 8 if data[j:j + 1] == b"0" else 10
            digits = b"0123456789abcdefABCDEF"[: base if base <= 10 else 10 + 2 * (base - 10)]
            d0 = j
            while j < lim and data[j] in digits:
                j += 1
            if j == d0:
                return count, i
            txt = data[start:j].decode()
            val = int(txt.replace("0x", "").replace("0X", ""), base) if base == 16 else int(txt, base)
            i = j
            if not suppress:
                size = {"hh": 1, "h": 2}.get(length, 8 if length in ("l", "ll", "q", "j", "z", "t") or conv == "p" else 4)
                emu.w(args.i(), (val & ((1 << (8 * size)) - 1)).to_bytes(size, "little"))
                count += 1
        elif conv in "feEgGaA":
            import re
            m = re.match(rb"[+-]?(\d+\.?\d*([eE][+-]?\d+)?|\.\d+([eE][+-]?\d+)?|inf|nan)", data[i:lim], re.I)
            if not m:
                return count, i
            val = float(m.group(0))
            i += m.end()
            if not suppress:
                emu.w(args.i(), struct.pack("<d" if length in ("l", "L") else "<f", val))
                count += 1
        elif conv == "s":
            j = i
            while j < lim and data[j] not in ws:
                j += 1
            if not suppress:
                emu.w(args.i(), data[i:j] + b"\0")
                count += 1
            i = j
        elif conv == "c":
            w = width or 1
            if i + w > n:
                return (count if count else -1), i
            if not suppress:
                emu.w(args.i(), data[i:i + w])
                count += 1
            i += w
        elif conv == "[":
            neg = fmt[k] == "^"
            if neg:
                k += 1
            end = fmt.index("]", k + 1)
            charset = fmt[k:end]
            k = end + 1
            allowed = set()
            m2 = 0
            while m2 < len(charset):
                if m2 + 2 < len(charset) and charset[m2 + 1] == "-":
                    allowed.update(range(ord(charset[m2]), ord(charset[m2 + 2]) + 1))
                    m2 += 3
                else:
                    allowed.add(ord(charset[m2]))
                    m2 += 1
            j = i
            while j < lim and ((data[j] in allowed) != neg):
                j += 1
            if j == i:
                return count, i
            if not suppress:
                emu.w(args.i(), data[i:j] + b"\0")
                count += 1
            i = j
        else:
            return count, i
    return count, i


@fn("sscanf", sig="ppv")
def _sscanf(emu, s, fmt, va):
    return scan_format(emu, emu.cstr(s, enc=None), emu.cstr(fmt, enc="latin-1"), va)[0] & MASK64


@fn("vsscanf", sig="ppp")
def _vsscanf(emu, s, fmt, va):
    return scan_format(emu, emu.cstr(s, enc=None), emu.cstr(fmt, enc="latin-1"), VaList(emu, va))[0] & MASK64


@fn("fscanf", sig="ppv")
def _fscanf(emu, fp, fmt, va):
    f = _files(emu).get(fp)
    if not f:
        return MASK64
    pos = f.tell()
    data = f.read(1 << 16)
    r, used = scan_format(emu, data, emu.cstr(fmt, enc="latin-1"), va)
    f.seek(pos + used)
    return r & MASK64


# ============================================================================ time
@fn("time", sig="p")
def _time(emu, p):
    t = int(time.time())
    if p:
        emu.w64(p, t)
    return t


@fn("gettimeofday", sig="pp")
def _gettimeofday(emu, tv, tz):
    t = time.time()
    if tv:
        emu.w64(tv, int(t))
        emu.w64(tv + 8, int((t % 1) * 1e6))
    return 0


@fn("clock_gettime", sig="ip")
def _clock_gettime(emu, clk, ts):
    t = time.time() if clk == 0 else time.perf_counter()
    emu.w64(ts, int(t))
    emu.w64(ts + 8, int((t % 1) * 1e9))
    return 0


@fn("clock", ret="i")
def _clock(emu):
    return int(time.process_time() * 1e6)


def _write_tm(emu, p, st):
    vals = [st.tm_sec, st.tm_min, st.tm_hour, st.tm_mday, st.tm_mon - 1, st.tm_year - 1900,
            (st.tm_wday + 1) % 7, st.tm_yday - 1, st.tm_isdst]
    emu.w(p, struct.pack("<9i", *vals) + struct.pack("<q", 9 * 3600) + struct.pack("<Q", 0))
    return p


@fn("localtime_r", sig="pp")
def _localtime_r(emu, tp, out):
    return _write_tm(emu, out, time.gmtime(s64(emu.r64(tp)) + 9 * 3600))  # game expects JST


@fn("gmtime_r", sig="pp")
def _gmtime_r(emu, tp, out):
    return _write_tm(emu, out, time.gmtime(s64(emu.r64(tp))))


@fn("localtime", sig="p")
def _localtime(emu, tp):
    buf = emu.state.setdefault("tmbuf", emu.alloc_data(64))
    return _localtime_r(emu, tp, buf)


@fn("gmtime", sig="p")
def _gmtime(emu, tp):
    buf = emu.state.setdefault("tmbuf2", emu.alloc_data(64))
    return _gmtime_r(emu, tp, buf)


@fn("mktime", sig="p")
def _mktime(emu, p):
    sec, mn, hr, mday, mon, year = struct.unpack("<6i", emu.mem(p, 24))
    import calendar
    return (calendar.timegm((year + 1900, mon + 1, mday, hr, mn, sec)) - 9 * 3600) & MASK64


@fn("tzset", ret="v")
def _tzset(emu):
    return None


@fn("nanosleep", "usleep", "sleep", sig="ii")
def _sleep(emu, *a):
    return 0


@fn("sched_yield", ret="i")
def _sched_yield(emu):
    return 0


# ============================================================================ math
def _m1(name, f, kind):
    HLE.table[name] = ((lambda emu, x, f=f: f(x)), kind, kind)


for _n in ["acos", "asin", "atan", "cos", "sin", "tan", "cosh", "sinh", "tanh", "exp", "log", "log10",
           "sqrt", "acosh", "asinh", "atanh", "expm1", "log1p"]:
    _f = getattr(math, _n)

    def _safe(x, f=_f):
        try:
            return f(x)
        except (ValueError, OverflowError):
            return float("nan")
    _m1(_n, _safe, "d")
    if _n in ("acos", "asin", "cos", "sin", "tan", "sqrt", "log"):
        _m1(_n + "f", _safe, "f")
HLE.table["atan2"] = ((lambda emu, y, x: math.atan2(y, x)), "dd", "d")
HLE.table["atan2f"] = ((lambda emu, y, x: math.atan2(y, x)), "ff", "f")
HLE.table["pow"] = ((lambda emu, x, y: math.pow(x, y) if not (x < 0 and y % 1) else float("nan")), "dd", "d")
HLE.table["powf"] = HLE.table["pow"][0], "ff", "f"
HLE.table["fmod"] = ((lambda emu, x, y: math.fmod(x, y) if y else float("nan")), "dd", "d")
HLE.table["fmodf"] = HLE.table["fmod"][0], "ff", "f"
HLE.table["hypot"] = ((lambda emu, x, y: math.hypot(x, y)), "dd", "d")
HLE.table["ldexp"] = ((lambda emu, x, e: math.ldexp(x, s32(e))), "di", "d")
HLE.table["logf"] = ((lambda emu, x: math.log(x) if x > 0 else float("-inf")), "f", "f")
HLE.table["isnan"] = ((lambda emu, x: int(math.isnan(x))), "d", "i")
HLE.table["isinf"] = ((lambda emu, x: int(math.isinf(x))), "d", "i")


@fn("frexp", sig="dp", ret="d")
def _frexp(emu, x, ep):
    m, e = math.frexp(x)
    emu.w32(ep, e)
    return m


@fn("modf", sig="dp", ret="d")
def _modf(emu, x, ip):
    f, i = math.modf(x)
    emu.w(ip, struct.pack("<d", i))
    return f


@fn("rand", ret="i")
def _rand(emu):
    st = emu.state
    st["rand"] = (st.get("rand", 1) * 1103515245 + 12345) & 0x7FFFFFFF
    return st["rand"]


@fn("srand", sig="i", ret="v")
def _srand(emu, s):
    emu.state["rand"] = s & 0xFFFFFFFF


@fn("qsort", sig="piip", ret="v")
def _qsort(emu, base, n, size, cmp):
    """Stable merge sort calling the guest comparator (nested host->guest calls)."""
    import functools
    if n < 2 or not size:
        return None
    items = [emu.mem(base + i * size, size) for i in range(n)]
    a, b = emu.heap.malloc(size), emu.heap.malloc(size)

    def compare(x, y):
        emu.w(a, x)
        emu.w(b, y)
        return s32(emu.call(cmp, a, b))
    items.sort(key=functools.cmp_to_key(compare))
    emu.w(base, b"".join(items))
    emu.heap.free(a)
    emu.heap.free(b)
    return None


@fn("bsearch", sig="ppiip")
def _bsearch(emu, key, base, n, size, cmp):
    lo, hi = 0, n
    while lo < hi:
        mid = (lo + hi) // 2
        r = s32(emu.call(cmp, key, base + mid * size))
        if r == 0:
            return base + mid * size
        if r < 0:
            hi = mid
        else:
            lo = mid + 1
    return 0


@fn("newlocale", sig="ipp")
def _newlocale(emu, mask, name, base):
    return emu.state.setdefault("locale_obj", emu.alloc_data(16))


@fn("uselocale", "freelocale", sig="p")
def _uselocale(emu, loc):
    return emu.state.setdefault("locale_obj", emu.alloc_data(16))


@fn("mbtowc", sig="ppi")
def _mbtowc(emu, pwc, s, n):
    if not s:
        return 0
    b = emu.mem(s, max(1, min(n, 4)))
    if b[0] == 0:
        if pwc:
            emu.w32(pwc, 0)
        return 0
    for ln in (1, 2, 3, 4):
        try:
            ch = b[:ln].decode("utf-8")
            if pwc:
                emu.w32(pwc, ord(ch))
            return ln
        except UnicodeDecodeError:
            continue
    set_errno(emu, 84)
    return MASK64


@fn("getentropy", sig="pi")
def _getentropy(emu, p, n):
    emu.w(p, os.urandom(n))
    return 0


# ============================================================================ dl*
@fn("dlopen", sig="pi")
def _dlopen(emu, name, flags):
    n = emu.cstr(name) if name else "<self>"
    handles = emu.state.setdefault("dl", {})
    h = 0x1000 + 0x10 * (len(handles) + 1)
    handles[h] = n
    emu.log.write(f"  dlopen({n!r}) -> {h:#x}\n")
    return h


@fn("dlsym", sig="pp")
def _dlsym(emu, h, name):
    n = emu.cstr(name)
    for lib in emu.libs:
        if n in lib.exports:
            return lib.exports[n]
    if n in HLE.table:
        return emu.thunk(n)
    emu.log.write(f"  dlsym({emu.state.get('dl', {}).get(h)!r}, {n!r}) -> NULL\n")
    return 0


@fn("dlclose", sig="p")
def _dlclose(emu, h):
    return 0


@fn("dlerror", ret="i")
def _dlerror(emu):
    return 0


# ============================================================================ pthread (single-thread stubs for now)
@fn("pthread_mutex_init", "pthread_mutex_destroy", "pthread_mutex_lock", "pthread_mutex_unlock",
    "pthread_mutex_trylock", "pthread_mutexattr_init", "pthread_mutexattr_settype",
    "pthread_mutexattr_destroy", "pthread_cond_init", "pthread_cond_destroy", "pthread_cond_signal",
    "pthread_cond_broadcast", "pthread_attr_init", "pthread_attr_destroy", "pthread_attr_setdetachstate",
    "pthread_attr_setstacksize", "pthread_rwlock_init", "pthread_rwlock_rdlock", "pthread_rwlock_wrlock",
    "pthread_rwlock_unlock", "pthread_rwlock_destroy", "pthread_detach", "pthread_setname_np",
    "sem_init", "sem_destroy", "sem_post", "pthread_sigmask", "sigaction", "sigemptyset", "sigaddset",
    sig="pp")
def _pt_ok(emu, a, b):
    return 0


@fn("pthread_self", ret="i")
def _pthread_self(emu):
    return emu.state.get("cur_thread", 0x7000)


@fn("pthread_equal", sig="ii")
def _pthread_equal(emu, a, b):
    return int(a == b)


@fn("pthread_key_create", sig="pp")
def _pthread_key_create(emu, keyp, dtor):
    keys = emu.state.setdefault("tls_keys", {})
    k = len(keys) + 1
    keys[k] = 0
    emu.w32(keyp, k)
    return 0


@fn("pthread_key_delete", sig="i")
def _pthread_key_delete(emu, k):
    return 0


@fn("pthread_getspecific", sig="i")
def _pthread_getspecific(emu, k):
    return emu.state.setdefault("tls_keys", {}).get(k & 0xFFFFFFFF, 0)


@fn("pthread_setspecific", sig="ip")
def _pthread_setspecific(emu, k, v):
    emu.state.setdefault("tls_keys", {})[k & 0xFFFFFFFF] = v
    return 0


@fn("pthread_once", sig="pp")
def _pthread_once(emu, ctl, init):
    if emu.r32(ctl) == 0:
        emu.w32(ctl, 1)
        emu.call(init)
    return 0


@fn("pthread_create", sig="pppp")
def _pthread_create(emu, tp, attr, start, arg):
    th = emu.state.setdefault("threads", [])
    tid = 0x7100 + 0x10 * len(th)
    th.append({"tid": tid, "start": start, "arg": arg, "started": False})
    if tp:
        emu.w64(tp, tid)
    emu.log.write(f"  pthread_create(start={emu.sym(start)}, arg={arg:#x}) -> tid {tid:#x} (deferred)\n")
    return 0


@fn("pthread_cond_wait", "pthread_cond_timedwait", "sem_wait", "sem_timedwait", "sem_trywait",
    sig="ppp")
def _pt_wait(emu, *a):
    emu.log.write(f"  (blocking wait {a[0]:#x} from {emu.sym(emu.reg(XREG[30]))} -> returning immediately)\n")
    return 0


# ============================================================================ files (overlay VFS)
class Vfs:
    """Maps guest paths to host paths. Original game files are READ-ONLY; writes go to a sandbox."""

    def __init__(self, mounts, sandbox):
        self.mounts = sorted(mounts.items(), key=lambda kv: -len(kv[0]))  # guest prefix -> host dir (ro)
        self.sandbox = sandbox

    def resolve(self, gpath, write=False):
        gpath = gpath.replace("//", "/")
        for prefix, host in self.mounts:
            if gpath == prefix or gpath.startswith(prefix.rstrip("/") + "/"):
                rel = gpath[len(prefix):].lstrip("/")
                sb = os.path.join(self.sandbox, prefix.strip("/").replace("/", "_"), rel)
                ro = os.path.join(host, rel) if host else None
                if write:
                    os.makedirs(os.path.dirname(sb), exist_ok=True)
                    if ro and os.path.isfile(ro) and not os.path.exists(sb):
                        shutil.copyfile(ro, sb)
                    return sb
                if os.path.exists(sb):
                    return sb
                return ro if ro and os.path.exists(ro) else sb
        sb = os.path.join(self.sandbox, "_unmapped", gpath.strip("/").replace(":", "_"))
        if write:
            os.makedirs(os.path.dirname(sb), exist_ok=True)
        return sb


def _vfs(emu):
    return emu.state["vfs"]


def _fds(emu):
    return emu.state.setdefault("fds", {})


def _open_host(emu, gpath, mode):
    write = any(c in mode for c in "wa+")
    hp = _vfs(emu).resolve(gpath, write)
    try:
        f = open(hp, mode if "b" in mode else mode + "b")
    except OSError as e:
        emu.log.write(f"  open {gpath!r} ({mode}) -> {hp} FAILED {e.strerror}\n")
        set_errno(emu, e.errno or ENOENT)
        return None
    emu.log.write(f"  open {gpath!r} ({mode}) -> {hp}\n")
    return f


@fn("open", sig="pii")
def _open(emu, path, flags, mode):
    p = emu.cstr(path)
    acc = flags & 3
    m = "rb" if acc == 0 else ("r+b" if os.path.exists(_vfs(emu).resolve(p)) and not flags & 0x200 else "w+b")
    if flags & 0x400:
        m = "ab"
    if flags & 0x40 and acc and not os.path.exists(_vfs(emu).resolve(p)):
        m = "w+b"
    f = _open_host(emu, p, m)
    if not f:
        return MASK64
    fds = _fds(emu)
    fd = max([2] + list(fds)) + 1
    fds[fd] = f
    return fd


@fn("close", sig="i")
def _close(emu, fd):
    f = _fds(emu).pop(s32(fd), None)
    if f:
        f.close()
    return 0


@fn("read", sig="ipi")
def _read(emu, fd, buf, n):
    f = _fds(emu).get(s32(fd))
    if not f:
        set_errno(emu, EBADF)
        return MASK64
    d = f.read(n)
    emu.w(buf, d)
    return len(d)


@fn("write", sig="ipi")
def _write(emu, fd, buf, n):
    d = emu.mem(buf, n)
    if s32(fd) in (1, 2):
        emu.log.write(f"[fd{fd}] " + d.decode("utf-8", "replace"))
        return n
    f = _fds(emu).get(s32(fd))
    if not f:
        set_errno(emu, EBADF)
        return MASK64
    f.write(d)
    return n


@fn("lseek", sig="iii")
def _lseek(emu, fd, off, whence):
    f = _fds(emu).get(s32(fd))
    if not f:
        return MASK64
    return f.seek(s64(off), whence)


@fn("pread", sig="ipii")
def _pread(emu, fd, buf, n, off):
    f = _fds(emu).get(s32(fd))
    pos = f.tell()
    f.seek(off)
    d = f.read(n)
    f.seek(pos)
    emu.w(buf, d)
    return len(d)


@fn("pwrite", sig="ipii")
def _pwrite(emu, fd, buf, n, off):
    f = _fds(emu).get(s32(fd))
    if not f:
        set_errno(emu, EBADF)
        return MASK64
    pos = f.tell()
    f.seek(off)
    f.write(emu.mem(buf, n))
    f.seek(pos)
    return n


@fn("ftruncate", "truncate", sig="ii")
def _ftruncate(emu, fd, n):
    f = _fds(emu).get(s32(fd))
    if f:
        f.truncate(n)
    return 0


@fn("__libc_current_sigrtmin", ret="i")
def _sigrtmin(emu):
    return 34


@fn("__libc_current_sigrtmax", ret="i")
def _sigrtmax(emu):
    return 64


@fn("__ctype_get_mb_cur_max", ret="i")
def _mb_cur_max(emu):
    return 4


@fn("__google_potentially_blocking_region_begin", "__google_potentially_blocking_region_end", ret="v")
def _google_region(emu):
    return None


def _android_mtime(emu, hp, s):
    """The 7z copy of the data shifted every mtime by 2 h; the engine compares mtimes with its
    `hashcache` and would re-hash gigabytes. Report the recorded Android mtime when the size matches."""
    tbl = emu.state.get("mtime_table")
    if tbl is None:
        tbl = emu.state["mtime_table"] = {}
        src = emu.state.get("hashcache_path")
        if src and os.path.exists(src):
            for line in open(src, "rb"):
                parts = line.split()
                if len(parts) == 4:
                    tbl[parts[0].decode()] = (int(parts[1]), int(parts[2]))
    rec = tbl.get(os.path.basename(hp))
    return rec[1] if rec and rec[0] == s.st_size else s.st_mtime


def _fill_stat(emu, st, hp):
    s = os.stat(hp)
    mode = (0o040755 if os.path.isdir(hp) else 0o100644)
    # struct stat (arm64 bionic): dev u64, ino u64, mode u32, nlink u32, uid u32, gid u32, rdev u64, pad u64,
    # size i64, blksize i32, pad i32, blocks i64, atime/mtime/ctime {i64 sec, i64 nsec}
    data = struct.pack("<QQIIIIQQqiiq", 1, s.st_ino & MASK64, mode, 1, 10123, 10123, 0, 0, s.st_size, 4096, 0,
                       (s.st_size + 511) // 512)
    mt = _android_mtime(emu, hp, s)
    for t in (mt, mt, mt):
        data += struct.pack("<qq", int(t), 0)
    emu.w(st, data + b"\0" * 8)


@fn("stat", "lstat", sig="pp")
def _stat(emu, path, st):
    p = emu.cstr(path)
    hp = _vfs(emu).resolve(p)
    if not os.path.exists(hp):
        set_errno(emu, ENOENT)
        return MASK64
    _fill_stat(emu, st, hp)
    return 0


@fn("fstat", sig="ip")
def _fstat(emu, fd, st):
    f = _fds(emu).get(s32(fd))
    if not f:
        set_errno(emu, EBADF)
        return MASK64
    _fill_stat(emu, st, f.name)
    return 0


@fn("access", sig="pi")
def _access(emu, path, mode):
    p = emu.cstr(path)
    ok = os.path.exists(_vfs(emu).resolve(p))
    emu.log.write(f"  access({p!r}) -> {ok}\n")
    if not ok:
        set_errno(emu, ENOENT)
    return 0 if ok else MASK64


@fn("mkdir", sig="pi")
def _mkdir(emu, path, mode):
    hp = _vfs(emu).resolve(emu.cstr(path), write=True)
    if os.path.isdir(hp):
        set_errno(emu, EEXIST)
        return MASK64
    os.makedirs(hp, exist_ok=True)
    return 0


@fn("unlink", "remove", "rmdir", sig="p")
def _unlink(emu, path):
    p = emu.cstr(path)
    hp = _vfs(emu).resolve(p, write=False)
    if hp.startswith(_vfs(emu).sandbox) and os.path.exists(hp):
        (os.rmdir if os.path.isdir(hp) else os.remove)(hp)
        return 0
    emu.log.write(f"  unlink({p!r}) ignored (not in sandbox)\n")
    return 0


@fn("rename", sig="pp")
def _rename(emu, a, b):
    ha = _vfs(emu).resolve(emu.cstr(a), write=True)
    hb = _vfs(emu).resolve(emu.cstr(b), write=True)
    os.replace(ha, hb)
    return 0


# --- stdio FILE* : guest FILE objects are 152-byte blobs; host file kept in a dict
FILE_SIZE = 152


def _files(emu):
    return emu.state.setdefault("files", {})


@fn("fopen", sig="pp")
def _fopen(emu, path, mode):
    p, m = emu.cstr(path), emu.cstr(mode)
    f = _open_host(emu, p, m.replace("t", ""))
    if not f:
        return 0
    fp = emu.heap.malloc(FILE_SIZE)
    _files(emu)[fp] = f
    return fp


@fn("fdopen", sig="ip")
def _fdopen(emu, fd, mode):
    f = _fds(emu).get(s32(fd))
    if not f:
        return 0
    fp = emu.heap.malloc(FILE_SIZE)
    _files(emu)[fp] = f
    return fp


@fn("fclose", sig="p")
def _fclose(emu, fp):
    f = _files(emu).pop(fp, None)
    if f:
        f.close()
    return 0


def _std(emu, fp):
    sf = emu.state.get("__sF", 0)
    if sf and sf <= fp < sf + 3 * FILE_SIZE:
        return (fp - sf) // FILE_SIZE
    return None


@fn("fread", sig="piip")
def _fread(emu, buf, sz, n, fp):
    f = _files(emu).get(fp)
    if not f or not sz:
        return 0
    d = f.read(sz * n)
    emu.w(buf, d)
    return len(d) // sz


@fn("fwrite", sig="piip")
def _fwrite(emu, buf, sz, n, fp):
    d = emu.mem(buf, sz * n)
    s = _std(emu, fp)
    if s is not None:
        emu.log.write(f"[std{s}] " + d.decode("utf-8", "replace"))
        return n
    f = _files(emu).get(fp)
    if not f:
        return 0
    f.write(d)
    return n


@fn("fputs", sig="pp")
def _fputs(emu, s, fp):
    t = emu.cstr(s, enc=None)
    return _fwrite(emu, s, 1, len(t), fp) if t else 0


@fn("fputc", "putc", sig="ip")
def _fputc(emu, c, fp):
    if _std(emu, fp) is not None:
        emu.log.write(chr(c & 0xFF))
        return c
    f = _files(emu).get(fp)
    if f:
        f.write(bytes([c & 0xFF]))
    return c


@fn("fprintf", sig="ppv")
def _fprintf(emu, fp, fmt, va):
    s = format_printf(emu, emu.cstr(fmt), va).encode()
    if _std(emu, fp) is not None:
        emu.log.write(f"[std{_std(emu, fp)}] " + s.decode())
    elif fp in _files(emu):
        _files(emu)[fp].write(s)
    return len(s)


@fn("vfprintf", sig="ppp")
def _vfprintf(emu, fp, fmt, va):
    s = format_printf(emu, emu.cstr(fmt), VaList(emu, va)).encode()
    if _std(emu, fp) is not None:
        emu.log.write(f"[std{_std(emu, fp)}] " + s.decode())
    elif fp in _files(emu):
        _files(emu)[fp].write(s)
    return len(s)


@fn("fseek", "fseeko", sig="pii")
def _fseek(emu, fp, off, wh):
    f = _files(emu).get(fp)
    if not f:
        return MASK64
    f.seek(s64(off), wh)
    return 0


@fn("ftell", "ftello", sig="p")
def _ftell(emu, fp):
    f = _files(emu).get(fp)
    return f.tell() if f else MASK64


@fn("fflush", sig="p")
def _fflush(emu, fp):
    f = _files(emu).get(fp)
    if f:
        f.flush()
    return 0


@fn("feof", sig="p")
def _feof(emu, fp):
    f = _files(emu).get(fp)
    if not f:
        return 1
    pos = f.tell()
    eof = not f.read(1)
    f.seek(pos)
    return int(eof)


@fn("ferror", "clearerr", sig="p")
def _ferror(emu, fp):
    return 0


@fn("fileno", sig="p")
def _fileno(emu, fp):
    s = _std(emu, fp)
    if s is not None:
        return s
    f = _files(emu).get(fp)
    fds = _fds(emu)
    for k, v in fds.items():
        if v is f:
            return k
    fd = max([2] + list(fds)) + 1
    fds[fd] = f
    return fd


@fn("fgets", sig="pip")
def _fgets(emu, buf, n, fp):
    f = _files(emu).get(fp)
    if not f:
        return 0
    line = f.readline(max(n - 1, 0))
    if not line:
        return 0
    emu.w(buf, line + b"\0")
    return buf


@fn("fgetc", "getc", "getc_unlocked", sig="p")
def _fgetc(emu, fp):
    f = _files(emu).get(fp)
    b = f.read(1) if f else b""
    return b[0] if b else MASK64


@fn("ungetc", sig="ip")
def _ungetc(emu, c, fp):
    f = _files(emu).get(fp)
    if f:
        f.seek(-1, 1)
    return c


@fn("flockfile", "funlockfile", sig="p", ret="v")
def _flockfile(emu, fp):
    return None


@fn("rewind", sig="p", ret="v")
def _rewind(emu, fp):
    f = _files(emu).get(fp)
    if f:
        f.seek(0)


@fn("isatty", sig="i")
def _isatty(emu, fd):
    return 0


@fn("realpath", sig="pp")
def _realpath(emu, p, out):
    s = emu.cstr(p)
    if not out:
        return emu.new_cstr(s)
    emu.w(out, s.encode() + b"\0")
    return out


@fn("opendir", sig="p")
def _opendir(emu, path):
    p = emu.cstr(path)
    hp = _vfs(emu).resolve(p)
    names = set()
    for cand in {hp, _vfs(emu).resolve(p, write=False)}:
        if os.path.isdir(cand):
            names.update(os.listdir(cand))
    if not os.path.isdir(hp):
        emu.log.write(f"  opendir({p!r}) -> ENOENT\n")
        set_errno(emu, ENOENT)
        return 0
    d = emu.heap.malloc(64)
    emu.state.setdefault("dirs", {})[d] = {"names": sorted(names), "i": 0,
                                           "ent": emu.heap.malloc(280), "path": hp}
    emu.log.write(f"  opendir({p!r}) -> {len(names)} entries\n")
    return d


@fn("readdir", sig="p")
def _readdir(emu, d):
    st = emu.state.get("dirs", {}).get(d)
    if not st or st["i"] >= len(st["names"]):
        return 0
    name = st["names"][st["i"]]
    st["i"] += 1
    isdir = os.path.isdir(os.path.join(st["path"], name))
    nb = name.encode()[:255]
    # struct dirent: u64 ino, i64 off, u16 reclen, u8 type, char name[256]
    emu.w(st["ent"], struct.pack("<QqHB", 1, st["i"], 280, 4 if isdir else 8) + nb + b"\0")
    return st["ent"]


@fn("closedir", sig="p")
def _closedir(emu, d):
    emu.state.get("dirs", {}).pop(d, None)
    return 0
