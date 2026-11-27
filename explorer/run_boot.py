"""Phase-1 boot explorer driver (runs on Windows and Linux: pure Python + Unicorn).

usage: python run_boot.py [--stage init|boot] [--frames N] [--seconds S] [--quiet-imports] [--log FILE]

Loads libgk.so (+ libsakasho.so, libmobageemoji.so) from the offline build into an emulated AArch64
address space, binds imports to HLE thunks, runs the static initializers, then (stage "boot") plays
the Android lifecycle on an emulated UI thread: ANativeActivity_onCreate -> onStart -> onResume ->
onInputQueueCreated -> onNativeWindowCreated -> onWindowFocusChanged, while android_main runs on its
own guest thread. Stops after N swapped frames, a time budget, or when all threads block.
Never writes into the original game folder: guest writes go to explorer/sandbox/.
"""
import argparse
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from emu import Emu, HLE, LIB_BASE, align_up, XREG  # noqa: E402
from elfload import GuestLib  # noqa: E402
import hle_libc  # noqa: E402  (registers libc HLE)
import gthreads  # noqa: E402  (threads/sync/pipes/looper; overrides single-thread stubs)
import hle_android  # noqa: E402  (JNI, NDK, EGL, GLES, OpenSL)
import hle_syscall  # noqa: E402  (raw `svc #0` Linux syscalls used by the protection code)

APK2 = os.path.join(ROOT, "work", "apk2")
LIBDIR = os.path.join(APK2, "lib", "arm64-v8a")                       # offline build v2.0.1
BASE_APK = os.path.join(APK2, "xapk", "com.dena.a12021245.apk")
PACK_APK = os.path.join(APK2, "xapk", "gk_asset_pack.apk")
GAME_FILES = os.path.join(ROOT, "com.dena.a12021245", "files")
PKG = "com.dena.a12021245"
APK_GUEST_DIR = f"/data/app/{PKG}"

DATA_IMPORTS = {"__sF": 3 * 152, "__stack_chk_guard": 8, "tzname": 16}


def is_sakasho_api(name):
    return name.startswith(("_ZN7Sakasho", "_ZNK7Sakasho"))


def load_libraries(emu):
    libs = {}
    base = LIB_BASE
    for name in ["libmobageemoji.so", "libsakasho.so", "libgk.so"]:
        lib = GuestLib(emu, os.path.join(LIBDIR, name), base)
        libs[name] = lib
        emu.log.write(f"loaded {name} at {base:#x} size {lib.size:#x}, {len(lib.exports)} exports\n")
        base = align_up(base + lib.size + 0x100000, 0x1000000)

    data_syms = {}

    def data_symbol(name):
        if name not in data_syms:
            if name.startswith("SL_IID_"):
                guid = emu.alloc_data(16)
                emu.w(guid, os.urandom(16))
                p = emu.alloc_data(8)
                emu.w64(p, guid)
                emu.state.setdefault("sl_iids", {})[guid] = name
            else:
                p = emu.alloc_data(DATA_IMPORTS[name])
                if name == "__stack_chk_guard":
                    emu.w64(p, 0x5AFE5AFE12345678)
                if name == "__sF":
                    emu.state["__sF"] = p
                if name == "tzname":
                    emu.w64(p, emu.new_cstr("JST"))
                    emu.w64(p + 8, emu.new_cstr("JST"))
            data_syms[name] = p
        return data_syms[name]

    order = [libs["libgk.so"], libs["libsakasho.so"], libs["libmobageemoji.so"]]

    def resolver_for(lib):
        def resolve(name, is_plt):
            if name in DATA_IMPORTS or name.startswith("SL_IID_"):
                return data_symbol(name)
            if is_sakasho_api(name) and lib.name == "libgk.so":
                return emu.thunk(name)          # SDK API: stub on host
            for other in order:
                if other is not lib and name in other.exports:
                    return other.exports[name]
            return emu.thunk(name)
        return resolve

    for lib in order:
        unresolved = lib.relocate(resolver_for(lib))
        if unresolved:
            emu.log.write(f"{lib.name}: unresolved {sorted(unresolved)[:20]}\n")

    imported = sorted(set(emu.thunks) - {"__host_return__", "__thread_exit__"})
    hle_android._install_gl_stubs(imported)
    missing = [n for n in imported if n not in HLE.table]
    emu.log.write(f"imports bound to HLE thunks: {len(imported)} ({len(imported) - len(missing)} implemented)\n")

    sandbox = os.path.join(HERE, "sandbox")
    emu.state["vfs"] = hle_libc.Vfs({
        f"/storage/emulated/0/Android/data/{PKG}/files": GAME_FILES,
        f"/sdcard/Android/data/{PKG}/files": GAME_FILES,
        f"/data/user/0/{PKG}": None,
        f"/data/data/{PKG}": None,
        APK_GUEST_DIR: os.path.dirname(BASE_APK),
    }, sandbox)
    return libs


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--stage", default="boot", choices=["init", "boot"])
    ap.add_argument("--frames", type=int, default=3)
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--quiet-imports", action="store_true")
    ap.add_argument("--taps", default="", help="comma list of frame:x:y touch taps, e.g. 300:360:900")
    ap.add_argument("--screen", default="720x1280", help="surface size WxH (game is portrait)")
    ap.add_argument("--trace-from-frame", type=int, default=-1, help="enable full import tracing from frame N")
    ap.add_argument("--keep-sandbox", action="store_true", help="keep files written by previous runs")
    ap.add_argument("--log", default=os.path.join(HERE, "boot.log"))
    args = ap.parse_args()
    log = open(args.log, "w", encoding="utf-8", buffering=1)
    emu = Emu(log=log, trace_imports=not args.quiet_imports)
    emu.quiet = {"malloc", "free", "calloc", "realloc", "memcpy", "memmove", "memset", "strlen", "memcmp",
                 "strcmp", "pthread_mutex_lock", "pthread_mutex_unlock", "__errno", "strncmp", "strchr",
                 "pthread_getspecific", "pthread_setspecific", "memchr", "strcpy"}
    t0 = time.time()
    sandbox = os.path.join(HERE, "sandbox")
    if not args.keep_sandbox and os.path.isdir(sandbox):
        import shutil
        shutil.rmtree(sandbox)            # deterministic runs: start from the user's data as-is
    emu.state["hashcache_path"] = os.path.join(GAME_FILES, "hashcache")
    hle_syscall.install(emu)
    libs = load_libraries(emu)

    s = gthreads.Scheduler(emu)
    main_t = s.new_thread("main(ui)")
    s.cur = main_t
    from unicorn.arm64_const import UC_ARM64_REG_TPIDR_EL0
    emu.uc.reg_write(UC_ARM64_REG_TPIDR_EL0, main_t.tls)

    status = "ok"
    try:
        jni = hle_android.JNI(emu) if args.stage == "boot" else None
        # Same order as MyNativeActivity's static block: loadLibrary("mobageemoji"), ("sakasho"), ("gk")
        for name in ["libmobageemoji.so", "libsakasho.so", "libgk.so"]:
            fns = libs[name].init_functions()
            log.write(f"=== {name}: running {len(fns)} initializers\n")
            for f in fns:
                emu.call(f)
            onload = libs[name].exports.get("JNI_OnLoad")
            if onload and jni:
                v = emu.call(onload, jni.vm, 0)
                log.write(f"=== {name}: JNI_OnLoad -> {v:#x}\n")
        log.write("=== all static initializers done\n")
        if args.stage == "boot":
            hle_android.build_activity(emu, {
                "apks": [BASE_APK, PACK_APK], "base_apk": BASE_APK,
                "apk_guest_path": f"{APK_GUEST_DIR}/{os.path.basename(BASE_APK)}",
                "screen": tuple(int(v) for v in args.screen.lower().split("x")),
            })
            hle_android.queue_lifecycle(emu, libs["libgk.so"], main_t)
            gl = hle_android._gl(emu)
            taps = sorted(tuple(int(v) for v in t.split(":")) for t in args.taps.split(",") if t)

            def until():
                while taps and gl["frame"] >= taps[0][0]:
                    _, x, y = taps.pop(0)
                    hle_android.inject_tap(emu, x, y)
                hle_android.pump_input(emu)
                if 0 <= args.trace_from_frame <= gl["frame"] and not emu.trace_imports:
                    emu.trace_imports = True
                    emu.quiet = {"malloc", "free", "memcpy", "memset", "memmove", "strlen", "memcmp", "memchr",
                                 "pthread_mutex_lock", "pthread_mutex_unlock", "__errno"} | \
                        {n for n in HLE.table if n.startswith("gl")}
                    log.write(f"=== import tracing enabled at frame {gl['frame']}\n")
                return gl["frame"] >= args.frames
            status = s.run(until=until, max_seconds=args.seconds)
    except BaseException as e:  # noqa: BLE001 - exploration: report everything
        import traceback
        from unicorn.arm64_const import UC_ARM64_REG_PC
        status = f"stopped: {e!r}"
        pc = emu.uc.reg_read(UC_ARM64_REG_PC)
        cur = s.cur.name if s.cur else "?"
        log.write(f"\n!!! {status}\n    thread={cur} pc={emu.sym(pc)}  lr={emu.sym(emu.reg(XREG[30]))}\n")
        log.write("    backtrace (frame-pointer chain):\n")
        fp = emu.reg(XREG[29])
        for _ in range(24):
            try:
                nfp, ret = emu.r64(fp), emu.r64(fp + 8)
            except Exception:
                break
            if not ret:
                break
            log.write(f"      {emu.sym(ret)}\n")
            if nfp <= fp:
                break
            fp = nfp
        log.write("    regs: " + " ".join(f"x{i}={emu.reg(XREG[i]):#x}" for i in range(8)) + "\n")
        log.write(traceback.format_exc())
    gl = emu.state.get("gl", {})
    jni = emu.state.get("jni")
    summary = [
        f"status: {status}",
        f"elapsed: {time.time() - t0:.1f}s, context switches: {s.switches}",
        f"threads: " + ", ".join(repr(t) for t in s.threads),
        f"frames swapped: {gl.get('frame', 0)}, shaders: {len(gl.get('shaders', {}))}",
        f"heap: {emu.heap.in_use_bytes() / 1e6:.1f} MB live, {(emu.heap.top - emu.heap.base) / 1e6:.1f} MB arena, mmap used: {(emu.mmap_top - emu.mmap_heap.base) / 1e6:.1f} MB",
        "top HLE calls: " + ", ".join(f"{k}={v}" for k, v in
                                      sorted(emu.call_counts.items(), key=lambda kv: -kv[1])[:30]),
        "unimplemented called: " + ", ".join(f"{k}={v}" for k, v in sorted(emu.unimpl_counts.items())),
        "unknown Java methods: " + (", ".join(sorted(jni.unknown)) if jni else "-"),
    ]
    log.write("\n" + "\n".join(summary) + "\n")
    print("\n".join(summary))


if __name__ == "__main__":
    main()
