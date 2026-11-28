# Builds runtime/assets/ui_font.ttf: the launcher / dialog / Settings menu font. A subset of M PLUS 1p
# Bold (SIL Open Font License 1.1, https://github.com/google/fonts/tree/main/ofl/mplus1p) with Latin,
# punctuation, arrows, check marks, circles, kana and full-width forms (~75 KB). Kanji (player names)
# come from the game's own font at run time.
#   python make_ui_font.py PATH/TO/MPLUS1p-Bold.ttf      (needs fonttools)
import os
import sys

from fontTools import subset

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
OUT = os.path.join(ROOT, "runtime", "assets", "ui_font.ttf")
UNICODES = ("U+0020-007E,U+00A0-00FF,U+2010-2027,U+2030-203A,U+2190-2193,U+2212,U+2713,U+2714,"
            "U+25A0-25CF,U+3000-303F,U+3040-309F,U+30A0-30FF,U+FF01-FF5E")
subset.main([sys.argv[1], "--unicodes=" + UNICODES, "--layout-features=*", "--output-file=" + OUT])
print("wrote", OUT, os.path.getsize(OUT), "bytes (copy OFL.txt to runtime/assets/ui_font_OFL.txt)")
