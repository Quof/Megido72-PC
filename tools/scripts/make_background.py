"""Generate the placeholder window background for m72host (original artwork, no game assets).

Dark violet/crimson backdrop with two glowing summoning circles in the side areas (each ringed by 72
procedural sigils), light shafts and drifting embers. The middle is covered by the game.

usage: python make_background.py OUT.jpg [--size 3840x2160] [--seed N]
"""
import argparse
import math
import random

import numpy as np
from PIL import Image, ImageDraw, ImageFilter


def radial(w, h, cx, cy, r):
    y, x = np.mgrid[0:h, 0:w].astype(np.float32)
    return np.clip(np.hypot(x - cx, y - cy) / r, 0, 1)


def backdrop(w, h):
    img = np.zeros((h, w, 3), np.float32)
    deep = np.array([10, 6, 20], np.float32)
    violet = np.array([52, 22, 78], np.float32)
    crimson = np.array([96, 18, 40], np.float32)
    d = radial(w, h, w * 0.5, h * 0.55, w * 0.62)
    img[:] = deep + (violet - deep) * (1 - d[..., None]) ** 1.6
    # crimson glow low in each side panel
    for cx in (0.13, 0.87):
        g = 1 - radial(w, h, w * cx, h * 0.95, h * 0.75)
        img += crimson * (g[..., None] ** 2.2) * 0.9
    # vignette
    v = radial(w, h, w * 0.5, h * 0.5, math.hypot(w, h) * 0.55)
    img *= (1 - 0.65 * v[..., None] ** 2.0)
    return img


def sigil(draw, cx, cy, size, rng, color, width):
    """A random sigil: a small circle with crossing strokes and hooks (procedural, not a real seal)."""
    r = size * 0.5
    draw.ellipse([cx - r * 0.18, cy - r * 0.18, cx + r * 0.18, cy + r * 0.18], outline=color, width=width)
    pts = [(cx + math.cos(a) * r * rng.uniform(0.5, 1.0), cy + math.sin(a) * r * rng.uniform(0.5, 1.0))
           for a in [rng.uniform(0, 2 * math.pi) for _ in range(rng.randint(3, 5))]]
    for i in range(len(pts) - 1):
        draw.line([pts[i], pts[i + 1]], fill=color, width=width)
    for p in pts[::2]:
        draw.ellipse([p[0] - width * 1.6, p[1] - width * 1.6, p[0] + width * 1.6, p[1] + width * 1.6], fill=color)
    a = rng.uniform(0, 2 * math.pi)
    draw.line([(cx, cy), (cx + math.cos(a) * r, cy + math.sin(a) * r)], fill=color, width=width)


def summoning_circle(layer, cx, cy, R, rng, gold, violet, s):
    d = ImageDraw.Draw(layer)
    lw = max(2, int(3 * s))
    for k, f in enumerate((1.0, 0.965, 0.80, 0.77, 0.52, 0.26)):
        d.ellipse([cx - R * f, cy - R * f, cx + R * f, cy + R * f], outline=gold if k % 2 == 0 else violet,
                  width=lw if k % 2 == 0 else max(1, lw // 2))
    # 72 sigils between the outer rings, with tick marks
    ring = R * 0.885
    for i in range(72):
        a = 2 * math.pi * i / 72 - math.pi / 2
        x, y = cx + math.cos(a) * ring, cy + math.sin(a) * ring
        sigil(d, x, y, R * 0.075, rng, gold, max(1, lw // 2))
        t0, t1 = R * 0.80, R * 0.83
        d.line([(cx + math.cos(a) * t0, cy + math.sin(a) * t0), (cx + math.cos(a) * t1, cy + math.sin(a) * t1)],
               fill=violet, width=max(1, lw // 2))
    # two interlaced triangles (hexagram) and a heptagram inside
    for rot in (0, math.pi):
        tri = [(cx + math.cos(rot + math.pi / 2 + 2 * math.pi * j / 3) * R * 0.77,
                cy + math.sin(rot + math.pi / 2 + 2 * math.pi * j / 3) * R * 0.77) for j in range(4)]
        d.line(tri, fill=gold, width=lw)
    hep = [(cx + math.cos(-math.pi / 2 + 2 * math.pi * (j * 3 % 7) / 7) * R * 0.52,
            cy + math.sin(-math.pi / 2 + 2 * math.pi * (j * 3 % 7) / 7) * R * 0.52) for j in range(8)]
    d.line(hep, fill=violet, width=max(1, lw // 2))
    sigil(d, cx, cy, R * 0.32, rng, gold, lw)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--size', default='3840x2160')
    ap.add_argument('--seed', type=int, default=72)
    a = ap.parse_args()
    w, h = (int(v) for v in a.size.split('x'))
    s = h / 2160.0
    rng = random.Random(a.seed)

    base = backdrop(w, h)

    # light shafts from the top centre
    shafts = Image.new('L', (w, h), 0)
    sd = ImageDraw.Draw(shafts)
    for _ in range(9):
        x0 = w * 0.5 + rng.uniform(-0.12, 0.12) * w
        ang = rng.uniform(-0.55, 0.55)
        spread = rng.uniform(0.02, 0.06)
        L = h * 1.4
        p = [(x0, -10), (x0 + math.sin(ang - spread) * L, math.cos(ang - spread) * L),
             (x0 + math.sin(ang + spread) * L, math.cos(ang + spread) * L)]
        sd.polygon(p, fill=int(rng.uniform(10, 26)))
    shafts = np.asarray(shafts.filter(ImageFilter.GaussianBlur(40 * s)), np.float32) / 255.0
    base += shafts[..., None] * np.array([120, 90, 160], np.float32)

    # summoning circles (line art + glow)
    lines = Image.new('RGB', (w, h), (0, 0, 0))
    gold, violet = (214, 170, 96), (150, 96, 210)
    R = h * 0.36
    summoning_circle(lines, w * 0.16, h * 0.50, R, rng, gold, violet, s)
    summoning_circle(lines, w * 0.84, h * 0.50, R, rng, gold, violet, s)
    sharp = np.asarray(lines, np.float32)
    glow = np.asarray(lines.filter(ImageFilter.GaussianBlur(14 * s)), np.float32)
    wide = np.asarray(lines.filter(ImageFilter.GaussianBlur(60 * s)), np.float32)
    base += sharp * 0.55 + glow * 1.1 + wide * 1.6

    # embers
    emb = Image.new('RGB', (w, h), (0, 0, 0))
    ed = ImageDraw.Draw(emb)
    for _ in range(int(420 * (w * h) / (3840 * 2160))):
        x, y = rng.uniform(0, w), rng.uniform(0, h) ** 1.0
        r = rng.uniform(1.0, 4.5) * s
        c = rng.choice([(255, 170, 90), (255, 120, 140), (200, 150, 255)])
        ed.ellipse([x - r, y - r, x + r, y + r], fill=c)
    embs = np.asarray(emb, np.float32)
    embg = np.asarray(emb.filter(ImageFilter.GaussianBlur(6 * s)), np.float32)
    base += embs * 0.5 + embg * 1.5

    # fine noise against banding, then tone-map
    base += np.random.default_rng(a.seed).normal(0, 1.6, base.shape).astype(np.float32)
    out = 255.0 * (1 - np.exp(-base / 255.0 * 1.25))
    Image.fromarray(np.clip(out, 0, 255).astype(np.uint8)).save(a.out, quality=92, subsampling=0)
    print('wrote', a.out, w, 'x', h)


if __name__ == '__main__':
    main()
