"""Build the Windows .ico for m72host from a square PNG.

usage: python make_icon.py ICON.png ICON.ico
"""
import sys

from PIL import Image

SIZES = [16, 20, 24, 32, 40, 48, 64, 96, 128, 256]


def main():
    src, out = sys.argv[1], sys.argv[2]
    im = Image.open(src).convert('RGBA')
    big = im.resize((256, 256), Image.LANCZOS) if im.size != (256, 256) else im
    big.save(out, format='ICO', sizes=[(s, s) for s in SIZES])
    print('wrote', out, SIZES)


if __name__ == '__main__':
    main()
