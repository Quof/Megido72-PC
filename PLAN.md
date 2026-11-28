# Megido 72 — Native PC Port (Windows + Linux): Plan

_Last updated: 2026-11-27 — revision 2: offline build v2.0.1 acquired; Linux is a first-class target._

**Targets:** Windows 10/11 x86-64 and Linux x86-64 (desktop distros + Steam Deck) from **one
codebase**. Stretch: ARM64 hosts (Linux/Windows on ARM), where the game's ARM64 code could run without a JIT.

## 1. What we are porting (findings)

| Item | Finding |
|---|---|
| Service status | Online service ended **2025-03-09**. DeNA shipped an **offline version** that runs entirely from local data. → **No server emulator is needed.** |
| Game build | `com.dena.a12021245/megido-72-2-0-1.xapk` = **v2.0.1 (versionCode 2011)**, the offline build. Base APK + splits `config.arm64_v8a` (native libs), `config.ja`, `config.xhdpi`, `config.xxhdpi`, and install-time asset pack `gk_asset_pack` (815 MB). All signed by **DeNA Co., Ltd.** (cert SHA-256 `43a50956…dddc`; check with `tools/scripts/apkinfo.py`); all six pass `apksigner verify` (v1/v2/v3 schemes). Matches the saves: its scripts use `server_only_user_data`. |
| Native code | `libgk.so` (16.6 MB, ARM64 only): Media.Vision **MVGL/MVGE engine** + **embedded CPython 2.7** + Poco, OpenSSL, Bullet, Recast/Detour, Photon, Firebase, libc++. **~34k exported (named) C++ symbols**. Entry: `ANativeActivity_onCreate` → `android_main` (stock `native_app_glue`). Plus `libsakasho.so` (DeNA SDK, also provides libc++abi/unwind symbols) and `libmobageemoji.so`. No x86 build. |
| Java shell | `local.mediav.*` (~4k lines): text-to-bitmap, edit/message boxes, web view, movie player, prefs, notifications. Called from native via ~30 JNI method IDs. |
| Game logic | **719 Python 2.7 `.pyc` scripts** in `DBGKBIN.android.mvgl` (base APK assets). Standard opcodes → decompile cleanly. 2.0.1 adds offline-only scenes (`scene_basecamp_offline_only`, `ui_refund_message`, `scene_staffroll`, …); 477 scripts changed vs. 1.80.2. |
| Script → engine API | Native modules `mvge` (119 functions + Figure/Showcase/Camera/Sound/Menu/UIParts objects), `ui_manager`, `vmath`, plus SDK modules `sakasho`, `firebase`, `adjust`, `fox`, `facebook`, obfuscated `ghjkhgf`. |
| Bundled assets | Base APK: `DBGKBIN`, `GKDB_offline*` (SQLite master data), fonts **`FOT-SkipStd-B.otf`, `TT_Skip-E.ttf`** (game UI fonts) and **`Megidoral-Regular.ttf`** (in-world script), `movie_opening.mp4`. Asset pack: 67 `.mvgl` (mostly BGM), `offlinechecksumcache`, **178 `html_card_*.zip`** (HTML character cards shown in a WebView). Downloaded data: `files/` (2,068 `.mvgl`, 6.2 GB). |
| Asset container | **MDB1** archives (`.mvgl`) – binary-tree index + **doboz** LZ compression. Same family as Digimon Story: Cyber Sleuth. |
| Asset formats | `img` = PVR v3 (ETC1) · `shad` = GLSL ES source · `snd` = Ogg Vorbis · `sndc` = unknown (SE) · `geom`/`skel`(`20SE`)/`anim`(`40AE`)/`name` = MVGL model formats · `sprk` = particles (`SPAK`) · `note` = anim events · `detr`/`phys` = navmesh/physics · `db` = **plain SQLite** |
| Master data | `gk_param_editor.db` (559 tables), `gk_episode.db` (5,788 tables: all story text). Unencrypted. |
| Save data | `files/_xxx_*` – encrypted by the client. Preserved automatically by the recommended approach. |
| OS surface used by `libgk.so` | ~730 imports: ~270 libc/libm/libdl, ~37 pthread, 67 GLES2, 15 EGL, 9 OpenSL ES, 44 Android NDK (asset manager incl. `AAsset_openFileDescriptor`, input queue, looper, sensors, log), 194 Sakasho SDK, ~75 C++ runtime. Nearly identical between 1.80.2 and 2.0.1. |

**The scripts already know about Windows:** 91 branches test `mvge.getPlatform() == 'win32'` and then
read event/master data from a local `GKDB_offline_win` database. Media.Vision had an internal Windows
build of this engine. Our runtime can report `win32` to the scripts if that path proves useful
(independent of the real host OS).

## 2. Strategy

### Recommended: native HLE runtime ("m72host")
A native executable for **Windows and Linux** that **loads the original `libgk.so`** and runs its ARM64
code through **dynarmic** (a JIT that recompiles ARM64 → x86-64 at runtime, used by Switch/3DS
emulators), while **every OS service is implemented natively on the host**: libc, pthreads, GLES2/EGL,
OpenSL ES, the NDK, the JNI/Java methods, and the Sakasho SDK. No Android OS, no virtual machine, no
BlueStacks — the same model as touchHLE (iPhone apps) and Vita3K.

Why this first:
* **Fidelity** – the real engine, Python VM, battle logic, UI and save-file encryption run unchanged.
* **Bounded work** – ~730 OS functions (most trivial) vs. re-implementing ~3,400 engine functions plus formats.
* **Debuggability** – 34k symbol names let us log/trace/patch any engine function by name.
* **Incremental nativeness** – any guest function can be replaced by a native implementation via hooks.

**Why it is naturally cross-platform:** the guest never calls host code directly. Every import lands in
our dispatcher, which reads arguments from emulated ARM64 registers and calls a C++ implementation. Host
calling conventions (Win64 vs. System V) and `long` size (LLP64 vs. LP64) never leak into the guest;
HLE code uses fixed-width types (guest `long` = `int64_t`). Only a thin `platform/` layer differs per OS.

### Cross-platform architecture
| Concern | Shared choice (both OSes) | OS-specific part (`runtime/src/platform/{win32,posix}`) |
|---|---|---|
| Language / build | C++20, CMake + Ninja; deps via `FetchContent` pinned to exact commits | Windows: llvm-mingw (clang) or MSVC; Linux: GCC ≥ 12 / Clang ≥ 15 |
| CPU | dynarmic A64 (x86-64 backend) | — (ARM64 hosts: optional native-execution backend later) |
| Guest memory | identity-mapped reserved region + dynarmic fastmem | `VirtualAlloc`/`VirtualProtect` + vectored exception handler vs. `mmap(MAP_FIXED_NOREPLACE)`/`mprotect` + `SIGSEGV` handler |
| Threads / sync | `std::thread`, `std::mutex`, `std::condition_variable` | thread naming, stack sizes |
| Window / input / GL context | **SDL3**: GLES 2.0 context, mouse → touch, keyboard, gamepad | Windows: driver ES2 profile or bundled **ANGLE** (GLES on D3D11); Linux: native GLES via EGL (Mesa/NVIDIA), X11 + Wayland |
| Audio | **miniaudio** behind an OpenSL ES facade | WASAPI vs. PipeWire/PulseAudio/ALSA (inside the library) |
| Text (`Text2Bitmap`) | **FreeType + HarfBuzz** using the game's own bundled fonts (`FOT-SkipStd-B.otf`, …) → identical glyphs on both OSes | — |
| Video (`MoviePlayer`) | FFmpeg (LGPL build) for `movie_opening.mp4` etc. | — |
| WebView (HTML cards, notices) | `webview/webview` C++ library over local files | Windows: WebView2; Linux: WebKitGTK. Fallback: open in system browser |
| Dialogs (edit box, message box, picker) | drawn in-engine with Dear ImGui (no native widgets) | — |
| Files | Android path mapping; originals read-only, writes to a save dir | `%APPDATA%\Megido72` vs. `$XDG_DATA_HOME/megido72` (when the program folder is read-only; otherwise next to the program); Linux is case-sensitive like Android (no case folding) |
| Config | settings file (TOML) + Dear ImGui options overlay | — |

### Long-term option: fully native engine (Phase 9)
Run the 719 game scripts on a native CPython 2.7 and re-implement `mvge` / `ui_manager` / `vmath` +
renderer in C++. Unlocks modding, high-res, any CPU architecture, and removes the JIT. The HLE
runtime serves as the reference ("oracle"). Not required for a playable port.

Rejected: rewriting from scratch first (years before anything is playable); static recompilation
(indirect calls/vtables make it brittle); "just use BlueStacks/Waydroid" (not a port).

## 3. Phases & milestones

| # | Phase | Deliverable / milestone | Status |
|---|---|---|---|
| 0 | Recon & tooling | Asset/APK/ELF/script analysis, MDB1+doboz tools, Ghidra projects, decompiled scripts & Java — for 1.80.2 and **2.0.1** | **done** |
| 1 | **Boot explorer** (Python + Unicorn, runs on both OSes) | ELF loader, relocations, import thunks; run `.init_array`; `ANativeActivity_onCreate` → `android_main`; trace every import, file open and JNI call. Milestone: reaches first Python script load / first `eglSwapBuffers`. | **done (2026-11-27)** — boots → title screen (player ID/version text rendered with the game fonts) → injected tap → integrity checks pass → **your save loads → home screen** (93 draws/frame, 108 shaders), runs 17 min with zero unimplemented calls. Saves written only to the sandbox. Every OS/Java/syscall interaction the game needs is now known and documented in `explorer/README.md`. |
| 2 | C++ runtime core (**Windows + Linux from day one**) | CMake project; `platform/` abstraction (memory reservation, fault handling, threads); dynarmic A64; identity-mapped guest memory; guest threads (TPIDR_EL0, exclusive monitor); HLE dispatch; host↔guest call bridge; varargs/printf. Milestone: Phase-1 trace reproduced at native speed on both OSes; CI builds and runs a headless boot test on `windows-latest` and `ubuntu-latest`. | **reached on Windows (2026-11-27)** — `runtime/m72host` boots natively to the **home screen with the user's save** (title ~5 s, home ~25 s after a scripted tap; 93 draws/frame, 108 shaders), zero unimplemented calls, originals untouched. Reads libs/assets straight from the user's APK files. Remaining for this phase: Linux build verification (needs WSL2 or CI). |
| 3 | Platform layer | SDL3 window/input; EGL → GLES2 context; GLES2 passthrough with ETC1 decode fallback; AAssetManager over base APK + asset pack (incl. `AAsset_openFileDescriptor`); Android path mapping; NativeActivity lifecycle + AInputQueue (mouse → touch, Esc → Back, gamepad). Milestone: **title screen renders on Windows and Linux**. | **reached on Windows (2026-11-27)** — SDL3 window + real GLES 3.x (virtual 720×1280 framebuffer, letterboxed, non-sRGB), ETC1→ETC2, OES VAOs; mouse → touch, Esc/right-click → Back, controller virtual cursor. Title ~29 fps; home/quest map and battles render. Game patches run inside the game's Python (preamble skipped, fresh starts get the full original opening and then the quest map — see `runtime/README.md`). Remaining: Linux verification. |
| 4 | Java layer | `Text2Bitmap` (FreeType + HarfBuzz + game fonts), SharedPreferences (file-backed), DeviceInfo, EditBox/MessageBox/Picker (Dear ImGui), MoviePlayer (FFmpeg), WebView (`webview/webview` for HTML cards), notifications (no-op). Milestone: menus with text, opening movie plays. | **in progress** — done: **EditBox** (host-drawn box, keyboard/IME, game font) and **MoviePlayer** (FFmpeg + SDL audio; the opening movie plays in full with sound, skippable). Remaining: WebView, MessageBox/Picker, Text2Bitmap via FreeType/HarfBuzz, movie subtitles. |
| 5 | Audio | OpenSL ES engine/output-mix/buffer-queue players → miniaudio. Milestone: BGM, SE, voices on WASAPI and PipeWire/PulseAudio. | **reached on Windows (2026-11-27)** — OpenSL ES buffer queues on SDL3 audio (SDL instead of miniaudio: already linked, mixes/resamples per stream): BGM, voices and effects play; movies have sound. Fixed a libc bug on the way (`fopen` returned -1 instead of NULL, which broke music streamed from the asset pack). |
| 6 | SDK stubs | Sakasho (whatever the offline build still calls), Firebase, Adjust, Fox, Facebook, Photon. Milestone: all offline flows work (story, quests, battles, offline gacha, powerups, raid/kinniki modes). | **in progress** — gameplay sweep tooling (`patches/debug/sweep.py`, `tools/scripts/jni_coverage.py`); 70/89 Java methods the engine names are implemented (SDK no-ops, quit/confirm, toasts, prefs, open URL). Found and fixed: OpenSL callback race (crash), settings persistence. Open: **web views** (help/terms/character cards), message box/picker/text box (not seen yet), summon/shop/battle coverage needs a save past quest 2-1. |
| 7 | Save data | Import your existing `files/` folder into the per-OS save dir; verify progress loads and saves; saves stay byte-compatible between Windows, Linux and the phone. | **in progress (2026-11-27)** — save slots: each slot is a copy-on-write save folder over the read-only data folder (`saves/slotN` + `slot.ini`); "Phone save" continues the phone's save, "Start new save" hides it and starts the prologue; launcher screen lists slots with player name/rank (written by the game patch on every save) and last played; delete goes to the Recycle Bin. Phone saves are imported by copying their `_xxx_` files into a new slot (first start, or Settings > Saves at any time). Remaining: copying a slot back to the phone format, Linux check. |
| 8 | Polish & packaging | Resizable window/fullscreen, DPI, keyboard shortcuts, controller (Steam Deck layout), settings. Releases: Windows `.zip`; Linux **AppImage** + tarball (Flatpak later). One setup CLI on both OSes that imports the user's own XAPK + data — no game files redistributed. | **in progress** — done: landscape window with background art and gold frame, window presets 720p–4K, fullscreen, fit vs native 1:1, render resolution (default 3× supersampling + area-filter downscale; Match = 1:1), MSAA 2/4/8× (default 4×, multisampled twins of the game render targets), 60/120/display fps (engine's SetTargetFPS hooked), ☰ Settings menu (Gameplay/Graphics/Sound/Controls/Cheats; Gameplay + Cheats pages are placeholders), settings.ini. Standalone start-up (2026-11-27): finds the APK and the offline data next to the program (2 levels), else asks once (in-window screens in the launcher's look + Windows file/folder picker) and remembers them, then offers to import the phone save or skip to a new game; unpacks the XAPK's APKs once to `cache/apk` with a progress screen; portable (everything next to the exe, `%APPDATA%\Megido72` if read-only); GUI-subsystem exe with manifest. Game files accepted (by content): XAPK / APKS / APKM bundles, a merged APK (tested unsigned: the title-screen integrity checks never read the certificate), split APKs in one folder or chosen one by one (a lone main APK asks for the code split and the asset pack; it cannot run alone). Test modes (2026-11-27): No Random Gacha (one banner, a free 10-pull per completed chapter/event: 3 unowned Megido + 7 unowned orbs), Infinite ST, max all units / one unit (evolution + level) from the Settings menu, through the game patch and a file bridge. Remaining: other gacha options, more cheats, trimmed FFmpeg, release zip/AppImage. |
| 9 | (Optional) native engine | Native CPython 2.7 + C++ `mvge`/`ui_manager`/`vmath`, format documentation, no JIT. | later |

**Linux testing on this machine:** WSL2 is not installed (needs admin + reboot: `wsl --install`).
Until then Linux builds are verified in CI (GitHub Actions `ubuntu-latest`); with WSLg the Linux build
can also open a window locally.

## 4. Risks & mitigations
* **Integrity / anti-tamper checks** (`ghjkhgf` Python module → obfuscated natives in `libmobageemoji.so`; `offlinechecksumcache`, `checksumcache`/`hashcache`) → **mapped in the explorer** (see `explorer/README.md`): root-app lookups via PackageManager, raw `svc #0` syscalls probing `su`/emulator files and `/proc`, debugger, `Build.FINGERPRINT`, signing certificate. All pass by answering like an unmodified phone (genuine DeNA certificate from the user's APK) — no binary patching. The runtime must support raw syscalls, not just libc.
* **File timestamps** → copying the data (7z, USB, cloud sync) changes mtimes. The engine only uses them
  as a cache key in `hashcache` (`Fios::GetFileHash`: if size+mtime match → reuse the stored hash, else
  re-hash the file once and rewrite the cache), so a mismatch costs a one-time re-hash, never a failure.
  The runtime's file layer reports the mtime recorded in `hashcache` when the size matches, which
  avoids even that. No import step, no user action.
* **GLES2 on desktop** → Windows: AMD/NVIDIA expose ES2 contexts (`WGL_EXT_create_context_es2_profile`), else ANGLE. Linux: Mesa/NVIDIA provide GLES natively. ETC1 decoded in software if unsupported.
* **Threading** (Python thread, loader threads, audio callback) → one dynarmic instance per guest thread, shared exclusive monitor, careful condvar emulation.
* **JIT correctness** → validate against the Unicorn explorer traces and BlueStacks screenshots.
* **Linux specifics** → Wayland vs. X11 (SDL3 handles both); case-sensitive paths (match Android exactly); reserving a large guest range (reserve `PROT_NONE`, commit on demand; mind overcommit/`vm.max_map_count`); AppImage must be built on an old-glibc base (manylinux-style container); WebKitGTK availability (fallback: system browser).
* **Windows specifics** → non-ASCII user names and long paths (UTF-8 everywhere); Defender heuristics on a JIT (sign releases later); WebView2 runtime missing on old Windows 10 (fallback: system browser).
* **OS divergence** → shared code by default; CI runs the same headless boot test and a rendered-frame hash test on both OSes.
* **Legal** → personal preservation use. The project ships only its own code; users supply their own XAPK + data.

## 5. Repository layout
```
PLAN.md                    this file
docs/FORMATS.md            file-format notes (MDB1, doboz, img, snd, db, …)
tools/scripts/             our analysis tools (mdb1.py, doboz.py, elfinfo.py, apkinfo.py, …)
tools/ghidra_scripts/      Ghidra scripts (Decomp.java)
tools/ghidra_headless.ps1  Ghidra 12.2 headless wrapper (JDK 25)
tools/{ghidra_12.2_PUBLIC,jadx,jdk25,platform-tools,venv}  third-party tools (not ours)
work/apk/                  1.80.2 extract (reference only)
work/apk2/                 2.0.1 extract: xapk splits, base assets, libs, scripts, jadx
work/ghidra/               Ghidra project (libgk.so)
explorer/                  Phase 1: Python + Unicorn boot explorer
runtime/                   Phase 2+: C++ m72host runtime
  src/core/                loader, memory, threads, HLE dispatch (OS-independent)
  src/hle/                 libc, pthread, NDK, EGL/GLES, OpenSL, JNI/Java, Sakasho
  src/platform/win32/      Windows-only glue
  src/platform/posix/      Linux-only glue
com.dena.a12021245/        original game data + XAPK (input, never modified)
```

## 6. Reference / ground truth
BlueStacks (installed in `BlueStacks_nxt/`) can run the real XAPK for side-by-side comparison of
behaviour and visuals.
