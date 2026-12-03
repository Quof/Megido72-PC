# m72host — native runtime

Runs Megido 72's original ARM64 `libgk.so` (offline build 2.0.1) natively on **Windows and Linux**:
the ARM64 code is recompiled to x86-64 at runtime by **dynarmic**, and every Android/OS service the
game uses is implemented on the host ("HLE"). No Android, no emulator VM.

## Build

### Windows (portable toolchain already in `../tools`)
```powershell
.\build.ps1            # llvm-mingw clang + CMake + Ninja -> build-win\m72host.exe
```
Movies use FFmpeg (LGPL shared build in `../tools/ffmpeg`, BtbN n8.1); its DLLs are copied next to
the exe. Without it the build still works and movies are skipped. (For releases, a trimmed FFmpeg
with only the H.264/AAC decoders and the MP4 demuxer would cut the ~180 MB of DLLs to a few MB.)

### Linux
Needs GCC ≥ 12 or Clang ≥ 15, CMake ≥ 3.24, Ninja, and Boost headers (`libboost-dev`, or the
extracted release in `../tools/boost`), plus the headers SDL builds its X11 / Wayland / audio
support against (it loads those libraries at run time, so the program runs without any of them
installed). On Ubuntu 22.04 (CMake 3.22 there is too old: use Kitware's release):
```sh
sudo apt install g++-12 ninja-build pkg-config libasound2-dev libpulse-dev libpipewire-0.3-dev \
  libjack-dev libsndio-dev libx11-dev libxext-dev libxrandr-dev libxcursor-dev libxfixes-dev libxi-dev \
  libxss-dev libxtst-dev libxkbcommon-dev libdrm-dev libgbm-dev libgles2-mesa-dev libegl1-mesa-dev \
  libdbus-1-dev libibus-1.0-dev libudev-dev libwayland-dev wayland-protocols libdecor-0-dev liburing-dev
CC=gcc-12 CXX=g++-12 ./build.sh Release      # -> build-linux/m72host
```
Movies: the BtbN FFmpeg build `ffmpeg-n8.1-latest-linux64-lgpl-shared-8.1` extracted in
`../tools/ffmpeg` is linked and its five libraries are copied to `build-linux/lib/` (the executable's
RPATH is `$ORIGIN/lib`); without it, the system's FFmpeg via pkg-config (`libavformat-dev
libavcodec-dev libswscale-dev libswresample-dev`); without either, movies are skipped. libstdc++
and libgcc are linked statically (`M72_STATIC_CXX_RUNTIME`), so the executable only needs the
glibc it was built against or newer.

Verified (2026-11-28) in an Ubuntu 22.04 VM (QEMU on Windows: `../tools/qemu`, `../tools/vm`):
boot, title, prologue battle, opening movie, sound (PulseAudio), X11 and Wayland, the file chooser
(zenity), phone save import, Trash; and the release package on Arch Linux (glibc 2.44, Mesa 26.3).

### Windows release package
An optimized build (`-O3`, no debug info) in `build-release`, then the portable zip:
```powershell
cmake -S . -B build-release -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ "-DBOOST_ROOT=..\tools\boost\boost-1.92.0"
cmake --build build-release --parallel
..\tools\venv\Scripts\python.exe ..\tools\scripts\make_release.py
```
(with the llvm-mingw, CMake and Ninja folders from `..\tools` on `PATH`, as `build.ps1` sets them).
Output: `..\release\Megido72-PC-<version>-windows-x64\` and its `.zip`: `Megido72.exe` (the stripped
`m72host.exe`), the five FFmpeg DLLs, `assets\`, the player `README.txt` (`packaging/README.txt`)
and `LICENSES\` (`packaging/THIRD_PARTY_NOTICES.txt` + each component's license). No game files,
saves, settings or logs; the script refuses to zip if any file contains this PC's paths or user
name. The version comes from `project(... VERSION ...)` in `CMakeLists.txt`.

### Linux release package
A Release build on **Ubuntu 22.04** (its glibc 2.35 is the oldest the package then needs: Ubuntu
22.04+, Debian 12+, Fedora 36+, Arch, ...), with the BtbN FFmpeg in `../tools/ffmpeg` (see above).
Copy `build-linux/m72host` and `build-linux/lib/` into a folder on Windows (e.g.
`build-linux-release`), then:
```powershell
..\tools\venv\Scripts\python.exe ..\tools\scripts\make_release.py build-linux-release
```
The script sees the ELF `m72host` and makes `..\release\Megido72-PC-<version>-linux-x64\` and its
`.tar.gz` (executable bits kept, no owner names): `Megido72` (stripped with llvm-strip), `lib/` (the
FFmpeg libraries), `assets/`, `README.txt` (`packaging/README-linux.txt`) and `LICENSES/`, with the
same personal-data check.

## Run
Each player uses **their own copy** of the game, two components: **the APK** (Megido 72 **2.0.1**,
the offline version: the XAPK or its APKs, see below) and **the offline data**, the game data folder
from their phone (`Android/data/com.dena.a12021245/files`, ~6 GB). Neither is ever modified.

**Standalone (portable) use:** put `m72host.exe` (with its DLLs and `assets/`) in a folder, and the
APK and the offline data next to it (or in subfolders up to two levels down, e.g.
`com.dena.a12021245/files`): they are found automatically. Otherwise the first start asks for them
in the window ("The game needs two components to run: the APK and the offline data. Please select
the location of the APK." / "... of the offline data.", then the system's file / folder picker;
on Linux that needs xdg-desktop-portal or zenity, else the window says to put the files next to
the program) and
remembers them in `settings.ini` (`game_package`, `game_data`; delete those lines to choose again).
The first start then offers to **import save data from your phone** (choose the phone's `files`
folder, usually the offline data folder itself) or **Skip** to start a new game. The XAPK's APKs are compressed
inside it, so the first start unpacks them once to `cache/apk` (~950 MB, a few seconds, progress
screen). Settings, saves (`saves/`), the cache and `m72host.log` stay in the program's folder; if it
is read-only they go to `%APPDATA%\Megido72` (Linux: `~/.local/share/megido72`).

**Which game files work:** the game is three APKs (Android split APKs), and all three are needed:

| Part | File (XAPK name / name on a phone) | Holds |
|---|---|---|
| main APK | `com.dena.a12021245.apk` / `base.apk` | scripts, master data, fonts, opening movie (110 MB) |
| program code | `config.arm64_v8a.apk` / `split_config.arm64_v8a.apk` | the game's native code, `libgk.so` (21 MB) |
| asset pack | `gk_asset_pack.apk` / `split_gk_asset_pack.apk` | music, some UI data, help pages (816 MB) |

Accepted: the **XAPK**, an **APKS** (SAI) or **APKM** (APKMirror) bundle, a **merged APK** (one APK
holding all three, e.g. from an APK merger; used in place, no unpacking; a merger's own signature is
fine), or the **split APK files** (found together in one folder, or chosen one by one: when only the
main APK is found or chosen, the first start says what is missing and asks for each remaining file).
**The main APK alone is not enough**: it has none of the game's code, and some data the game needs
is only in the asset pack (the phone's data folder does not have it). From a phone with the game
installed, `adb shell pm path com.dena.a12021245` lists the three files and `adb pull` copies them.
Split APKs chosen from different folders are remembered as one `game_package` line joined with `|`.

**Save slots:** once the first start has imported a phone save or started a new game, every later
start goes straight into the save in use (`saves/current.txt`, the slot's id; without it, the most
recently played slot). Slots are changed in the game, on **Settings > Saves** (`ui/settings_menu`):
every slot with the player's name and rank (the one being played is marked); click another one to
change to it, **Start a new save...** for a new game from the prologue in a new slot, or a slot's
**Delete** button (the folder goes to the Recycle Bin; not for the slot being played). Each asks
first. Changing the slot records it as the save in use and restarts the program into it
(`platform::relaunch`: a new process on Windows, `execv` in place on Linux; the restart drops the
arguments that choose a save or script a test). `--launcher` shows the old launcher screen first
(**Start new save** / **Select existing save** with play and delete), e.g. when the save in use does
not load.
**Settings > Saves > Import save data from your phone...** imports a phone save at any time (also
while playing; it becomes a new slot, "Phone save 2", ...). Importing copies the phone's `_xxx_`
save files (~240 KB) into the slot, so each slot is a complete save of its own; the offline data
folder's own save files are never used directly. Each slot is a folder `saves/slotN` with
`slot.ini`; the game patch writes the player's name/rank to the slot whenever the game saves.

All of these screens (setup questions, messages, launcher, delete confirmation, progress) are drawn
in the game window, in the program's own UI font (`assets/ui_font.ttf`, a subset of M PLUS 1p, SIL
Open Font License; `tools/scripts/make_ui_font.py`), so they work before the game's APK is known.
Only the file / folder pickers are the system's.

**Development checkout** (no game files next to the exe, but `work/apk2/xapk` and
`com.dena.a12021245/files` up the tree): settings `runtime/settings.ini`, slots in `runtime/save/`
(the old `continue` and `newgame` profile folders became the slots "Phone save" and "New game";
"Phone save" still reads the save in the data folder, copy-on-write).
```powershell
build-win\m72host.exe                      # the save in use (first start: import / new game)
build-win\m72host.exe --slot slot3         # play another slot in this run only
build-win\m72host.exe --launcher           # launcher screen: new save / select / delete a save
build-win\m72host.exe --profile sweep --fresh-save --background   # throwaway test save, no slot
build-win\m72host.exe --new-game           # the old "newgame" folder, no slot
```
The game is framed in a landscape window (default 1920×1080) over a background artwork: the story
background `bg_e12` (a violet forest), read from the player's own data folder and dimmed
(`src/app/game_art.cpp`; black until the data folder is known), so the program ships no game art.
**Settings**: the ☰ button in the top-right corner (or F1) opens pages for Gameplay (Language and the
test modes below),
Graphics (window size presets 720p–4K, fullscreen, screen shape, fit vs native 1:1 game picture,
render resolution (default 3×), anti-aliasing (default 4× MSAA), frame rate (default 60;
30/120/display), background),
Sound (master volume, mute), Controls (controller cursor speed, key list), Saves (the save slots:
change slot, new save, delete; import save data) and Cheats; they are saved in `settings.ini`. F11 / Alt+Enter = fullscreen. "Native" shows the game
at its own size (960×1280 or 720×1280) with 1:1 pixels whenever the window is tall enough (e.g. the
2560×1440 preset).

**Gameplay > Hide settings menu button by default** (off by default; `hide_menu_button`; no
explanation in the menu, at the user's request): the ☰ button is drawn only while the mouse is in the
window's top-right area around it (`button_area` in `settings_menu.cpp`, checked in `tick`); a click
on its spot opens the menu even while it is hidden, and F1 always works. Launcher scripts can place
the mouse for tests: `mouse:X:Y` (window pixels, `-1:-1` = outside; `window::set_test_mouse`).

**Gameplay > Language** (`language = english|japanese|auto`, default auto; `--language ...` for one
run): English or 日本語 for the program's own screens: the Settings menu, the first-start setup and
launcher screens, the file checks' messages and the "saving failed" message. The game itself is
always Japanese. `auto` follows the system's display language (Windows: `GetUserDefaultUILanguage`;
Linux: `LANGUAGE` / `LC_ALL` / `LC_MESSAGES` / `LANG`); picking one in the menu writes it to
settings.ini and changes every open screen at once. The texts are written in English in the code and
looked up in the table in `src/app/lang.cpp` (`tr`, `trf` with `{0}` places); the game patch's
answers to the Cheats page stay English and are matched against the table's `{0}` patterns
(`tr_message`). The program's own slot names ("Save 3", "Phone save") are translated when shown
(`app::slots::shown_label`), never in `slot.ini`. Kanji in the table must be in the UI font: run
`tools/scripts/make_ui_font.py tools/fonts_mplus1p/MPLUS1p-Bold.ttf` after adding new ones (it
collects every kanji in `src/`).

**Graphics > Screen shape** (`screen = tablet|phone|widescreen`, applies at the next start;
`--screen ...` for one run, `--widescreen on|off` = widescreen / tablet; an old `widescreen = yes`
line still reads as widescreen):
- **Tablet** (default): a 3:4 screen, 960×1280 design space (`app::Screen`, `setup_screen` in
  `android_app.cpp`). The game has its own layout for it (it ran on iPads): menus and backgrounds as
  wide as the screen (`uiutl.calcFitOffsetX`), story scenes show more of the panorama. Render
  resolution keeps the portrait pixel count at the chosen scale (2494×3326 at 3×).
- **Phone**: the original portrait 720×1280.
- **Widescreen** (a beta; the Settings menu says so): below.

**Test modes** (both on by default):
- **Gameplay > No Random Gacha** (the Gameplay page shows only the choices; the details are here and
  in the package README): the Summon screen's two banners become one banner whose 10-pull is
  free: one per completed main-story area (the numbered places on the quest map, 130 in all, 8–12
  per chapter; done = the clear flag of the area's last normal quest, which also opens the next
  area) or event (105 re-run events; the story end quests cleared), counted from the save, so an
  imported save gets its pulls at once ("あと N 回" on the button). Each 10-pull gives 3 summonable
  Megido the player doesn't own and 7 summonable orbs they don't own (200 summonable Megido, so all
  of them by about area 67; after that random Megido / orbs at the normal rates). The tutorial's
  starter summon and the ticket summons are unchanged. "Normal summons" restores the game's banners.
- **Gameplay > No Overleveling Bosses (Hard Mode)** (off by default): in every quest with a recommended
  level (推奨Lv in the quest popup, `gk_quest_info.recommended_level`), units above it fight at that
  level, with evolution capped at the stage that level needs (Lv 50 → the stage whose cap is 50);
  orbs and 霊宝 stay, units below it are unchanged. Like the game's own level-limit quests, only the
  battle's copy of each unit changes. Quest, dungeon, tower, raid and interstellar battles; not
  colosseum, replays or mock battles.
- **Gameplay > Event order** (Original by default; `event_order = story|original`): "Story order"
  lists the permanent events (base camp > 常設イベント, and the 東方編 tab) in the main story's
  timeline instead of release order, and each one opens once the main-story chapter it comes after
  is cleared. Order and chapters come from a community timeline spreadsheet (its 常設EV時系列 tab,
  100 events; names matched through its 実装＆開催順 tab): a chapter column opens when that chapter
  is cleared (6章1節 at 52-4); 2章途中 at 13-4, where the game's own hint for プルフラス points (5 of
  chapter 2's 8 areas), so 1章途中 at 5-4; the anniversary / Megido Day events after 10章 or 11章 as
  that sheet lists each; 東方編 after 6章; ソロモン王との出会い①–④ with the 3章 events (the sheet has
  them before 6章 with some later topics; moved at the user's request); ソロモン王に花束を and the
  不確定 (timeline uncertain) column after 12章. The lock is a lock=1 row in the game's own unlock list
  (`gk_special_event_memorial_unlock_info`), so a locked event is greyed out, tapping it says
  「…」は、メインクエスト 5章をクリアすると開放されます。, and "where to get this item" lists leave its
  quests disabled; the game's own locks (逃走編 after 悪夢編, each 東方編 part after the previous one)
  still apply. Events the save has already started stay open. The two events without a story
  (メギトレ 鉄壁編, 緊急討伐イベント) stay open after the others; the April Fools tab is unchanged.
  Applies the next time the event list opens (game patch section 13).
- **Gameplay > No Gacha Popups** (off by default; `no_gacha_popups`): the red "check this" badges
  on buttons (footer 強化 / ショップ, presents, missions, base camp, summon tabs, options, codex rows:
  every menu part named `*badge*` / `*bdge*`) stay hidden, and the first-time tutorial popups
  (`FieldUI_Leading`: "… が開放されました！", how-to slides, the guide characters' explanations, the
  review request) close at once as if read to the end, so the game marks them seen and carries on as
  after the last tap; ones with a choice (今すぐ向かう / あとで挑戦) take the second answer. The opening
  tutorial's forced steps (pointing marker) stay, and Options > チュートリアル still replays them all
  (`gk_tutorial_replay_text_data`). Badges already on screen go when the screen next refreshes them
  (game patch section 16).
- **Graphics > Screen shape > Widescreen** (a beta, off by default; applies at the next start;
  `--screen widescreen` for one run): the game fills the whole window. The game gets a landscape
  screen of the window's shape (render resolution: the same pixel count as the portrait one at the
  chosen scale, e.g. 3840×2160 at 3× in 16:9, or the window's size with Match; host design space
  1280 high, as wide as the window's shape). The game has its own layout for screens wider than tall
  (`uiutl.isFakeLandscape`, a landscape tablet): menus in a 3:4 column in the middle (the Tablet
  shape's width, text not stretched), 3D cameras and the UI camera as wide as the screen, and two black
  sprites over everything outside the column (`sprite_ScreenOut_L/R`). The game patch (section 12)
  drops those sprites, so 3D scenes (home, quest map, dungeons, battles) show what is beside the
  column, and fills in the rest: story backgrounds (4:1 panoramas the story camera pans over) fade
  into black at their ends and bottom (the fade strips sit just in front of the background, behind
  the characters: blended sprites still write depth, so strips in front cut characters off); story
  characters stay hidden until the story camera reaches them (some of them would be in the Tablet
  shape's 3:4 view), then fade in; full-screen 2D menu backgrounds
  (joints named like `bg`, as tall as the screen; the title artwork) are shown whole, fading into
  black at their sides with black beyond; popup dark layers (`*black*` planes) cover the screen; the
  wish list drawer sits at the screen's right edge. The fades are stacks of black sprites (the game
  has no gradient texture). The ☰ button is drawn over the game's top-right corner. The bottom
  bands (the footer `DB_UI/button` `downframe`, and the quest maps' area panel `DB_F_OBJ/symbol`
  `symbol_adjust_base`) end just outside the column, curling up to a straight side. The renderer
  carries them on (`egl_gles.cpp`, "the bottom bands carried on past the column"): the patch sends
  each band's top edge at |x| = 2 UI units, its fade and its end (`m72://widescreen-bands/...`,
  whenever they change); just before the game copies its UI target to the screen, beyond |x| = 2 on
  each side a curve starts on the band's edge with its slope, crests gently and lands below the
  screen's bottom; under it every pixel takes the band's colour at |x| = 2 at the same depth below
  the edge, from a copy of that frame's UI (rim, gradient, dimming and fades match; the panel's
  shoulder under the footer's). The band's own curled end above the curve is covered with what is
  just inside |x| = 2, mirrored and squeezed (seamless at the join, clear of the footer's buttons).
  Quest maps (the world map, raid maps, ...; any UI with a map figure in a 3D showcase) end inside
  the wider view; there the renderer puts a backdrop under the 3D scene (`egl_gles.cpp`, "a backdrop
  for what the 3D scene leaves empty"): the game draws its 3D scene into its own render target and
  copies it under the UI, so right after it clears that target (the first full-size target cleared
  with colour + depth in a frame) it gets a backdrop made from the previous frame's scene, and the
  game draws over it. Scenery covers it, see-through layers (clouds, which write depth) blend with
  it, empty space shows it. Beside the 3:4 column (where the maps are complete) the backdrop is the
  scenery in a band just inside the column's edge (a third of its width, so the player's figure in
  the middle is not repeated), mirrored outwards and stretched evenly at the same height: horizon,
  hills and fields carry on. Inside the column it is a blur (the scene halved to about 240, 60 and
  15 pixels wide, mixed); each backdrop comes from a frame that had one, so colour spreads into
  large empty areas there within a few frames. The game patch
  switches it per scene (`m72://widescreen-fill/1|0` through `openURL`; reset at each scene).
  Known gaps: other 3D scenes (battles, dungeons) get no backdrop, other UI parked just outside
  the column may show, the loading screen and the DeNA logo stay column-wide.
- **Cheats > Infinite ST**: stamina is never spent (the gauge stays full).
- **Cheats > ソピア shop: Free** (off by default; `free_sopia_shop`): the ソピア交換所 (shop tab
  `market_shelf_ougi`: 51 items, all unlimited, all paid in ソピア = item 13) takes no ソピア. Prices
  stay on show, because the shop treats an unlimited item priced 0 as sold out; instead the shop
  screen reads the ソピア balance as at least 99999 (so anything can be bought, in any amount the
  quantity picker allows) and the payment is skipped: `UserData.addItem_uniqueID` with
  `change_by='spend_sopia'`, which only this shop uses, single and まとめ買い purchases alike. The
  save's real ソピア never changes. Applies within about a second (game patch section 15).
- **Cheats > Max all unit levels / Max a unit's level...** (while playing): highest evolution (★6,
  limit break 4) and Lv 80, through the game's own evolve / exp functions. Both are switches, kept
  with the save (`m72_max_levels.txt` in the save area, written by the game patch): "Max all unit
  levels | Normal" covers every unit, also the ones that join while it is on; "Max a unit's level..."
  opens a dialog over the window with the player's Megido, 16 cards a page (name, Lv / cap, or "ON
  (was Lv n)"): flip with Prev / Next, the mouse wheel or Left / Right; a click on a card switches
  that unit's max on, another click off; Esc, × or a click outside closes it. A unit is maxed while
  either switch is on for it. Before a unit is raised, what it had is written to that file (exp,
  evolution stage, evolution materials given, limit-break items, its library entry), and it gets
  exactly that back when no switch is on for it any more (exp earned meanwhile is not kept: a maxed
  unit earns none). Turning a switch on asks first ("Are you sure? This will break the game's
  intended flow and balance significantly."; Yes / Cancel, Esc = Cancel): every time for Max all
  unit levels, once per opening of the dialog for single units. Turning one off does not ask. While
  a unit is maxed by a switch, the evolution missions count it with the evolution it really has
  (their counters only go up). Not undone: anything the player does with a maxed unit (quests
  cleared, character stories opened). Not during battles (the command waits until the battle ends).
- **Cheats > Unlock Story Viewer** (off by default; `story_mode`; was "Enable Story Mode (Skips
  Gameplay)"): "Unlocks the entire story for reading via the in-game story reader."
  The offline build's "story open" campaign unlocks all 12 main chapters in the quest map's own
  ストーリーを読む list ("開放中！" badge on the button); scenes play in the normal story player and
  return to the quest map. Nothing else changes: the game plays as usual and nothing is written to
  the save. With Story Mode off that campaign is switched off
  (`database.GK_STORY_OPEN_CAMPAIGN_CHAPTER` returns nothing), so the list has only the story the
  player has reached, as in the original game outside the campaign. Switched while the main quest map
  is open, the list and the badge follow at once.
  Story Mode used to put the save in the game's story-only mode (`common_def.isOfflineOnly`, the hub
  `scene_basecamp_offline_only` for players without an online account snapshot). That trapped the
  player in the hub, and the hub's scenes open a text-log-only reader that closes at once in this
  port. A full save sent to the hub (its back-button history) now goes to its normal home instead.

The menu talks to the game patch through small files in the slot's save area (`m72_options.txt`,
`m72_command.txt` / `m72_result.txt`, `m72_units.txt`, `m72_free_pulls.txt`; `src/app/game_bridge.*`).

Controls: mouse = touch, right click / Esc / Backspace = Back. Controller: left stick / D-pad move a
cursor, A = tap (hold to drag), B = Back, right stick = swipe.
Text boxes (e.g. the player name): type normally (IME works), Enter or click outside = OK, Esc =
cancel, Ctrl+V = paste. Movies: the SKIP button, Esc, Enter, Space or controller B/Start skip.
Log: `m72host.log` next to `settings.ini`. On Windows m72host is a windowed program (no console
window); started from a terminal it prints its log there too.

## Layout
| Path | Purpose |
|---|---|
| `src/core/guest_memory.*` | 64 GiB reserved guest arena (dynarmic fastmem layout), page commit tracking, heap (16 GiB of address space, committed as used) / mmap allocators |
| `src/core/elf_loader.*` | AArch64 ELF loader + relocations (RELATIVE/ABS64/GLOB_DAT/JUMP_SLOT) |
| `src/core/cpu.*` | dynarmic A64 wrapper; per-host-thread CPU stack for nested host→guest calls; exclusive monitor; faults |
| `src/core/hle.*` | HLE registry (`HLE_FN`), AAPCS64 argument access, varargs/va_list, printf engine |
| `src/core/runtime.*` | thunk table (`SVC #n; RET` per import), SVC dispatch, library loading/binding, symbolization |
| `src/hle/libc_*.cpp` | bionic libc: memory, strings, ctype, wide chars, printf, process, log, locale, time, math, dl* |
| `src/hle/pthread.cpp` | pthreads on real host threads: mutex/cond/rwlock/sem/keys/once/create/join |
| `src/hle/jni.*` | JavaVM/JNIEnv (241 thunked slots), object model, `Call*Method` family, Java method table |
| `src/hle/syscall.cpp` | raw `svc #0` Linux syscalls (used by the anti-tamper code), synthesized `/proc` |
| `src/hle/vfs.*`, `libc_stdio.cpp` | Android path mapping, read-only originals + copy-on-write save folder, fd table, pipes, stdio, scanf |
| `src/hle/apk.*` | zip reader (exact asset offsets, miniz inflate), signing-certificate extraction |
| `src/hle/android_ndk.*` | ALooper, AInputQueue + input injection, AAssetManager, AConfiguration, sensors, AndroidBitmap |
| `src/hle/egl_gles.*` | EGL + GLES passthrough to the host context (virtual default framebuffer, ETC1→ETC2, client arrays, OES VAOs); presents the frame: background, game picture (fit or 1:1), gold frame, overlay layers |
| `src/hle/opensl.cpp`, `audio.h` | OpenSL ES on SDL3 audio: buffer-queue players → SDL audio streams mixed on one device, callbacks from a host audio thread, volume (mB), playback rate, master volume |
| `src/hle/java_android.*` | Java methods: MyNativeActivity, Storage, Context, PackageManager, Build, Text2Bitmap2 (stb_truetype) |
| `src/app/android_app.*` | ANativeActivity + lifecycle on the main thread, frame/stop supervision, scripted taps |
| `src/app/game_bridge.*` | the Settings menu's link to the game patch: test-mode options, Cheats commands and their answers, the unit list (files in the slot's save area) |
| `src/app/game_files.*` | finding/checking the player's game (XAPK / APKS / APKM, merged or split APKs, by content) and data folder; unpacking a bundle's APKs to the cache |
| `src/app/game_art.*` | the window background from the player's game files: MDB1 archive entry, doboz, PVR/ETC1 decode, the two upside-down strips of `bg_e12` joined into its 1355×512 panorama |
| `src/app/save_slots.*` | save slots: folders + `slot.ini`, the save in use (`current.txt`), player name/rank from the game, migration of the old profiles, delete (Recycle Bin) |
| `src/ui/launcher.*` | the program's own screens before the game starts (`gles::present_host`): first-start questions and messages (`ask`), progress, and the launcher shown with `--launcher` (start new save / select existing save / delete) |
| `src/app/game_patches.*`, `patches/m72_patches.py` | game patches run inside the game's own Python (see below) |
| `patches/debug/*.py` | debug helpers for `--py` (scene/state tracer, jump to an opening step) |
| `src/platform/window_sdl.cpp` | SDL3 window, GLES context, letterbox, mouse/keyboard/controller input, text input/IME |
| `src/ui/edit_box.*` | the game's text box (Android EditBoxActivity): host-drawn with the game font, keyboard/IME input |
| `src/ui/settings_menu.*`, `src/app/settings.*` | the ☰ Settings menu (window pixels, drawn with the game font) and settings.ini |
| `assets/icon.png`, `icon.ico`, `src/platform/win32/m72host.rc.in` | app icon (window title bar via SDL; exe icon + version info "メギド７２" via the Windows resource; `tools/scripts/make_icon.py` builds the .ico) |
| `src/media/movie.*` | movies (Android MoviePlayer): FFmpeg decode, SDL audio, frames drawn over the game, holds the game thread like Android's pause |
| `third_party/{miniz,stb}` | miniz 3.1.2 (MIT), stb_truetype @ 6b5799b (public domain/MIT) |
| `src/platform/{win32,posix}` | the only OS-specific code: address-space reserve/commit, exe dir, user data dir, Recycle Bin / Trash, console attach, thread names; `m72host.manifest` (themed dialogs, UTF-8 code page) |
| `third_party/dynarmic` | azahar-emu/dynarmic @ `a466015` (+ bundled externals) |
| `cmake/compat/m72_compat_std.h` | force-included std headers for third-party code on new toolchains |

## Design notes
* **Guest pointers:** guest address `g` is host address `mem.base() + g`; HLE code uses `mem.ptr<T>(g)`.
* **Imports:** each imported function gets an 8-byte thunk `SVC #n; RET`. `SVC #0` is reserved for real
  Linux syscalls (x8 = number), `#1` returns to the host, `#2` ends a guest thread.
* **Nested calls:** a dynarmic `Jit` cannot be re-entered while running, so `guest_call()` from inside an
  HLE function (e.g. `pthread_once`, `qsort` comparators) uses the next CPU in the thread's CPU stack.
* **Threads:** every guest thread is a real host thread with its own JIT, TLS block (`TPIDR_EL0`, errno at
  +0x800, stack guard at +0x28) and stack in the guest mmap arena.

## Phase 2 milestone (2026-11-27)
`m72host --fresh-save --taps 400:360:900` boots natively to the **home screen with the user's save**:
* static constructors + `JNI_OnLoad`: 0.2 s; Android lifecycle delivered on the main thread
* title screen after ~5 s (save files decrypted, title text rendered with the game's `TT_Skip-E.ttf`)
* scripted tap at frame 400 → anti-tamper checks pass → home screen at ~25 s, steady at
  **93 draws/frame, 108 shaders** (same signature as the explorer), ~21 fps (game's own limiter)
* zero unimplemented calls; original data folder untouched (writes land in `runtime/save/`)
* Python explorer needed ~13 minutes for the same path.

Inputs are read straight from the user's files: native libs from `config.arm64_v8a.apk`, assets from
the base APK + `gk_asset_pack.apk` (exact offsets, like Android), data from the user's `files/` folder.

## Status — Phase 3 reached on Windows
* Real window: SDL3 + GLES 3.x (WGL ES profile). The game's default framebuffer is a 720×1280 FBO
  blitted letterboxed to the resizable window; the window framebuffer is linear (non-sRGB) so colours
  match the device. Title ~29 fps, quest map and battles render.
* Input: mouse → touch, Back keys, controller virtual cursor.
* `--new-game` profile hides the imported save keys (`_xxx_*`, incl. the offline-start snapshot) so
  the game starts fresh; the imported save stays untouched in its own profile.

### Game patches (`patches/m72_patches.py`)
The engine starts a new Python 2.7 interpreter for every scene (`Py_Finalize` + `Py_InitializeEx`).
libgk calls `Py_InitializeEx` through its own PLT, so `game_patches.cpp` points that slot
(`GuestLib::redirect_plt`) at a host hook that starts the interpreter and then runs the patch script
with `PyRun_SimpleString` — same thread, before any game script. The script wraps game functions in
memory (via an `__import__` hook); no game file is changed.
* **Preamble skipped:** end-of-service/refund notice, offline terms dialog (answered "agree"), the
  "play with headphones" card (the opening narration after it is kept).
* **Fresh starts get the full game.** The offline build only gives the full game to players carrying
  an account snapshot (`os_data`) from the online service; anyone else becomes an "offline-only"
  start: the opening skips the demo battle (quest 1000, the first ~30 s of cinematics) plus battles
  1001–1005 and the first summon, and ends in a story-reader hub without a quest map. The in-game
  story viewer starts after that point, so those parts were unreachable. Fresh starts are no longer
  flagged offline-only: they play the original opening (with its "skip the tutorial?" choice) and
  continue to the quest map. Existing saves are not changed.
* **Battles start on Manual.** The game remembers Manual / Auto / Full Auto per kind of quest
  (`tmp_temp_battle_data`: `bAutoMode` = main story, `bAutoMode_sub`, …). At the end of the opening
  it presets the main story to Full Auto (`UserData.initialize_first_start_end`), and the demo battle
  (quest 1000, always Full Auto through `gk_quest_monster.full_auto_flag`) stores its mode for the
  main story when it ends, also when replayed from the library. Neither changes the stored mode any
  more, so a new save starts on Manual. Saves that already store Full Auto keep it until the player
  taps the Auto button.
* **全員強化 (power up everyone)** in the 強化 list (footer 強化 → メギド tab, between the sort button
  and 匣強化): gives every Megido the evolution materials it can take right now, one unit after
  another in the list's order (sort and filter as set, then any units the filter hides). Same test
  as the unit's power-up screen (`getPresentState` = gift): only materials the player owns (nothing
  is crafted; when stock runs out, the units listed first got it), only when the unit's level is high
  enough, and a ★6 unit's limit-break materials only once its power-up screen offers them. A dialog
  first says how many materials go to how many Megido, then what was given; the list, the footer
  badge and a unit's power-up screen underneath are refreshed and the save is written. Evolving stays
  manual. The button is a second copy of the list's header layout (`DB_UI/charaPutop2`) showing only
  its top-right button, moved and scaled into the gap; hidden on the オーブ / 霊宝 tabs, in 匣強化
  mode and during the power-up tutorial.
* **Event prologues stay readable** (section 14). An event part's opening scene
  (`gk_special_event_quest_map.first_field_episode_id`, the プロローグ) plays once, right after
  "start this event?". The event's story list (event map → ストーリーを読む) files it first under
  that part's first 話 (`gk_story`), but lets it be read only once the part's first quest is cleared
  (its `unlock_flag`), and the 話 entry itself stays locked until then, so right after the opening
  every entry was ????. It now opens, with its 話 entry, as soon as it has been played (the event's
  `progress` for that part is past the prompt: 2 for part 1, 12 for part 2); the 話's other scenes
  keep their own rules. Wraps `SpecialEvent002QuestField.getEpisodeList` (the list is built once per
  visit and cached).

### Gameplay sweep (testing)
`patches/debug/sweep.py` visits destinations one by one from inside the game (scene changes, then
optional taps), screenshots each and logs Python errors (the game's own crash reports are logged as
`game error report`). Use a throwaway profile and a background window:
```powershell
build-win\m72host.exe --background --profile sweep --fresh-save --py patches/debug/sweep.py
build-win\m72host.exe --background --profile sweep --fresh-save --py patches/debug/sweep_plan_ui.py --py patches/debug/sweep.py
```
Debug URLs for scripts (through the game's `openURL`): `m72://shot/NAME` saves `shots/NAME.png`,
`m72://tap/X/Y` taps at design coordinates. `tools/scripts/jni_coverage.py` lists Java methods the
native code can call that the runtime does not implement.

Sweep results (2026-11-27, on the imported save at quest 1-3): every scene the game reaches by
scene change loads and renders (base camp, quest categories 1–6, system menu, character list,
colosseum, tour, story reader, episodes); system-menu pages (terms list, options, profile,
costume) and the quest map's upgrade/party screens work. Missing: **web views** (help, terms pages,
character cards, event help - HTML from the asset pack's `html_*.zip`). Not reachable on that save
(tutorial/progress locks): summon, shop, regular quest battles, events.

Debugging: `--py FILE` runs an extra script right after the patches, e.g.
`--py patches/debug/trace_scenes.py` logs which scene line the game waits on (and its state
variables) plus failing `network.*` calls; `patches/debug/jump_first_start.py` jumps a new game's
opening to a given step.

### Text box and movies
* **Text box** (`MyNativeActivity.ShowEditBox/IsOpenEditBox/GetEditBoxText`): on the phone a separate
  EditText screen with the soft keyboard. Here the box is drawn at the position/size the game asks
  for, with the game's font, fed by SDL text input (IME composition shown underlined).
* **Movies** (`MoviePlayer.SetMovie/SetVolume/Play`): on the phone `Play()` starts a separate video
  screen and the game simply stays paused until it closes (the engine's own `IsPlaying()` is
  hard-wired to false). Here `Play()` decodes with FFmpeg on a worker thread, plays the sound through
  SDL, draws frames over the game (A/V synced to the audio clock) and returns when the movie ends or
  is skipped — on the game's GL thread it presents frames itself. The opening movie comes straight
  from the APK (`assets/movie_opening.mp4`, H.264 540×960 + AAC).
* Not yet: movie subtitles (`.srt`, unused by the opening), WebView.

### Render resolution and frame rate
* **Render resolution**: the runtime tells the game its screen is larger than 720×1280 and the engine
  scales its own UI (DisplayInfo: screen / design size) and asks for text bitmaps at the matching
  pixel size (e.g. 72 px instead of 24 px at 3×). Default **3×** (2160×3840, supersampling); 1×–2×,
  or **Match** (draws at the picture's on-screen size, shown 1:1). Shrinking to the window uses an
  area-filter shader (16 bilinear taps per window pixel) so the extra detail is kept and text stays
  crisp. Applies at start. Host-side coordinates (touch, overlays, the text box) stay in the
  720×1280 design space.
* **Anti-aliasing (MSAA)**: the game renders its 3D scenes into its own framebuffer (colour texture
  + depth) and composites them onto the screen. Like `EXT_multisampled_render_to_texture`, every
  game framebuffer with a depth attachment (and the screen) gets a multisampled twin while bound,
  resolved into the game's texture when the game switches away / before each present. Off, 2×,
  **4×** (default), 8× (clamped to the GPU); changes apply live.
* **Frame rate**: the game asks for 30 fps (measured time step). libgk's `SetTargetFPS`/`SetFPS` are
  hooked through its PLT (`app/frame_rate.cpp`) so the choice wins: 30 (original), **60** (default),
  120, or the display's refresh rate (vsync). Game time stays measured, so speed is right even when
  a frame is late. ≤60: the engine's own limiter (now with precise sleeps); 120: the runtime paces
  frames itself. Measured: quest map 120 fps, demo battle 113–119 fps at 120.
* **Big text boxes** (`app/text_cap.cpp`): every text box is an `MVGL::Draw::TextRenderer2` sized in
  render-resolution pixels, with up to three pixel buffers (up to 12 bytes a pixel) in the guest heap
  plus a texture, so at 3× it costs 9 times the phone's memory. The end credits (~26 columns of up
  to 3599×6059 px) asked for ~3.4 GB and ran the old 2 GiB heap out. Its `FinishInitialize` (vtable
  slot) is hooked: a box over 4 megapixels gets its size, font size, line pitch, offsets and letter
  spacing scaled down together before its buffers are made, so the layout is unchanged and the
  texture is stretched over the same spot (a little softer). Ordinary UI text is far below the
  limit. Credits at 3× now peak at ~1.4 GB of heap. The heap itself has 16 GiB of address space.

### Sound (OpenSL ES)
The game decodes its Ogg files itself and plays PCM through OpenSL ES buffer queues: one player per
sound effect (22.05 kHz mono, single buffer, completion callback, volume + playback rate) and
3-buffer streams for BGM and voices (44.1 kHz). Each player becomes an SDL audio stream bound to one
output device (SDL mixes and resamples); a host "OpenSL callbacks" thread retires buffers as the
device consumes them and runs the game's callbacks, as Android's audio thread does. Without an audio
device the same bookkeeping runs on a clock (silent but identical behaviour).
Debug: `M72_SL_TRACE=1` logs players; `M72_AUDIO_DUMP=file.raw` records the final mix (float32
stereo at the device rate); `--py patches/debug/trace_sound.py` logs the game's music/SE requests.

## Options
`--stage init|boot`, `--headless`, `--frames N`, `--seconds S`, `--taps F:X:Y,...` (screen is
720×1280 portrait), `--screenshot F:FILE`, `--type F:TEXT` (type into an open text box;
`<enter>`/`<esc>`), `--click F:X:Y` (window-pixel click for the window UI), `--window WxH|fullscreen`,
`--scale fit|native`, `--profile NAME`, `--background`, `--click F:X:Y`, `--fps 30|60|120|display`, `--render-scale match|1|1.5|2|3`, `--msaa 0|2|4|8`, `--new-game`, `--fresh-save` (wipe the profile's save
folder), `--py FILE`, `--trace-imports`, `--log FILE`, `--root DIR`, `--game FILE` (the XAPK / APKS /
APKM, a merged APK, a split APK or their folder; repeat it to give split APKs one by one), `--data DIR` (the game data folder), `--slot ID` (play that slot in this run), `--launcher` (show the save launcher first),
`--launcher-script "wait:N;tap:X:Y;key:back;key:enter;menu;click:PX:PY;shot:FILE"` (drive the
launcher, setup screens and Settings menu in tests).
