# Builds a release package from an optimized (Release) build:
#   Windows: a build folder with m72host.exe (runtime/build-release, the default)
#     release/Megido72-PC-<version>-windows-x64/ and its .zip:
#     Megido72.exe (stripped m72host.exe), the FFmpeg DLLs, assets/, README.txt and LICENSES/.
#   Linux: a build folder with the ELF m72host (built on Ubuntu 22.04, see runtime/README.md)
#     release/Megido72-PC-<version>-linux-x64/ and its .tar.gz:
#     Megido72 (stripped m72host), lib/ (the FFmpeg libraries), assets/, README.txt and LICENSES/.
# Never any game files, saves, settings or logs. Every file is scanned for this PC's paths / user name.
#   python make_release.py [build dir]
import glob
import io
import os
import re
import shutil
import subprocess
import sys
import tarfile
import textwrap
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
RT = os.path.join(ROOT, "runtime")
BUILD = sys.argv[1] if len(sys.argv) > 1 else os.path.join(RT, "build-release")
TP = os.path.join(RT, "third_party")
LINUX = not os.path.isfile(os.path.join(BUILD, "m72host.exe")) and os.path.isfile(os.path.join(BUILD, "m72host"))


def version():
    text = io.open(os.path.join(RT, "CMakeLists.txt"), encoding="utf-8").read()
    return re.search(r"project\(m72host VERSION ([0-9.]+)", text).group(1)


VER = version()
NAME = "Megido72-PC-%s-%s" % (VER, "linux-x64" if LINUX else "windows-x64")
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
    "Megido72-PC_GPL-3.0.txt": os.path.join(ROOT, "LICENSE"),   # this program itself
}


def stb_license():
    lines = io.open(os.path.join(TP, "stb", "stb_image.h"), encoding="utf-8", errors="replace").read().splitlines()
    start = next(i for i, l in enumerate(lines) if "This software is available under 2 licenses" in l)
    return "stb (stb_image, stb_image_write, stb_truetype) by Sean Barrett and contributors\n\n" + \
        "\n".join(lines[start:]).replace("*/", "").rstrip() + "\n"


def ffmpeg_note(files):
    """The notices' FFmpeg paragraph, naming the libraries this package has."""
    build = "linux64-lgpl-shared" if LINUX else "win64-lgpl-shared"
    kind = "libraries" if LINUX else "DLLs"
    text = ("FFmpeg is included unmodified as separate shared libraries (%s): the LGPL \"%s\" build of "
            "FFmpeg n8.1 by BtbN (https://github.com/BtbN/FFmpeg-Builds). Its source code is available from "
            "https://ffmpeg.org/download.html (release n8.1, https://git.ffmpeg.org/ffmpeg.git) and the build "
            "scripts from https://github.com/BtbN/FFmpeg-Builds. You may replace these %s with your own "
            "compatible build.") % (", ".join(files), build, kind)
    return textwrap.fill(text, 99, break_on_hyphens=False, break_long_words=False)


def strip(path):
    tool = glob.glob(os.path.join(ROOT, "tools", "llvm-mingw-*", "bin", "llvm-strip.exe"))   # handles ELF too
    if tool:
        subprocess.check_call([tool[0], "--strip-all", path])
    elif shutil.which("strip"):
        subprocess.check_call(["strip", "--strip-all", path])
    else:
        print("  (no strip tool found: %s keeps its symbols)" % os.path.basename(path))


def main():
    exe = os.path.join(BUILD, "m72host" if LINUX else "m72host.exe")
    if not os.path.isfile(exe):
        sys.exit("no %s: build the Release configuration first" % exe)
    if os.path.isdir(OUT):
        shutil.rmtree(OUT)   # only ever this release folder
    os.makedirs(os.path.join(OUT, "assets"))
    os.makedirs(os.path.join(OUT, "LICENSES"))

    # the program, stripped of symbols, and the FFmpeg libraries
    target = os.path.join(OUT, "Megido72" if LINUX else "Megido72.exe")
    shutil.copy2(exe, target)
    strip(target)
    if LINUX:
        libs = sorted(f for f in glob.glob(os.path.join(BUILD, "lib", "lib*.so.*")) if re.search(r"\.so\.\d+$", f))
        os.makedirs(os.path.join(OUT, "lib"))
        for f in libs:
            shutil.copy2(f, os.path.join(OUT, "lib"))
        lib_names = ["lib/" + os.path.basename(f) for f in libs]
    else:
        libs = sorted(glob.glob(os.path.join(BUILD, "*.dll")))
        for d in libs:
            shutil.copy2(d, OUT)
        lib_names = [os.path.basename(d) for d in libs]
    if len(libs) != 5:
        sys.exit("expected the 5 FFmpeg libraries in the build folder, found %d" % len(libs))
    for a in ("icon.png", "ui_font.ttf"):
        shutil.copy2(os.path.join(RT, "assets", a), os.path.join(OUT, "assets", a))

    # text files: Windows CRLF with a BOM (Notepad), Linux plain UTF-8
    def write_text(path, text):
        if LINUX:
            io.open(path, "w", encoding="utf-8", newline="\n").write(text)
        else:
            io.open(path, "w", encoding="utf-8-sig", newline="\r\n").write(text)

    readme = "README-linux.txt" if LINUX else "README.txt"
    text = io.open(os.path.join(RT, "packaging", readme), encoding="utf-8").read().replace("@VERSION@", VER)
    write_text(os.path.join(OUT, "README.txt"), text)
    lic = os.path.join(OUT, "LICENSES")
    notices = io.open(os.path.join(RT, "packaging", "THIRD_PARTY_NOTICES.txt"), encoding="utf-8").read()
    write_text(os.path.join(lic, "THIRD_PARTY_NOTICES.txt"), notices.replace("@FFMPEG@", ffmpeg_note(lib_names)))
    for name, src in LICENSES.items():
        shutil.copy2(src, os.path.join(lic, name))
    io.open(os.path.join(lic, "stb.txt"), "w", encoding="utf-8").write(stb_license())
    ff = glob.glob(os.path.join(ROOT, "tools", "ffmpeg", "ffmpeg-*-%s-lgpl-shared*" % ("linux64" if LINUX else "win64"),
                                "LICENSE.txt"))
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
        sys.exit("personal data found in the package: not archived")

    if LINUX:
        # tar.gz keeps the executable bits; no owner names from this PC
        apath = OUT + ".tar.gz"

        def entry(ti):
            ti.uid = ti.gid = 0
            ti.uname = ti.gname = ""
            executable = ti.isdir() or ti.name.endswith("/Megido72") or "/lib/" in ti.name
            ti.mode = 0o755 if executable else 0o644
            return ti

        if os.path.exists(apath):
            os.remove(apath)
        with tarfile.open(apath, "w:gz", compresslevel=9, format=tarfile.PAX_FORMAT) as t:
            t.add(OUT, NAME, recursive=False, filter=entry)
            for dirpath, dirs, files in os.walk(OUT):
                dirs.sort()
                for d in dirs:
                    full = os.path.join(dirpath, d)
                    t.add(full, NAME + "/" + os.path.relpath(full, OUT).replace("\\", "/"), recursive=False, filter=entry)
                for f in sorted(files):
                    full = os.path.join(dirpath, f)
                    t.add(full, NAME + "/" + os.path.relpath(full, OUT).replace("\\", "/"), filter=entry)
    else:
        apath = OUT + ".zip"
        if os.path.exists(apath):
            os.remove(apath)
        with zipfile.ZipFile(apath, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
            for dirpath, _, files in os.walk(OUT):
                for f in sorted(files):
                    full = os.path.join(dirpath, f)
                    z.write(full, os.path.join(NAME, os.path.relpath(full, OUT)))
    total = sum(os.path.getsize(os.path.join(dp, f)) for dp, _, fs in os.walk(OUT) for f in fs)
    print("folder:  %s (%.1f MB)" % (OUT, total / 1e6))
    print("archive: %s (%.1f MB)" % (apath, os.path.getsize(apath) / 1e6))
    print("program: %.1f MB, %d FFmpeg libraries: %s" % (os.path.getsize(target) / 1e6, len(libs), ", ".join(lib_names)))


main()
