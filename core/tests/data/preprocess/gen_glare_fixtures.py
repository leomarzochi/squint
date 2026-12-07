"""Fixtures for the glareMask tests (agent R): overexposed paper vs specular glare.

Run: python3 gen_glare_fixtures.py  (writes the .pgm files next to this script; deterministic).
numpy only; segno (BSD-3) renders the QR matrices. Geometry the test relies on is printed and duplicated in
core/preprocess/preprocess_test.cpp ("glareMask: overexposed paper ...").
"""
import os

import numpy as np
import segno

HERE = os.path.dirname(os.path.abspath(__file__))
W, H = 240, 180


def qr_modules(text):
    q = segno.make_qr(text, error="m")
    return np.array(q.matrix, dtype=np.uint8)  # 1 = dark


def place(mod_img, mod_px, x0, y0, paper, ink):
    img = np.full((H, W), float(paper))
    n = mod_img.shape[0]
    for r in range(n):
        for c in range(n):
            if mod_img[r, c]:
                img[y0 + r * mod_px:y0 + (r + 1) * mod_px, x0 + c * mod_px:x0 + (c + 1) * mod_px] = ink
    return img


def bars(widths, mod_px, x0, y0, bh, paper, ink):
    img = np.full((H, W), float(paper))
    x = x0
    for i, wdt in enumerate(widths):
        if i % 2 == 0:
            img[y0:y0 + bh, x:x + wdt * mod_px] = ink
        x += wdt * mod_px
    return img, x


def finish(img, blur, noise, seed):
    """Optics blur + sensor noise, then clip (overexposure = clipping at 255)."""
    rng = np.random.default_rng(seed)
    a = gauss_blur(img, blur) if blur > 0 else img  # blur before the sensor clip
    a = a + rng.normal(0, noise, (H, W))
    return np.clip(np.round(a), 0, 255).astype(np.uint8)


def gauss_blur(img, sigma):
    r = int(np.ceil(3 * sigma))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2)
    k /= k.sum()
    p = np.pad(img, r, mode="edge")
    p = np.apply_along_axis(lambda v: np.convolve(v, k, mode="valid"), 1, p)
    return np.apply_along_axis(lambda v: np.convolve(v, k, mode="valid"), 0, p)


def save(name, a):
    with open(os.path.join(HERE, name), "wb") as f:
        f.write(b"P5\n%d %d\n255\n" % (a.shape[1], a.shape[0]))
        f.write(a.tobytes())
    print(name, a.shape, int(a.min()), int(a.max()))


def main():
    m = qr_modules("SQUINT-R-GLARE-0001")  # 21x21 (v1)
    n = m.shape[0]
    mod = 6
    x0, y0 = (W - n * mod) // 2, (H - n * mod) // 2
    print("qr modules", n, "mod px", mod, "origin", x0, y0, "size", n * mod)

    # 1) overexposed paper: the exposure gain pushes paper (true 200) to ~300 -> clipped; ink lifted to 90.
    img = place(m, mod, x0, y0, paper=300, ink=90)
    save("glare_overexp_qr.pgm", finish(img, 1.0, 2.0, 1))

    # 2) overexposed Code 128-like bars, 2 px modules, blur 0.9: thin bars only dip to ~150.
    rng = np.random.default_rng(7)
    widths = [2, 1, 1, 2, 3, 2] + list(rng.integers(1, 5, 26)) + [2, 3, 3, 1, 1, 1, 2]
    img, xe = bars(widths, 2, 20, 50, 80, paper=300, ink=110)
    print("c128 x", 20, xe, "y", 50, 130)
    save("glare_overexp_c128.pgm", finish(img, 0.9, 2.0, 2))

    # 3) specular blob over a QR on normally exposed paper (paper 200, ink 40); additive light.
    yy, xx = np.mgrid[0:H, 0:W]
    cx, cy = x0 + 9 * mod + 3, y0 + 10 * mod + 3
    r = np.hypot(xx - cx, yy - cy)
    blob = 400.0 * np.exp(-(r / 16.0) ** 4)  # >= 200 added (core saturates even ink) within r ~ 14.6
    print("blob centre", cx, cy)
    img = place(m, mod, x0, y0, paper=200, ink=40)
    save("glare_blob_qr.pgm", finish(img + blob, 1.0, 2.0, 3))

    # 4) narrow specular stripe (glare-stripe style), diagonal, across the same QR.
    d = (xx - x0) - 0.6 * (yy - y0) - 40.0  # line x = x0 + 40 + 0.6 (y - y0)
    stripe = 400.0 * np.exp(-(d / 5.0) ** 4)  # core half-width ~4.6 px
    img = place(m, mod, x0, y0, paper=200, ink=40)
    save("glare_stripe_qr.pgm", finish(img + stripe, 1.0, 2.0, 4))


if __name__ == "__main__":
    main()
