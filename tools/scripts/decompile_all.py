"""Decompile every .pyc in a folder with uncompyle6, restoring the original source tree
(from co_filename, e.g. SourceGK/DBGKBIN/scripts/lib/UserDict.py).
usage: decompile_all.py <pyc_dir> <out_dir>"""
import io, os, sys, traceback
from concurrent.futures import ProcessPoolExecutor
from xdis import load_module
from uncompyle6.main import decompile

def one(args):
    pyc, outroot = args
    try:
        ver, ts, magic, co, pypy, src_size, sip = load_module(pyc)
        rel = co.co_filename.replace("\\", "/").lstrip("./")
        rel = rel.split("scripts/", 1)[-1] if "scripts/" in rel else os.path.basename(pyc)[:-4] + ".py"
        dst = os.path.join(outroot, rel)
        os.makedirs(os.path.dirname(dst), exist_ok=True)
        buf = io.StringIO()
        try:
            decompile(co, ver, buf, showasm=None, timestamp=ts, magic_int=magic, source_size=src_size, code_objects={})
            status = "ok"
        except Exception as e:
            buf.write("\n# !!! DECOMPILE ERROR: %r\n" % (e,))
            status = "partial"
        with open(dst, "w", encoding="utf-8") as f:
            f.write(buf.getvalue())
        return (pyc, rel, status)
    except Exception as e:
        return (pyc, None, "fail: %r" % (e,))

if __name__ == "__main__":
    src, out = sys.argv[1], sys.argv[2]
    jobs = [(os.path.join(src, n), out) for n in sorted(os.listdir(src)) if n.endswith(".pyc")]
    res = []
    with ProcessPoolExecutor(max_workers=8) as ex:
        for r in ex.map(one, jobs, chunksize=4):
            res.append(r)
    with open(os.path.join(out, "_decompile_report.txt"), "w", encoding="utf-8") as f:
        for pyc, rel, st in res:
            f.write(f"{st}\t{rel}\t{os.path.basename(pyc)}\n")
    from collections import Counter
    print(Counter(r[2].split(":")[0] for r in res))
