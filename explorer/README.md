# Boot explorer (Phase 1)

A pure-Python + Unicorn harness that runs the game's original ARM64 code (`libgk.so` from the
offline build v2.0.1) with every Android/OS service replaced by Python ("HLE"). It exists to
**discover and document** exactly what the engine needs from the OS before that is rebuilt in C++
(Phase 2). It is slow by design and draws nothing; it logs everything.

Works on **Windows and Linux** (no compiled code of ours; only `unicorn`, `pyelftools`,
`capstone`, `androguard` from PyPI).

## Run
```sh
# Windows (PowerShell) — venv already set up in tools/venv
tools\venv\Scripts\python -I explorer\run_boot.py --stage boot --frames 400 --quiet-imports
# Linux
python3 -m venv tools/venv-linux && tools/venv-linux/bin/pip install unicorn pyelftools capstone androguard
tools/venv-linux/bin/python -I explorer/run_boot.py --stage boot --frames 400 --quiet-imports
```
Options: `--stage init` (only static constructors), `--frames N` (stop after N `eglSwapBuffers`),
`--seconds S` (time budget), `--quiet-imports` (don't log every import call), `--log FILE`.
Output: `explorer/boot.log` plus a summary on stdout.

Inputs (read-only): `work/apk2/` (extracted XAPK) and `com.dena.a12021245/files/` (your data).
Anything the game writes lands in `explorer/sandbox/` — the original folder is never modified.

## Layout
| File | Purpose |
|---|---|
| `emu.py` | Unicorn AArch64 setup, guest memory map, heap, import thunks + HLE dispatcher, host→guest calls |
| `elfload.py` | ELF loading and relocation (RELATIVE / ABS64 / GLOB_DAT / JUMP_SLOT) |
| `hle_libc.py` | bionic libc/libm/libdl: memory, strings, printf engine, time, math, files (overlay VFS), stdio |
| `gthreads.py` | guest threads (preemptive round robin on one CPU), mutex/condvar/semaphore, pipes, ALooper |
| `hle_android.py` | JNI + fake Java classes, NDK (APK-backed AAssetManager, input queue, config, sensors, bitmaps), EGL, GLES2 counting stubs, OpenSL ES object stubs, activity lifecycle |
| `run_boot.py` | driver: load libs → static ctors → `JNI_OnLoad` → `ANativeActivity_onCreate` → lifecycle callbacks → scheduler |

## Status (2026-11-27) — Phase 1 milestone reached
* All static constructors run; `JNI_OnLoad` of `libmobageemoji`/`libsakasho` run.
* Full lifecycle: `APP_CMD_START → RESUME → INPUT_CHANGED → INIT_WINDOW → GAINED_FOCUS`.
* Engine threads: render (android_main), Builder, HTTP, Sound, **Python**.
* Python VM loads `DBGKBIN`, decrypts the save files (AES-256), copies the master DB, shows the
  **title screen** (player ID + version text rendered by `Text2Bitmap2` with the game's fonts).
* `--taps 3000:360:900` taps "start": integrity checks pass, **the user's save loads, the home screen
  (hideout) renders** — 93 draws/frame, 108 shaders — and keeps running (17 min, 0 unimplemented calls).
* Speed: ~5 emulated frames/s (Unicorn + Python hooks). The C++/dynarmic runtime (Phase 2) is the
  path to real-time speed and real pixels.

Example: `run_boot.py --frames 15000 --seconds 1050 --quiet-imports --taps 3000:360:900`

## Lessons recorded here so the C++ runtime gets them right
* Never give Unicorn an `until` address that is also a hook target — it bakes exit addresses into
  cached translation blocks (the thunk silently becomes a stop point).
* `glGetUniformLocation` must return -1 for uniforms the program does not declare; the engine
  uses that to decide which parameters a shader has (else it dereferences unset texture params).
* `JNI_OnLoad` of `libmobageemoji` must run (it caches the JavaVM; `__sl_*` helpers crash otherwise).
* Java classes are reached through `getClassLoader().loadClass(...)`, not only `FindClass`.
* `local.mediav.Storage` supplies data paths; OBB paths are probed but unused in the offline build.
* The surface is **portrait** (manifest `screenOrientation=1`): report 720×1280, not 1280×720.
* `Text2Bitmap2.Char2Bitmap/Char2BitmapW` render white ALPHA_8 text with the game's own fonts from the
  APK (`TT_Skip-E.ttf`, `FOT-SkipStd-B.otf`); size is chosen so ascent+descent == requested pixels.
* `fscanf` must be real: `Fios::GetFileHash` parses the asset `hashcache` with it (stub = endless loop).

## Integrity / anti-tamper checks (run from Python via `ghjkhgf` → `vhkdjfhvdv` → `libmobageemoji.so` `__sl_*`)
They fire when leaving the title screen. Answer them like an unmodified phone — no patching needed:
| Check | Mechanism | Correct answer |
|---|---|---|
| Root/cheat apps (SuperSU, Magisk, Lucky Patcher, Xposed, RootCloak, …, 25 names) | JNI `PackageManager.getApplicationInfo(name)` | throw `NameNotFoundException` |
| `su` binaries | raw syscall `openat` (`svc #0`, x8=56) | `-ENOENT` |
| Emulators (Nox, MuMu/Nemu, VirtualBox, …), app cloners (Parallel Space, …) | raw `openat` of marker files | `-ENOENT` |
| Debugger | `Debug.isDebuggerConnected()`, `ptrace` | `false`, `-EPERM` |
| Device fingerprint | `Build.FINGERPRINT` + `strstr` for emulator markers | honest string without markers |
| Signature / install | `PackageManager.getPackageInfo(pkg)` signatures, installer | genuine DeNA certificate from the APK, `com.android.vending` |
| Process state | `/proc/self/{maps,status}` via raw syscalls | synthesized clean contents (TracerPid 0) |
The C++ runtime must implement raw `svc #0` syscalls as well as the libc imports.
