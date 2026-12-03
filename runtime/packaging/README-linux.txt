Megido 72 for PC  (メギド７２)  - version @VERSION@ (Linux, 64-bit)
=================================================================

An unofficial way to play the offline version (2.0.1) of Megido 72 on a PC. This download contains
only the PC program. It does NOT contain the game: you need your own copy, from your own phone or
your own download, and nothing in it is ever changed.

Not made by or affiliated with DeNA or Media.Vision.


WHAT YOU NEED
-------------
1. The APK: Megido 72 version 2.0.1 (the offline version). Any of these works:
   - the XAPK file (or an APKS / APKM bundle), or
   - one merged APK, or
   - the three split APK files: the main APK (com.dena.a12021245.apk / base.apk),
     config.arm64_v8a.apk and gk_asset_pack.apk. The main APK alone is not enough; if you only
     choose it, the program asks for the other two. From a phone with the game installed:
     adb shell pm path com.dena.a12021245   (lists the three files),  then  adb pull  each one.
2. The offline data: the folder  Android/data/com.dena.a12021245/files  copied from your phone
   (about 6 GB). It also holds your phone's save, which you can import.

The computer needs:
- a 64-bit x86 Linux (x86-64) with glibc 2.35 or newer: Ubuntu 22.04 or newer, Debian 12 or
  newer, Fedora 36 or newer, Linux Mint 21 or newer, Arch, and others from 2022 on.
- a graphics driver with OpenGL ES 3.0: Mesa (AMD, Intel) or the NVIDIA driver.
- an X11 or Wayland desktop. Sound through PipeWire, PulseAudio or ALSA.
Everything else the program needs is in this folder (FFmpeg for the movies is in lib/).


STARTING
--------
1. Extract this archive anywhere you can write to, e.g.
       tar xf Megido72-PC-@VERSION@-linux-x64.tar.gz
2. Optional: put the APK / XAPK and the offline data folder ("files", or the whole
   com.dena.a12021245 folder) inside the Megido72-PC-@VERSION@-linux-x64 folder, up to two
   subfolders deep. They are then found automatically.
3. Start Megido72: double-click it in your file manager, or in a terminal
       cd Megido72-PC-@VERSION@-linux-x64
       ./Megido72
4. On the first start it asks for anything it did not find:
   - "Please select the location of the APK."  -> choose your XAPK / APK
   - "Please select the location of the offline data."  -> choose the files folder
   - "Optionally, you can import save data from your phone."  -> choose the files folder from
     your phone to continue your phone's save, or Skip to start a new game.
   The first start unpacks the XAPK once (about 950 MB, a few seconds).
   Choosing files uses your desktop's file chooser (xdg-desktop-portal, or zenity). If your
   system has neither, put the files (or links to them) in the program's folder as in step 2:
       ln -s /path/to/megido-72-2-0-1.xapk /path/to/files .
5. Later starts go straight into your save. To start another save or change between saves, use
   Settings (F1) > Saves in the game.


CONTROLS
--------
Mouse: left click = tap (hold to drag), right click / Esc / Backspace = Back.
Controller: left stick / D-pad = cursor, A = tap, B = Back, right stick = swipe.
F1 or the menu button (top right) = Settings.   F11 or Alt+Enter = fullscreen.


SETTINGS (F1)
-------------
Gameplay:  Language: English or 日本語 (Japanese) for this program's own screens (the Settings
           menu, first start, messages); the game itself is always Japanese. At first it follows
           the system's language.
           No Random Gacha (on by default): one summon banner with a free 10-pull for every
           completed quest map area (130 in the main story) or event (3 Megido you don't have +
           7 orbs you don't have).
           "Normal summons" brings back the game's own banners.
           No Overleveling Bosses (Hard Mode, off by default): units above a quest's recommended
           level (推奨Lv) fight at that level, with their evolution capped to match.
           Event order (Original by default): "Story order" lists the permanent events in the
           main story's timeline, and each one opens once you clear the main-story chapter it
           comes after. Events you have already started stay open.
           No Gacha Popups (off by default): no red "check this" badges on buttons and no
           first-time tutorial popups (Options > tutorials in the game still shows them).
           Hide settings menu button by default (off by default): the menu button (top right)
           only shows while the mouse is near it. F1 always opens the menu.
Graphics:  window size, fullscreen, screen shape, render resolution (default 3x), anti-aliasing
           (default 4x), frame rate (default 60), background.
           Screen shape (applies at the next start): Tablet (default; 3:4, the game's own tablet
           layout), Phone (the original 720x1280), or Widescreen (a beta feature NOT present in the
           original game: the game fills the whole window, with graphical glitches).
Sound:     master volume (the game's own BGM / voice levels are in its Options menu).
Saves:     your save slots: click another slot to change to it, "Start a new save..." for a new
           game in a new slot, or a slot's Delete button. Changing the save restarts the game into
           it, and the game keeps starting in that save from then on.
           Import save data from your phone at any time (it becomes a new save slot).
Cheats:    Infinite ST (on by default), max all unit levels, max a unit's level.
           ソピア shop: Free (off by default): buy anything in the ソピア交換所 without spending
           ソピア (prices are still shown; the shop shows 99999 ソピア while this is on).
           Unlock Story Viewer (off by default): unlocks the entire story for reading via the
           in-game story reader (the quest map's ストーリーを読む list has every main-story
           chapter); the game itself plays as usual and your save is not changed. While it is
           off, that list only has the story you have played.


IN THE GAME
-----------
強化 list (the 強化 button at the bottom of the screen), メギド tab: the 全員強化 button gives every
Megido the evolution materials it can take right now, one unit after another in the list's order.
Only materials you have are used (nothing is crafted), and only for units whose level is high
enough. It asks first, then says how many were given. Evolving is still up to you.

Events: an event's opening scene (プロローグ, played right after you start the event) can be
watched again from the event's ストーリーを読む list (first entry of 01話) as soon as you have seen
it. The game used to keep it locked until you cleared the event's first quest.


WHERE THINGS ARE SAVED
----------------------
Everything stays in this folder: settings.ini, saves/ (one folder per save slot), cache/ (the
unpacked APKs) and m72host.log. If the folder is read-only, they go to ~/.local/share/megido72
($XDG_DATA_HOME/megido72). To choose different game files, delete the game_package / game_data
lines in settings.ini. Deleting a save (Settings > Saves) moves it to the Trash.
If the save in use does not load, start "./Megido72 --launcher" to choose a save before the game
loads.


IF SOMETHING GOES WRONG
-----------------------
m72host.log (in this folder) records what happened; include it if you report a problem. Starting
./Megido72 from a terminal also shows it there.
- "no OpenGL ES context": install or update the graphics driver (Mesa: the mesa / libgl1-mesa-dri
  and libegl packages; NVIDIA: the proprietary driver).
- No window on a Wayland desktop: try  SDL_VIDEO_DRIVER=x11 ./Megido72  (or the other way round).
- Slow on a laptop with two GPUs: start it on the fast one, e.g.  prime-run ./Megido72  or
  DRI_PRIME=1 ./Megido72 .
- Lower Settings > Graphics > render resolution / anti-aliasing on slow integrated graphics.


LICENSES
--------
Megido 72 for PC is free software under the GNU General Public License v3.0
(LICENSES/Megido72-PC_GPL-3.0.txt). Its source code: https://github.com/Quof/Megido72-PC
This program includes third-party software (SDL, FFmpeg, dynarmic and others) and the M PLUS 1p
font; see the LICENSES folder. FFmpeg is included as separate shared libraries (lib/) under the
LGPL.
