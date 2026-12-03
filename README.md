# Megido 72 for PC (メギド７２)

An unofficial PC port of the **offline version (2.0.1) of Megido 72**, for **Windows and Linux**.

It runs the game's own ARM64 code natively: [dynarmic](https://github.com/azahar-emu/dynarmic)
recompiles it to x86-64 while it runs, and every Android service the game uses (graphics, sound,
movies, files, input, text entry, ...) is reimplemented on the PC. There is no Android emulator and
no virtual machine.

> **Not made by or affiliated with DeNA or Media.Vision.** This repository and its downloads contain
> only the PC program, **not the game**. You need your own copy of Megido 72 2.0.1 (the offline
> version), and nothing in it is ever changed.

## Download

Get the latest version from the [Releases](../../releases/latest) page:

* **Windows:** `Megido72-PC-<version>-windows-x64.zip`
* **Linux:** `Megido72-PC-<version>-linux-x64.tar.gz`

Each package has a `README.txt` with the full instructions.

## What you need

1. **The APK** of Megido 72 version 2.0.1 (the offline version), in any of these forms:
   * the XAPK file (or an APKS / APKM bundle),
   * one merged APK, or
   * the three split APKs: the main APK (`base.apk`), `config.arm64_v8a.apk` and `gk_asset_pack.apk`.
     From a phone with the game installed, `adb shell pm path com.dena.a12021245` lists them and
     `adb pull` copies each one.
2. **The offline data:** the folder `Android/data/com.dena.a12021245/files` copied from your phone
   (about 6 GB). It also holds your phone's save, which you can import.
3. **A PC with:**
   * **Windows:** 64-bit Windows 10 or 11 and a graphics card with OpenGL ES 3.0 support through
     its driver (any recent NVIDIA, AMD or Intel GPU).
   * **Linux:** x86-64 with glibc 2.35 or newer (Ubuntu 22.04+, Debian 12+, Fedora 36+, Arch, ...)
     and a graphics driver with OpenGL ES 3.0 (Mesa or the NVIDIA driver).

## Getting started

1. Unpack the download anywhere you can write to.
2. Optional: put the APK / XAPK and the offline data folder inside that folder (up to two subfolders
   deep). They are then found automatically.
3. Start `Megido72.exe` (Windows) or `./Megido72` (Linux).
4. On the first start, the program asks for anything it did not find: the APK, the offline data,
   and (optionally) your phone's save to continue it.

Later starts go straight into your save. Settings, saves and the log stay in the program's folder.

## Features

* The game in a resizable window or fullscreen, with higher render resolution, anti-aliasing and
  frame-rate settings, framed by the game's own story artwork (read from your game files).
* The program's own menus and screens in English or 日本語 (the game itself stays Japanese).
* Screen shapes: **Tablet** (the game's own 3:4 layout, default), **Phone** (the original 720×1280)
  or **Widescreen** (beta, fills the whole window).
* Mouse, keyboard and controller input; text entry with the PC keyboard and IME.
* Save slots, and importing your phone's save at any time.
* Optional gameplay changes (Settings > Gameplay): No Random Gacha, No Overleveling Bosses (Hard
  Mode), events in story order, no gacha popups, a menu button that only shows when the mouse is
  near it.
* Optional cheats (Settings > Cheats): Infinite ST, max unit levels, a free ソピア shop, and
  unlocking the whole main story for reading.

### Controls

| Input | Action |
|---|---|
| Left click (hold to drag) | Tap |
| Right click / Esc / Backspace | Back |
| Controller | Left stick / D-pad = cursor, A = tap, B = back, right stick = swipe |
| F1 or the ☰ button | Settings |
| F11 or Alt+Enter | Fullscreen |

## Reporting problems

Please open an issue and attach `m72host.log` from the program's folder: it records what happened.

## Building from source

Clone with the dynarmic submodule:

```sh
git clone --recursive <this repository's URL>
```

The program is in [`runtime/`](runtime). See [`runtime/README.md`](runtime/README.md) for the
details (build options, release packages, design notes).

**Windows** uses a portable toolchain in a `tools/` folder at the top of the repository (not
included; download these and extract them there):

| Folder in `tools/` | What |
|---|---|
| `llvm-mingw-<date>-ucrt-x86_64` | [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (Clang for Windows) |
| `cmake-<version>-windows-x86_64` | [CMake](https://cmake.org/download/) 3.24 or newer |
| `ninja` | [Ninja](https://github.com/ninja-build/ninja/releases) (`ninja.exe`) |
| `boost/boost-1.92.0` | [Boost](https://www.boost.org/) headers (header-only use) |
| `ffmpeg/ffmpeg-n8.1-latest-win64-lgpl-shared-8.1` | optional: [BtbN FFmpeg](https://github.com/BtbN/FFmpeg-Builds) LGPL shared build, for movies |

```powershell
cd runtime
.\build.ps1 -Config Release      # -> runtime\build-win\m72host.exe
```

**Linux** needs GCC 12+ or Clang 15+, CMake 3.24+, Ninja, Boost headers and the development packages
SDL builds against (the full `apt install` line for Ubuntu 22.04 is in `runtime/README.md`):

```sh
cd runtime
BOOST_ROOT=/path/to/boost CC=gcc-12 CXX=g++-12 ./build.sh Release   # -> runtime/build-linux/m72host
```

## Repository layout

| Path | What |
|---|---|
| [`runtime/`](runtime) | The PC program (`m72host`): C++ source, the game patches that run inside the game's own Python (`patches/m72_patches.py`), packaging files |
| [`explorer/`](explorer) | The Python + Unicorn boot explorer used to map what the game needs from Android (research tool) |
| [`docs/FORMATS.md`](docs/FORMATS.md) | Notes on the game's file formats |
| [`tools/scripts/`](tools/scripts) | Analysis, asset and release scripts (`make_release.py` builds the packages) |
| [`PLAN.md`](PLAN.md) | The porting plan and findings |

## License

The code of this project is licensed under the **GNU General Public License v3.0**; see
[`LICENSE`](LICENSE).

Third-party code keeps its own license: dynarmic and its bundled libraries, SDL, miniz and stb in
[`runtime/third_party/`](runtime/third_party), plus Boost and FFmpeg (as separate LGPL libraries) in
the release packages. See
[`runtime/packaging/THIRD_PARTY_NOTICES.txt`](runtime/packaging/THIRD_PARTY_NOTICES.txt). The UI font
is M PLUS 1p under the SIL Open Font License.

Megido 72, its names, characters and artwork (including the app icon in `runtime/assets/`) are
© DeNA / Media.Vision and are not covered by this project's license.
