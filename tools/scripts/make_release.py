# Builds the Windows release package from an optimized build (runtime/build-release):
#   release/Megido72-PC-<version>-windows-x64/   the portable folder
#   release/Megido72-PC-<version>-windows-x64.zip
# Contents: Megido72.exe (stripped m72host.exe), the FFmpeg DLLs, assets/, README.txt and LICENSES/.
# Never any game files, saves, settings or logs. Every file is scanned for this PC's paths / user name.
#   python make_release.py [build dir]
import glob
import io
import os
import re
import shutil
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RT = os.path.join(ROOT, "runtime")
BUILD = sys.argv[1] if len(sys.argv) > 1 else os.path.join(RT, "build-release")
TP = os.path.join(RT, "third_party")


def version():
    text = io.open(os.path.join(RT, "CMakeLists.txt"), encoding="utf-8").read()
    return re.search(r"project\(m72host VERSION ([0-9.]+)", text).group(1)


VER = version()
NAME = "Megido72-PC-%s-windows-x64" % VER
REL = os.path.join(ROOT, "release")
OUT = os.path.join(REL, NAME)

LICENSES = {   # file in LICENSES/ -> source
    "SDL.txt": os.path.join(TP, "SDL", "LICENSE.txt"),
    "SDL-hidapi.txt": os.path.join(TP, "SDL", "src", "hidapi", "LICENSE-bsd.txt"),
    "dynarmic.txt": os.path.join(TP, "dynarmic", "LICENSE.txt"),
    "fmt.txt": os.path.join(TP, "dynarmic", "externals", "fmt", "LICENSE"),
    "mcl.txt": os.path.join(TP, "dynarmic", "externals", "mcl", "LICENSE"),
    "robin-map.txt": os.path.join(TP, "dynarmic", "externals", "robin-map", "LICENSE"),
    "zydis.txt": os.path.join(TP, "dynarmic", "externals", "zydis", "LICENSE"),
    "zycore.txt": os.path.join(TP, "dynarmic", "externals", "zycore", "LICENSE"),
    "xbyak.txt": os.path.join(TP, "dynarmic", "externals", "xbyak", "COPYRIGHT"),
    "boost.txt": os.path.join(ROOT, "tools", "boost", "boost-1.92.0", "LICENSE_1_0.txt"),
    "miniz.txt": os.path.join(TP, "miniz", "LICENSE"),
    "M_PLUS_1p_OFL.txt": os.path.join(RT, "assets", "ui_font_OFL.txt"),
}


def stb_license():
    lines = io.open(os.path.join(TP, "stb", "stb_image.h"), encoding="utf-8", errors="replace").read().splitlines()
    start = next(i for i, l in enumerate(lines) if "This software is available under 2 licenses" in l)
    return "stb (stb_image, stb_image_write, stb_truetype) by Sean Barrett and contributors\n\n" + \
        "\n".join(lines[start:]).replace("*/", "").rstrip() + "\n"


def main():
    exe = os.path.join(BUILD, "m72host.exe")
    if not os.path.isfile(exe):
        sys.exit("no %s: build the Release configuration first" % exe)
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)   # only ever this release folder
    os.makedirs(os.path.join(OUT, "assets"))
    os.makedirs(os.path.join(OUT, "LICENSES"))

    # the program, stripped of symbols
    target = os.path.join(OUT, "Megido72.exe")
    shutil.copy2(exe, target)
    strip = glob.glob(os.path.join(ROOT, "tools", "llvm-mingw-*", "bin", "llvm-strip.exe"))
    if strip:
        subprocess.check_call([strip[0], "--strip-all", target])
    dlls = sorted(glob.glob(os.path.join(BUILD, "*.dll")))
    for d in dlls:
        shutil.copy2(d, OUT)
    for a in ("background.jpg", "icon.png", "ui_font.ttf"):
        shutil.copy2(os.path.join(RT, "assets", a), os.path.join(OUT, "assets", a))

    readme = io.open(os.path.join(RT, "packaging", "README.txt"), encoding="utf-8").read().replace("@VERSION@", VER)
    io.open(os.path.join(OUT, "README.txt"), "w", encoding="utf-8-sig", newline="\r\n").write(readme)
    lic = os.path.join(OUT, "LICENSES")
    shutil.copy2(os.path.join(RT, "packaging", "THIRD_PARTY_NOTICES.txt"), lic)
    for name, src in LICENSES.items():
        shutil.copy2(src, os.path.join(lic, name))
    io.open(os.path.join(lic, "stb.txt"), "w", encoding="utf-8").write(stb_license())
    ff = glob.glob(os.path.join(ROOT, "tools", "ffmpeg", "ffmpeg-*-lgpl-shared*", "LICENSE.txt"))
    if not ff:
        sys.exit("FFmpeg LICENSE.txt not found")
    shutil.copy2(ff[0], os.path.join(lic, "FFmpeg.txt"))

    # nothing from this PC: the project path, the home folder, the user name as a path component (as a
    # bare word it also matches dictionary text, e.g. in FFmpeg's built-in Brotli dictionary)
    home = os.path.expanduser("~")
    user = os.path.basename(home)
    markers = {ROOT, ROOT.replace("\\", "/"), home, home.replace("\\", "/"), "Users\\" + user, "Users/" + user,
               "home/" + user}
    markers = [m for m in markers if len(m) >= 4]
    leaks = []
    for dirpath, _, files in os.walk(OUT):
        for f in files:
            path = os.path.join(dirpath, f)
            data = open(path, "rb").read()
            for m in markers:
                for enc in ("utf-8", "utf-16-le"):
                    if m.encode(enc) in data or m.lower().encode(enc) in data.lower():
                        leaks.append((os.path.relpath(path, OUT), enc))
    if leaks:
        for f, enc in sorted(set(leaks)):
            print("  contains a local path or the user name (%s): %s" % (enc, f))
        sys.exit("personal data found in the package: not zipped")

    zpath = OUT + ".zip"
    if os.path.exists(zpath):
        os.remove(zpath)
    with zipfile.ZipFile(zpath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for dirpath, _, files in os.walk(OUT):
            for f in sorted(files):
                full = os.path.join(dirpath, f)
                z.write(full, os.path.join(NAME, os.path.relpath(full, OUT)))
    total = sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fs in os.walk(OUT) for f in fs)
    print("folder: %s (%.1f MB)" % (OUT, total / 1e6))
    print("zip:    %s (%.1f MB)" % (zpath, os.path.getsize(zpath) / 1e6))
    print("exe:    %.1f MB, %d DLLs: %s" % (os.path.getsize(target) / 1e6, len(dlls), ", ".join(os.path.basename(d) for d in dlls)))


main()
