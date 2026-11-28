# Summarizes an M72_PROFILE sample file (see runtime/src/core/profiler.h).
#   python profile_report.py SAMPLES LOG EXE [THREAD]
# Only samples taken during the stalls the log reports ("hitch: N ms before frame F") are counted;
# m72host.exe addresses are named with llvm-symbolizer (needs a build with debug info).
import collections
import glob
import os
import re
import subprocess
import sys

samples, logfile, exe = sys.argv[1], sys.argv[2], sys.argv[3]
only = sys.argv[4] if len(sys.argv) > 4 else None
ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

stall_frames = set()
for line in open(logfile, encoding="utf-8", errors="replace"):
    m = re.search(r"hitch: (\d+) ms before frame (\d+)", line)
    if m and "textures 0 ms (0), shaders 0 ms (0), file reads 0 ms (0.0 MB), opens 0 ms (1)" not in line:
        stall_frames.add(int(m.group(2)) - 1)   # sampled while the previous frame was the last shown

_exports = {}


def dll_function(module, off):
    # Windows DLLs: the nearest exported function at or below the offset (pefile).
    if module not in _exports:
        _exports[module] = []
        try:
            import pefile
            pe = pefile.PE(os.path.join(os.environ.get("SystemRoot", r"C:\Windows"), "System32", module), fast_load=True)
            pe.parse_data_directories(directories=[pefile.DIRECTORY_ENTRY["IMAGE_DIRECTORY_ENTRY_EXPORT"]])
            _exports[module] = sorted((e.address, (e.name or b"?").decode()) for e in pe.DIRECTORY_ENTRY_EXPORT.symbols)
        except Exception:
            pass
    best = "?"
    for addr, name in _exports[module]:
        if addr > off:
            break
        best = name
    return best


by_thread = collections.Counter()
by_module = collections.defaultdict(collections.Counter)
by_addr = collections.defaultdict(collections.Counter)
by_dllfn = collections.defaultdict(collections.Counter)
for line in open(samples):
    frame, thread, module, off = line.split()
    if int(frame) not in stall_frames:
        continue
    by_thread[thread] += 1
    if only and only not in thread:
        continue
    by_module[thread][module] += 1
    if module == "m72host.exe":
        by_addr[thread][int(off, 16)] += 1
    elif module.lower().endswith(".dll"):
        by_dllfn[thread][module + "!" + dll_function(module, int(off, 16))] += 1

print("samples during stalls, by thread:", dict(by_thread))
sym = glob.glob(os.path.join(ROOT, "tools", "llvm-mingw-*", "bin", "llvm-symbolizer.exe"))
base = 0x140000000
for thread, mods in by_module.items():
    total = sum(mods.values())
    print("\n== %s: %d samples" % (thread, total))
    for m, n in mods.most_common(8):
        print("   %5.1f%%  %s" % (100.0 * n / total, m))
    for fn, n in by_dllfn[thread].most_common(8):
        print("   %5.1f%%  %s" % (100.0 * n / total, fn))
    addrs = by_addr[thread]
    if not addrs or not sym:
        continue
    keys = list(addrs)
    out = subprocess.run([sym[0], "--obj=" + exe, "--functions=short", "--no-inlines"] + ["%#x" % (base + a) for a in keys],
                         capture_output=True, text=True).stdout.split("\n\n")
    funcs = collections.Counter()
    for a, block in zip(keys, out):
        name = block.strip().splitlines()[0] if block.strip() else "?"
        funcs[name] += addrs[a]
    for f, n in funcs.most_common(25):
        print("   %5.1f%%  %s" % (100.0 * n / total, f[:110]))
