Megido 72 for PC  (メギド７２)  - version @VERSION@ (Windows, 64-bit)
=====================================================================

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


STARTING
--------
1. Unzip this folder anywhere you can write to (e.g. your Documents or a game drive).
2. Optional: put the APK / XAPK and the offline data folder ("files", or the whole
   com.dena.a12021245 folder) inside this folder, up to two subfolders deep. They are then found
   automatically.
3. Start Megido72.exe. Windows may warn that the program is from an unknown publisher (it is not
   signed): choose "More info" -> "Run anyway".
4. On the first start it asks for anything it did not find:
   - "Please select the location of the APK."  -> choose your XAPK / APK
   - "Please select the location of the offline data."  -> choose the files folder
   - "Optionally, you can import save data from your phone."  -> choose the files folder from
     your phone to continue your phone's save, or Skip to start a new game.
   The first start unpacks the XAPK once (about 950 MB, a few seconds).
5. Later starts show the launcher: Start new save / Select existing save.


CONTROLS
--------
Mouse: left click = tap (hold to drag), right click / Esc / Backspace = Back.
Controller: left stick / D-pad = cursor, A = tap, B = Back, right stick = swipe.
F1 or the menu button (top right) = Settings.   F11 or Alt+Enter = fullscreen.


SETTINGS (F1)
-------------
Gameplay:  No Random Gacha (on by default): one summon banner with a free 10-pull for every
           completed chapter or event (3 Megido you don't have + 7 orbs you don't have).
           "Normal summons" brings back the game's own banners.
           No Overleveling Bosses (Hard Mode, off by default): units above a quest's recommended
           level (推奨Lv) fight at that level, with their evolution capped to match.
Graphics:  window size, fullscreen, render resolution (default 3x), anti-aliasing (default 4x),
           frame rate (default 60), background.
Sound:     master volume (the game's own BGM / voice levels are in its Options menu).
Saves:     import save data from your phone at any time (it becomes a new save slot).
Cheats:    Infinite ST (on by default), max all unit levels, max a unit's level.


WHERE THINGS ARE SAVED
----------------------
Everything stays in this folder: settings.ini, saves\ (one folder per save slot), cache\ (the
unpacked APKs) and m72host.log. If the folder is read-only, they go to %APPDATA%\Megido72.
To choose different game files, delete the game_package / game_data lines in settings.ini.
Deleting a save in the launcher moves it to the Recycle Bin.


IF SOMETHING GOES WRONG
-----------------------
m72host.log (in this folder) records what happened; include it if you report a problem.
The program needs a graphics card with OpenGL ES 3.0 support through its Windows driver (any
recent NVIDIA / AMD / Intel GPU).


LICENSES
--------
This program includes third-party software (SDL, FFmpeg, dynarmic and others) and the M PLUS 1p
font; see the LICENSES folder. FFmpeg is included as separate DLLs under the LGPL.
