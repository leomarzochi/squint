"""Procedural backgrounds (reflectance maps in [0,1]). No dataset downloads.

background(rng, w, h, kind="random", hard_negatives=False) -> np.float32[h, w]
Kinds: noise (paper/cardboard), wood (stretched grain), fabric (weave), gradient,
text (text-like clutter), shapes, tiles (grid). `random` layers 1-3 of them.
hard_negatives adds barcode-lookalike distractors (random bar runs, random module
squares, periodic gratings) that are NOT valid symbols, for false-read testing.
"""
from __future__ import annotations

import numpy as np
from PIL import Image, ImageDraw, ImageFont

_FONT_CACHE = {}


def font(size: int):
    size = int(max(6, size))
    f = _FONT_CACHE.get(size)
    if f is None:
        try:
            f = ImageFont.load_default(size=size)
        except TypeError:  # very old Pillow
            f = ImageFont.load_default()
        _FONT_CACHE[size] = f
    return f


def value_noise(rng, w, h, cell, octaves=3, persistence=0.5):
    out = np.zeros((h, w), np.float32)
    amp, tot = 1.0, 0.0
    for _ in range(octaves):
        gw, gh = max(2, int(w / cell) + 2), max(2, int(h / cell) + 2)
        g = (rng.random((gh, gw)) * 255).astype(np.uint8)
        up = np.asarray(Image.fromarray(g).resize((w, h), Image.BICUBIC), np.float32) / 255.0
        out += amp * up
        tot += amp
        amp *= persistence
        cell = max(1.5, cell / 2)
    return out / tot


def _noise(rng, w, h):
    base = rng.uniform(0.25, 0.85)
    n = value_noise(rng, w, h, cell=rng.uniform(20, 120), octaves=4)
    return np.clip(base + (n - 0.5) * rng.uniform(0.1, 0.5), 0, 1)


def _wood(rng, w, h):
    ang = rng.uniform(0, np.pi)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    t = xx * np.cos(ang) + yy * np.sin(ang)
    warp = value_noise(rng, w, h, cell=80, octaves=2) * rng.uniform(10, 40)
    f = rng.uniform(0.05, 0.25)
    g = 0.5 + 0.5 * np.sin((t + warp) * f)
    base = rng.uniform(0.3, 0.7)
    return np.clip(base + (g - 0.5) * rng.uniform(0.1, 0.35), 0, 1)


def _fabric(rng, w, h):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    p = rng.uniform(3, 9)
    ang = rng.uniform(0, np.pi)
    a = xx * np.cos(ang) + yy * np.sin(ang)
    b = -xx * np.sin(ang) + yy * np.cos(ang)
    g = 0.5 + 0.25 * (np.sin(a * 2 * np.pi / p) * np.sin(b * 2 * np.pi / p))
    g += (value_noise(rng, w, h, cell=8, octaves=2) - 0.5) * 0.3
    base = rng.uniform(0.2, 0.8)
    return np.clip(base + (g - 0.5) * rng.uniform(0.2, 0.6), 0, 1)


def _gradient(rng, w, h):
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    ang = rng.uniform(0, 2 * np.pi)
    t = (xx * np.cos(ang) + yy * np.sin(ang)) / max(w, h)
    a, b = rng.uniform(0.05, 0.95, size=2)
    return np.clip(a + (b - a) * (t - t.min()) / (np.ptp(t) + 1e-6), 0, 1)


def _draw_text(draw, rng, w, h, n_lines, gray_range=(0, 90)):
    for _ in range(n_lines):
        size = int(rng.integers(8, 28))
        x = int(rng.integers(-20, w))
        y = int(rng.integers(-10, h))
        n = int(rng.integers(5, 40))
        alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789    .,:-/%()"
        txt = "".join(alphabet[i] for i in rng.integers(0, len(alphabet), size=n))
        draw.text((x, y), txt, fill=int(rng.integers(*gray_range)), font=font(size))


def _text(rng, w, h):
    bg = int(rng.integers(150, 250))
    im = Image.new("L", (w, h), bg)
    d = ImageDraw.Draw(im)
    _draw_text(d, rng, w, h, int(rng.integers(10, 50)), (0, max(1, bg - 60)))
    return np.asarray(im, np.float32) / 255.0


def _shapes(rng, w, h):
    im = Image.new("L", (w, h), int(rng.integers(40, 220)))
    d = ImageDraw.Draw(im)
    for _ in range(int(rng.integers(5, 30))):
        x0, y0 = int(rng.integers(-50, w)), int(rng.integers(-50, h))
        x1, y1 = x0 + int(rng.integers(10, 250)), y0 + int(rng.integers(10, 250))
        c = int(rng.integers(0, 255))
        if rng.random() < 0.5:
            d.rectangle([x0, y0, x1, y1], fill=c)
        else:
            d.ellipse([x0, y0, x1, y1], fill=c)
    return np.asarray(im, np.float32) / 255.0


def _tiles(rng, w, h):
    p = int(rng.integers(12, 60))
    lw = int(rng.integers(1, 4))
    a, b = rng.uniform(0.2, 0.9, size=2)
    img = np.full((h, w), a, np.float32)
    yy, xx = np.mgrid[0:h, 0:w]
    ox, oy = rng.integers(0, p, size=2)
    img[((xx + ox) % p < lw) | ((yy + oy) % p < lw)] = b
    return img


_KINDS = {"noise": _noise, "wood": _wood, "fabric": _fabric, "gradient": _gradient,
          "text": _text, "shapes": _shapes, "tiles": _tiles}
_P = np.array([0.22, 0.1, 0.1, 0.1, 0.25, 0.13, 0.1])


def _distractors(rng, img):
    """Barcode-lookalikes: random bar runs, random module patches, gratings (never valid symbols)."""
    h, w = img.shape
    im = Image.fromarray((img * 255).astype(np.uint8))
    d = ImageDraw.Draw(im)
    for _ in range(int(rng.integers(1, 4))):
        kind = rng.integers(0, 3)
        x0, y0 = int(rng.integers(0, w - 60)), int(rng.integers(0, h - 40))
        if kind == 0:  # random bars (not a valid code128: random widths, no start/stop)
            x = x0
            bh = int(rng.integers(20, 120))
            px = rng.uniform(1.0, 4.0)
            for _ in range(int(rng.integers(15, 60))):
                bw = max(1, int(round(px * rng.integers(1, 5))))
                if rng.random() < 0.5:
                    d.rectangle([x, y0, x + bw - 1, y0 + bh], fill=int(rng.integers(0, 60)))
                x += bw
        elif kind == 1:  # random module square (QR-ish texture, no finder patterns)
            n = int(rng.integers(15, 40))
            px = rng.uniform(1.5, 5)
            mods = rng.random((n, n)) < 0.5
            patch = np.kron(mods, np.ones((1, 1)))
            pim = Image.fromarray(np.where(patch, 20, 235).astype(np.uint8)).resize(
                (max(2, int(n * px)), max(2, int(n * px))), Image.NEAREST)
            im.paste(pim, (x0, y0))
        else:  # periodic grating
            p = rng.uniform(2, 8)
            gw, gh = int(rng.integers(40, 200)), int(rng.integers(20, 120))
            xs = np.arange(gw)
            row = ((xs % p) < p / 2).astype(np.uint8)
            g = np.where(np.repeat(row[None], gh, 0), 30, 220).astype(np.uint8)
            im.paste(Image.fromarray(g), (x0, y0))
    return np.asarray(im, np.float32) / 255.0


def background(rng, w, h, kind="random", hard_negatives=False):
    if kind == "random":
        kinds = list(_KINDS)
        k0 = kinds[int(rng.choice(len(kinds), p=_P))]
        img = _KINDS[k0](rng, w, h)
        for _ in range(int(rng.integers(0, 3))):
            k = kinds[int(rng.choice(len(kinds), p=_P))]
            layer = _KINDS[k](rng, w, h)
            # blend through a soft random mask
            m = value_noise(rng, w, h, cell=rng.uniform(60, 250), octaves=1)
            m = np.clip((m - 0.5) * rng.uniform(3, 12) + 0.5, 0, 1)
            img = img * (1 - m) + layer * m
    else:
        img = _KINDS[kind](rng, w, h)
    if hard_negatives:
        img = _distractors(rng, img)
    return np.clip(img, 0.03, 0.97).astype(np.float32)
