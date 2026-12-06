"""Minimal stand-in synthetic generator for the ML localizer (agent F).

Used only until agent C's `ml/synth` is usable (see synth_adapter.py). Same call shape:

    render_sample(rng, symbology, conditions, size) -> (img uint8[H,W], labels)
    labels = [{"symbology": "qr"|"code128", "text": str, "quad": [[x,y]*4], "module_px": float}]

Quads are TL, TR, BR, BL in the code's own frame, in output-pixel coordinates; for 1D the bars run
along p0->p3 (so p0->p1 is the scan direction). Everything is synthetic: QR matrices come from
`segno` (BSD-3), 1D symbols are random Code128-like bar sequences (11-module symbols, start/stop).
Backgrounds are procedural clutter (no external images), so there is no data-license question.
"""
from __future__ import annotations

import io
import math

import numpy as np
from PIL import Image, ImageDraw

try:
    import segno  # BSD-3
except Exception:  # pragma: no cover
    segno = None

CONDITIONS = ("clean", "blur", "glare", "dark", "small", "lowcontrast")
SS = 2  # supersampling factor of the render canvas


# ----------------------------------------------------------------------------- geometry helpers
def perspective_coeffs(dst, src):
    """PIL PERSPECTIVE coeffs mapping output (dst) points to input (src) points."""
    A, b = [], []
    for (x, y), (u, v) in zip(dst, src):
        A.append([x, y, 1, 0, 0, 0, -u * x, -u * y]); b.append(u)
        A.append([0, 0, 0, x, y, 1, -v * x, -v * y]); b.append(v)
    return np.linalg.solve(np.asarray(A, np.float64), np.asarray(b, np.float64)).tolist()


def homography(src, dst):
    A = []
    for (x, y), (u, v) in zip(src, dst):
        A.append([x, y, 1, 0, 0, 0, -u * x, -u * y, -u])
        A.append([0, 0, 0, x, y, 1, -v * x, -v * y, -v])
    _, _, vt = np.linalg.svd(np.asarray(A, np.float64))
    H = vt[-1].reshape(3, 3)
    return H / H[2, 2]


def apply_h(H, pts):
    pts = np.asarray(pts, np.float64)
    p = np.c_[pts, np.ones(len(pts))] @ H.T
    return p[:, :2] / p[:, 2:3]


# ----------------------------------------------------------------------------- symbols
def code128_like_modules(rng, n_sym):
    """Random Code128-like run widths: start(6 runs) + n symbols (6 runs, sum 11) + stop(7 runs, sum 13)."""
    def sym():
        while True:
            w = rng.integers(1, 5, size=6)
            if w.sum() == 11:
                return list(w)
    runs = sym()  # start symbol
    for _ in range(n_sym):
        runs += sym()
    runs += [2, 3, 3, 1, 1, 1, 2]
    mods = []
    for i, w in enumerate(runs):
        mods += [1 - (i % 2)] * int(w)  # 1 = bar (dark)
    return np.asarray(mods, np.uint8)


def random_text(rng, n):
    alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789abcdefghijklmnopqrstuvwxyz-./:"
    return "".join(alphabet[i] for i in rng.integers(0, len(alphabet), size=n))


def qr_matrix(rng):
    n = int(rng.choice([4, 8, 14, 20, 30, 45, 70, 100]))
    text = random_text(rng, int(rng.integers(max(1, n // 2), n + 1)))
    if segno is not None:
        q = segno.make_qr(text, error=str(rng.choice(list("lmqh"))), boost_error=False)
        m = np.array([[1 if v else 0 for v in row] for row in q.matrix], np.uint8)
        return m, text
    # crude fallback: random grid + finders
    size = 21 + 4 * int(rng.integers(0, 6))
    m = (rng.random((size, size)) < 0.5).astype(np.uint8)
    f = np.ones((7, 7), np.uint8); f[1:6, 1:6] = 0; f[2:5, 2:5] = 1
    for (y, x) in [(0, 0), (0, size - 7), (size - 7, 0)]:
        m[y:y + 7, x:x + 7] = f
    return m, text


# ----------------------------------------------------------------------------- backgrounds
def fractal_noise(rng, w, h, octaves=4):
    out = np.zeros((h, w), np.float32)
    amp, tot = 1.0, 0.0
    for o in range(octaves):
        gw, gh = max(2, 2 ** (o + 1)), max(2, int(2 ** (o + 1) * h / w) + 1)
        g = (rng.random((gh, gw)) * 255).astype(np.uint8)
        up = np.asarray(Image.fromarray(g).resize((w, h), Image.BICUBIC), np.float32) / 255.0
        out += amp * up; tot += amp; amp *= 0.5
    return out / tot


def background(rng, w, h):
    base = float(rng.uniform(0.15, 0.85))
    img = base + (fractal_noise(rng, w, h) - 0.5) * float(rng.uniform(0.1, 0.8))
    pil = Image.fromarray((np.clip(img, 0, 1) * 255).astype(np.uint8))
    d = ImageDraw.Draw(pil)
    n_shapes = int(rng.integers(0, 25))
    for _ in range(n_shapes):
        t = rng.random()
        col = int(rng.integers(0, 256))
        x0, y0 = rng.uniform(-0.2, 1.0) * w, rng.uniform(-0.2, 1.0) * h
        x1, y1 = x0 + rng.uniform(5, 0.6 * w), y0 + rng.uniform(5, 0.6 * h)
        if t < 0.3:
            d.rectangle([x0, y0, x1, y1], fill=col)
        elif t < 0.5:
            d.ellipse([x0, y0, x1, y1], fill=col)
        elif t < 0.75:
            d.line([x0, y0, x1, y1], fill=col, width=int(rng.integers(1, 6)))
        else:
            pts = [(rng.uniform(0, w), rng.uniform(0, h)) for _ in range(int(rng.integers(3, 6)))]
            d.polygon(pts, fill=col)
    # hard negatives: text-like rows, regular stripes, checker grids
    if rng.random() < 0.35:  # text block
        x0, y0 = rng.uniform(0, 0.7) * w, rng.uniform(0, 0.7) * h
        lh = rng.uniform(4, 14); col = int(rng.integers(0, 90)); bgc = int(rng.integers(160, 256))
        bw, bh = rng.uniform(40, 200), rng.uniform(20, 120)
        d.rectangle([x0, y0, x0 + bw, y0 + bh], fill=bgc)
        y = y0 + 2
        while y + lh < y0 + bh:
            x = x0 + 2
            while x < x0 + bw - 4:
                cw = rng.uniform(lh * 0.3, lh * 0.8)
                if rng.random() < 0.85:
                    d.rectangle([x, y, x + cw * 0.8, y + lh * 0.7], fill=col)
                x += cw + (rng.uniform(lh * 0.3, lh) if rng.random() < 0.15 else 1)
            y += lh * rng.uniform(1.2, 1.8)
    arr = np.asarray(pil, np.float32) / 255.0
    if rng.random() < 0.25:  # periodic stripes patch
        yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
        a = rng.uniform(0, math.pi); per = rng.uniform(2.0, 12.0)
        s = (np.sin((xx * math.cos(a) + yy * math.sin(a)) * 2 * math.pi / per) > 0).astype(np.float32)
        cx, cy, rw, rh = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(15, w * 0.5), rng.uniform(15, h * 0.5)
        m = ((np.abs(xx - cx) < rw) & (np.abs(yy - cy) < rh)).astype(np.float32)
        lo, hi = rng.uniform(0, 0.5), rng.uniform(0.5, 1)
        arr = arr * (1 - m) + m * (lo + (hi - lo) * s)
    if rng.random() < 0.15:  # checker / tiles
        yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
        per = rng.uniform(4, 20)
        s = ((np.floor(xx / per) + np.floor(yy / per)) % 2).astype(np.float32)
        cx, cy, rw, rh = rng.uniform(0, w), rng.uniform(0, h), rng.uniform(15, w * 0.4), rng.uniform(15, h * 0.4)
        m = ((np.abs(xx - cx) < rw) & (np.abs(yy - cy) < rh)).astype(np.float32)
        arr = arr * (1 - m) + m * (0.2 + 0.6 * s)
    return arr


# ----------------------------------------------------------------------------- degradations
def motion_blur(img, rng, length):
    h, w = img.shape
    a = rng.uniform(0, math.pi)
    k = np.zeros((h, w), np.float32)
    n = max(2, int(round(length * 2)))
    for t in np.linspace(-length / 2, length / 2, n):
        x, y = int(round(t * math.cos(a))) % w, int(round(t * math.sin(a))) % h
        k[y, x] += 1
    k /= k.sum()
    return np.real(np.fft.ifft2(np.fft.fft2(img) * np.fft.fft2(k))).astype(np.float32)


def gaussian_blur(img, sigma):
    if sigma <= 0.05:
        return img
    r = int(math.ceil(3 * sigma))
    k = np.exp(-0.5 * (np.arange(-r, r + 1) / sigma) ** 2).astype(np.float32)
    k /= k.sum()
    p = np.pad(img, ((r, r), (r, r)), mode="reflect")
    tmp = sum(k[i] * p[:, i:i + img.shape[1]] for i in range(2 * r + 1))
    return sum(k[i] * tmp[i:i + img.shape[0], :] for i in range(2 * r + 1)).astype(np.float32)


def add_glare(img, rng, strength):
    h, w = img.shape
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    out = img.copy()
    for _ in range(int(rng.integers(1, 3))):
        cx, cy = rng.uniform(0.1, 0.9) * w, rng.uniform(0.1, 0.9) * h
        if rng.random() < 0.7:  # elliptical specular blob
            rx, ry = rng.uniform(0.04, 0.3) * w, rng.uniform(0.04, 0.3) * h
            a = rng.uniform(0, math.pi)
            dx, dy = xx - cx, yy - cy
            u = (dx * math.cos(a) + dy * math.sin(a)) / rx
            v = (-dx * math.sin(a) + dy * math.cos(a)) / ry
            r2 = u * u + v * v
        else:  # stripe reflection
            a = rng.uniform(0, math.pi); wid = rng.uniform(0.02, 0.12) * w
            r2 = (((xx - cx) * math.cos(a) + (yy - cy) * math.sin(a)) / wid) ** 2
        g = np.exp(-r2 ** rng.uniform(1.0, 2.5))
        out = out + strength * rng.uniform(0.6, 1.4) * g
    return out


def sensor(img, rng, dark):
    """Exposure, shot + read noise, gamma, 8-bit quantization. img in [0,1] ~linear-ish."""
    if dark:
        expo = rng.uniform(0.05, 0.4)
        full_well = rng.uniform(30, 300)
        lin = np.clip(img, 0, 1.5) * expo
        e = rng.poisson(np.maximum(lin * full_well, 0)).astype(np.float32)
        e += rng.normal(0, rng.uniform(1, 5), img.shape).astype(np.float32)
        gain = rng.uniform(1.0, 2.5)  # auto gain partly compensates
        out = np.clip(e / full_well * gain, 0, 1) ** rng.uniform(0.6, 1.0)
    else:
        out = np.clip(img + rng.normal(0, rng.uniform(0.002, 0.02), img.shape), 0, 1)
    return out


# ----------------------------------------------------------------------------- main API
def _place_code(rng, canvas, sym, small):
    H, W = canvas.shape
    if sym == "qr":
        m, text = qr_matrix(rng)
        quiet = 4
        mod_w, mod_h = m.shape[1], m.shape[0]
        tex = 1 - m  # 1 = light
    else:
        nsym = int(rng.integers(3, 18))
        bars = code128_like_modules(rng, nsym)
        text = "C128x%d" % nsym
        quiet = 10
        mod_w = len(bars)
        mod_h = max(8, int(mod_w * rng.uniform(0.12, 0.6)))
        tex = np.tile(1 - bars[None, :], (mod_h, 1))
    # output size of the code (longest side) in final px
    if small:
        side_out = rng.uniform(8, 22)
    else:
        side_out = math.exp(rng.uniform(math.log(22), math.log(110)))
    longest = max(mod_w, mod_h)
    module_out = side_out / longest
    if sym == "code128":
        module_out = max(module_out, rng.uniform(0.6, 0.8)) if module_out < 0.6 else module_out
    module_c = module_out * SS
    ppm = int(math.ceil(module_c)) + 1
    tw, th = (mod_w + 2 * quiet) * ppm, (mod_h + 2 * quiet) * ppm
    full = np.ones((mod_h + 2 * quiet, mod_w + 2 * quiet), np.float32)
    full[quiet:quiet + mod_h, quiet:quiet + mod_w] = tex
    paper_extra = int(rng.integers(0, 6))
    full = np.pad(full, paper_extra, constant_values=1.0)
    off = (quiet + paper_extra) * ppm
    tex_img = np.kron(full, np.ones((ppm, ppm), np.float32))
    th, tw = tex_img.shape
    # destination: rotation + scale + perspective jitter, in canvas px
    cw, ch = mod_w * module_c, mod_h * module_c
    ang = rng.uniform(-math.pi, math.pi) if rng.random() < 0.7 else rng.normal(0, 0.15)
    margin = max(cw, ch) * 0.5
    cx = rng.uniform(margin * 0.3, W - margin * 0.3)
    cy = rng.uniform(margin * 0.3, H - margin * 0.3)
    sx, sy = cw / (mod_w * ppm), ch / (mod_h * ppm)
    # code-region corners in texture coords
    code_src = [(off, off), (off + mod_w * ppm, off), (off + mod_w * ppm, off + mod_h * ppm), (off, off + mod_h * ppm)]
    ca, sa = math.cos(ang), math.sin(ang)
    def to_canvas(u, v):
        x = (u - tw / 2) * sx; y = (v - th / 2) * sy
        return (cx + ca * x - sa * y, cy + sa * x + ca * y)
    tex_corners = [(0, 0), (tw, 0), (tw, th), (0, th)]
    dst = [to_canvas(u, v) for u, v in tex_corners]
    jit = rng.uniform(0, 0.12) * max(cw, ch)
    dst = [(x + rng.uniform(-jit, jit), y + rng.uniform(-jit, jit)) for x, y in dst]
    Hm = homography(tex_corners, dst)
    quad_c = apply_h(Hm, code_src)
    coeffs = perspective_coeffs(dst, tex_corners)
    tex_pil = Image.fromarray(tex_img)
    warped = np.asarray(tex_pil.transform((W, H), Image.PERSPECTIVE, coeffs, Image.BILINEAR, fillcolor=0.0), np.float32)
    mask = np.asarray(Image.fromarray(np.ones_like(tex_img)).transform(
        (W, H), Image.PERSPECTIVE, coeffs, Image.BILINEAR, fillcolor=0.0), np.float32)
    return warped, mask, quad_c, text, module_out


def render_sample(rng, symbology, conditions, size=(160, 120)):
    """symbology: 'qr' | 'code128' | None (negative frame). conditions: iterable of CONDITIONS names."""
    conditions = set(conditions or ())
    W, H = size[0] * SS, size[1] * SS
    img = background(rng, W, H)
    labels = []
    syms = [] if symbology is None else [symbology]
    if symbology is not None and rng.random() < 0.08:
        syms.append(str(rng.choice(["qr", "code128"])))
    lowc = "lowcontrast" in conditions
    for s in syms:
        warped, mask, quad_c, text, mod = _place_code(rng, img, s, "small" in conditions)
        light = rng.uniform(0.55, 1.0)
        contrast = rng.uniform(0.1, 0.35) if lowc else rng.uniform(0.4, 0.95)
        dark = max(0.0, light - contrast)
        code_val = dark + (light - dark) * warped
        img = img * (1 - mask) + code_val * mask
        labels.append({"symbology": s, "text": text, "quad": (quad_c / SS).tolist(), "module_px": float(mod)})
    # illumination
    if rng.random() < 0.6:
        yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
        a = rng.uniform(0, 2 * math.pi)
        g = ((xx / W - 0.5) * math.cos(a) + (yy / H - 0.5) * math.sin(a))
        img = img * (1 + g * rng.uniform(0, 0.8 if lowc else 0.5))
    # blur
    if "blur" in conditions:
        if rng.random() < 0.5:
            img = gaussian_blur(img, rng.uniform(1.0, 3.5))
        else:
            img = motion_blur(img, rng, rng.uniform(4, 14))
            img = gaussian_blur(img, rng.uniform(0.0, 0.8))
    else:
        img = gaussian_blur(img, rng.uniform(0.0, 0.7))
    if "glare" in conditions:
        img = add_glare(img, rng, rng.uniform(0.5, 1.5))
    elif rng.random() < 0.05:
        img = add_glare(img, rng, rng.uniform(0.2, 0.6))
    img = sensor(img, rng, "dark" in conditions)
    out = Image.fromarray((np.clip(img, 0, 1) * 255 + 0.5).astype(np.uint8)).resize(size, Image.BOX)
    if rng.random() < 0.4:
        buf = io.BytesIO(); out.save(buf, format="JPEG", quality=int(rng.integers(30, 91)))
        buf.seek(0); out = Image.open(buf).convert("L")
    return np.asarray(out, np.uint8), labels


if __name__ == "__main__":
    import sys, time
    rng = np.random.default_rng(0)
    t = time.time(); n = 50
    for i in range(n):
        conds = [c for c in CONDITIONS[1:] if rng.random() < 0.25]
        img, lab = render_sample(rng, str(rng.choice(["qr", "code128"])), conds)
    print("%.1f ms/sample" % ((time.time() - t) / n * 1e3))
    if len(sys.argv) > 1:
        from PIL import ImageDraw as D
        tiles = []
        for i, c in enumerate([[], ["blur"], ["glare"], ["dark"], ["small"], ["lowcontrast"], [], []]):
            img, lab = render_sample(rng, ["qr", "code128"][i % 2] if i < 7 else None, c)
            p = Image.fromarray(img).convert("RGB"); d = D.Draw(p)
            for l in lab:
                d.polygon([tuple(q) for q in l["quad"]], outline=(255, 0, 0))
                d.line([tuple(l["quad"][0]), tuple(l["quad"][1])], fill=(0, 255, 0))
            tiles.append(p)
        sheet = Image.new("RGB", (160 * 4, 120 * 2))
        for i, t_ in enumerate(tiles):
            sheet.paste(t_, ((i % 4) * 160, (i // 4) * 120))
        sheet.resize((160 * 8, 120 * 4), Image.NEAREST).save(sys.argv[1])
