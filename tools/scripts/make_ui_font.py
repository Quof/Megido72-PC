# Builds runtime/assets/ui_font.ttf: the launcher / dialog / Settings menu font. A subset of M PLUS 1p
# Bold (SIL Open Font License 1.1, https://github.com/google/fonts/tree/main/ofl/mplus1p) with Latin,
# punctuation, arrows, check marks, circles, kana, full-width forms, and the kanji of this program's
# own Japanese texts (runtime/src/app/lang.cpp's table and any other Japanese in runtime/src, also when
# written as \xNN escapes). Other kanji (player and unit names) come from the game's own font at run
# time. Run again after adding Japanese texts.
#   python make_ui_font.py PATH/TO/MPLUS1p-Bold.ttf      (needs fonttools; tools/fonts_mplus1p has it)
import os
import re
import sys

from fontTools import subset

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "runtime", "assets", "ui_font.ttf")
UNICODES = ("U+0020-007E,U+00A0-00FF,U+2010-2027,U+2030-203A,U+2190-2193,U+2212,U+2713,U+2714,"
            "U+25A0-25CF,U+3000-303F,U+3040-309F,U+30A0-30FF,U+FF01-FF5E")


def kanji_in_sources():
    found = set()
    src = os.path.join(ROOT, "runtime", "src")
    for d, _, files in os.walk(src):
        for f in files:
            if not f.endswith((".cpp", ".h")):
                continue
            text = open(os.path.join(d, f), encoding="utf-8").read()
            # runs of \xNN escapes: UTF-8 bytes
            for run in re.findall(r"(?:\\x[0-9A-Fa-f]{2})+", text):
                text += " " + bytes(int(h, 16) for h in re.findall(r"\\x([0-9A-Fa-f]{2})", run)).decode("utf-8", "ignore")
            found.update(c for c in text if 0x3400 <= ord(c) <= 0x9FFF or 0xF900 <= ord(c) <= 0xFAFF)
    return found


kanji = kanji_in_sources()
unicodes = UNICODES + "".join(",U+%04X" % ord(c) for c in sorted(kanji))
subset.main([sys.argv[1], "--unicodes=" + unicodes, "--layout-features=*", "--output-file=" + OUT])
print("wrote", OUT, os.path.getsize(OUT), "bytes,", len(kanji), "kanji (copy OFL.txt to runtime/assets/ui_font_OFL.txt)")
