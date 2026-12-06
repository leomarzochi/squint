"""Scene rendering + camera degradation model.

render_sample(rng, symbology, conditions, size=(W, H)) -> (img uint8[H, W], labels)

Pipeline (all numpy, float32, linear light until the gamma step):
  1. content + symbol matrix (encoders.py), printed on a paper label (reflectance `paper`,
     ink = paper * (1 - contrast)), optional HRI text under Code128
  2. geometry: in-plane rotation, perspective tilt (pinhole camera, f = 0.75 W),
     optional cylinder curvature (orthographic wrap then homography), supersampled
     box-filtered rasterisation (anti-aliased module edges, exact coverage at the label border)
  3. composite onto a procedural background (background.py)
  4. camera model, in this order:
       optics blur      lens Gaussian + defocus Gaussian + linear motion PSF (any angle), via FFT
       illumination     ambient * (uneven linear gradient + vignetting) + specular glare (additive)
       exposure         electrons = exposure * radiance * full_well_e
       noise            Poisson shot noise + Gaussian read noise (+ row banding at high gain)
       ISP              gain = min(1/exposure, gain_max), mild denoise at high gain, unsharp mask, clip
       gamma            y = x ** (1/gamma)
       quantization     8 bit
       JPEG             optional (jpeg_q)
"""
from __future__ import annotations

import io
import math

import numpy as np
from PIL import Image, ImageDraw

from .background import background, font
from .encoders import escape_text, random_text, symbol_matrix

TEX = 4  # label texture texels per module

# ----------------------------------------------------------------------------- conditions

DEFAULTS = {
    # geometry
    "module_px": None,            # None -> symbology default range; number/(lo,hi)/list
    "module_px_fixed": False,     # True: never shrink to fit (small-module buckets)
    "rotation_deg": (-8.0, 8.0),  # in-plane rotation
    "tilt_deg": (0.0, 10.0),      # out-of-plane tilt (perspective), random axis
    "curve_arc_deg": 0.0,         # cylinder arc subtended by the label (0 = flat)
    "quiet_zone": None,           # modules; None -> 4 (QR) / 10 (Code128)
    # print
    "contrast": (0.75, 0.93),     # print contrast signal (paper - ink) / paper
    "paper": (0.70, 0.90),        # label reflectance
    "hri": 0.7,                   # probability of human-readable text under Code128
    # optics
    "optics_sigma": (0.45, 0.7),  # lens blur (px)
    "defocus_sigma": 0.0,         # extra Gaussian defocus (px)
    "motion_px": 0.0,             # linear motion PSF length (px)
    "motion_angle_deg": None,     # None -> uniform random
    # illumination
    "ambient": (0.7, 1.0),
    "illum_gradient": (0.0, 0.35),  # relative peak-to-peak of the linear light falloff
    "vignette": (0.0, 0.25),
    "glare": None,                # None | "small" | "large" | "stripe"
    "glare_peak": (1.2, 2.5),     # additive specular radiance at the glare center (paper ~ 0.8)
    # sensor / ISP
    "exposure": 1.0,              # relative scene exposure (dark buckets: 0.3/0.15/0.08)
    "full_well_e": 600.0,         # electrons for radiance 1.0 at exposure 1.0 (small phone pixel, 1/30 s)
    "read_noise_e": 2.5,
    "gain_max": 4.0,              # AE/ISO can compensate exposure up to this gain
    "gamma": (2.0, 2.4),
    "sharpen": (0.2, 0.5),        # ISP unsharp-mask amount
    "jpeg_q": None,               # None or int/(lo,hi)
    # scene
    "background": "random",
    "hard_negatives": 0.0,        # probability of barcode-lookalike distractors in the background
    "negative": False,            # True: no code rendered (label only)
    "text": None,                 # fixed payload; None -> random_text
    "gs1": None,                  # Code128: force GS1 interpretation for a fixed text
    "ec": None,                   # QR EC level L/M/Q/H; None -> random
}

SYMBOLOGY_MODULE_PX = {"qr": (3.0, 6.0), "code128": (2.5, 4.5)}


def resolve(rng, conditions):
    """Merge with DEFAULTS and sample every (lo, hi) tuple uniformly / every list by choice."""
    c = dict(DEFAULTS)
    c.update(conditions or {})
    out = {}
    for k, v in c.items():
        if isinstance(v, tuple) and len(v) == 2 and all(isinstance(x, (int, float)) for x in v):
            v = float(rng.uniform(v[0], v[1]))
        elif isinstance(v, list):
            v = v[int(rng.integers(0, len(v)))]
        out[k] = v
    return out


# ----------------------------------------------------------------------------- geometry

def _rot(axis, ang):
    axis = np.asarray(axis, np.float64)
    axis = axis / np.linalg.norm(axis)
    x, y, z = axis
    c, s = math.cos(ang), math.sin(ang)
    C = 1 - c
    return np.array([[c + x * x * C, x * y * C - z * s, x * z * C + y * s],
                     [y * x * C + z * s, c + y * y * C, y * z * C - x * s],
                     [z * x * C - y * s, z * y * C + x * s, c + z * z * C]])


def _inv3(M):
    a, b, c, d, e, f, g, h, i = M.ravel()
    A = np.array([[e * i - f * h, c * h - b * i, b * f - c * e],
                  [f * g - d * i, a * i - c * g, c * d - a * f],
                  [d * h - e * g, b * g - a * h, a * e - b * d]])
    return A / (a * A[0, 0] + b * A[1, 0] + c * A[2, 0])


def shot_noise(rng, lam):
    """Poisson sampling; exact below 25 e-, Gaussian approximation above (indistinguishable, 5x faster)."""
    lam = lam.astype(np.float32)
    out = lam + rng.standard_normal(lam.shape, dtype=np.float32) * np.sqrt(lam)
    low = lam < 25
    if low.any():
        out[low] = rng.poisson(lam[low]).astype(np.float32)
    return out


class Geometry:
    """Maps label coordinates (module units, origin = label top-left) to image pixels."""

    def __init__(self, Wl, Hl, m, rot, tilt, tilt_axis, arc, curve_axis, f, center):
        self.Wl, self.Hl, self.m = Wl, Hl, m
        self.arc, self.curve_axis = arc, curve_axis
        self.Rc = (Wl if curve_axis == 0 else Hl) / arc if arc > 1e-6 else None
        R = _rot([0, 0, 1], rot) @ _rot([math.cos(tilt_axis), math.sin(tilt_axis), 0], tilt)
        K = np.array([[f, 0, center[0]], [0, f, center[1]], [0, 0, 1.0]])
        t = R @ np.array([-Wl / 2 * m, -Hl / 2 * m, 0.0]) + np.array([0, 0, f])
        self.H = K @ np.column_stack([R[:, 0] * m, R[:, 1] * m, t])
        self.Hinv = _inv3(self.H)

    def _flat(self, u, v):  # label coords -> "flattened" (projected cylinder) coords
        if self.Rc is None:
            return u, v
        if self.curve_axis == 0:
            s = u - self.Wl / 2
            return self.Rc * np.sin(s / self.Rc) + self.Wl / 2, v
        s = v - self.Hl / 2
        return u, self.Rc * np.sin(s / self.Rc) + self.Hl / 2

    def forward(self, pts):
        pts = np.asarray(pts, np.float64)
        u, v = self._flat(pts[:, 0], pts[:, 1])
        p = self.H @ np.vstack([u, v, np.ones_like(u)])
        return (p[:2] / p[2]).T

    def inverse(self, x, y):
        """image px (arrays) -> label coords (u, v) + shading factor + valid mask"""
        Hi = self.Hinv.astype(np.float32)
        w = Hi[2, 0] * x + Hi[2, 1] * y + Hi[2, 2]
        u = (Hi[0, 0] * x + Hi[0, 1] * y + Hi[0, 2]) / w
        v = (Hi[1, 0] * x + Hi[1, 1] * y + Hi[1, 2]) / w
        if self.Rc is None:
            return u, v, None
        if self.curve_axis == 0:
            q = (u - self.Wl / 2) / self.Rc
        else:
            q = (v - self.Hl / 2) / self.Rc
        valid = np.abs(q) < 1.0
        q = np.clip(q, -1.0, 1.0)
        a = np.arcsin(q)
        s = self.Rc * a
        shade = np.sqrt(np.maximum(np.cos(a), 0.0))  # lambert-ish falloff toward the silhouette
        shade = np.where(valid, shade, 0)
        if self.curve_axis == 0:
            u = s + self.Wl / 2
        else:
            v = s + self.Hl / 2
        return u, v, shade


def _build_label(rng, matrix, symbology, qz, text, cond):
    """Label texture (reflectance) in label coordinates at TEX texels/module + code rect."""
    h, w = matrix.shape
    margin = int(rng.integers(1, 6))
    hri_h = 0
    if symbology == "code128" and text is not None and rng.random() < cond["hri"]:
        hri_h = max(6, int(round(h * 0.12)))
    Wl = w + 2 * qz + 2 * margin
    Hl = h + 2 * (qz if symbology == "qr" else max(3, qz // 3)) + 2 * margin + hri_h
    cx0 = qz + margin
    cy0 = (Hl - hri_h - h) // 2
    paper = cond["paper"]
    ink = paper * (1.0 - cond["contrast"])
    tex = np.full((Hl * TEX, Wl * TEX), paper, np.float32)
    # paper texture (fibres / print unevenness), small
    tex *= (1.0 + (rng.standard_normal((Hl, Wl)).astype(np.float32) * 0.015)).repeat(TEX, 0).repeat(TEX, 1)
    mod = np.kron(matrix.astype(np.float32), np.ones((TEX, TEX), np.float32))
    # slight ink-density variation per module
    dens = 1.0 + rng.standard_normal(matrix.shape).astype(np.float32) * 0.03
    dens = np.kron(dens, np.ones((TEX, TEX), np.float32))
    region = tex[cy0 * TEX:(cy0 + h) * TEX, cx0 * TEX:(cx0 + w) * TEX]
    region[:] = np.where(mod > 0, ink * dens, region)
    if hri_h:
        im = Image.fromarray(np.clip(tex * 255, 0, 255).astype(np.uint8))
        d = ImageDraw.Draw(im)
        fs = int(hri_h * TEX * 0.8)
        hri = escape_text(text).replace("<GS>", "")
        tx = (cx0 + w / 2) * TEX - d.textlength(hri, font=font(fs)) / 2
        d.text((tx, (cy0 + h + 1) * TEX), hri, fill=int(ink * 255), font=font(fs))
        tex = np.asarray(im, np.float32) / 255.0
    code_rect = (cx0, cy0, cx0 + w, cy0 + h)
    return tex, Wl, Hl, code_rect


def _rasterize(geom, tex, W, H, ss):
    """Supersampled point-sampling of the label texture -> (coverage, value*coverage) at pixel res."""
    corners = geom.forward([[0, 0], [geom.Wl, 0], [geom.Wl, geom.Hl], [0, geom.Hl]])
    if geom.Rc is not None:  # curved silhouette can bulge; sample the edges densely
        ts = np.linspace(0, 1, 33)
        e = np.concatenate([np.stack([ts * geom.Wl, np.zeros_like(ts)], 1), np.stack([ts * geom.Wl, np.full_like(ts, geom.Hl)], 1),
                            np.stack([np.zeros_like(ts), ts * geom.Hl], 1), np.stack([np.full_like(ts, geom.Wl), ts * geom.Hl], 1)])
        corners = np.concatenate([corners, geom.forward(e)])
    x0 = int(max(0, math.floor(corners[:, 0].min()) - 1))
    x1 = int(min(W, math.ceil(corners[:, 0].max()) + 1))
    y0 = int(max(0, math.floor(corners[:, 1].min()) - 1))
    y1 = int(min(H, math.ceil(corners[:, 1].max()) + 1))
    cov = np.zeros((H, W), np.float32)
    val = np.zeros((H, W), np.float32)
    if x1 <= x0 or y1 <= y0:
        return cov, val
    nx, ny = x1 - x0, y1 - y0
    xs = x0 + (np.arange(nx * ss, dtype=np.float32) + 0.5) / ss
    ys = y0 + (np.arange(ny * ss, dtype=np.float32) + 0.5) / ss
    X, Y = np.meshgrid(xs, ys)
    u, v, shade = geom.inverse(X, Y)
    th, tw = tex.shape
    ti = np.floor(u * TEX).astype(np.int32)
    tj = np.floor(v * TEX).astype(np.int32)
    inside = (ti >= 0) & (ti < tw) & (tj >= 0) & (tj < th)
    if shade is not None:
        inside &= shade > 0
    tv = tex[np.clip(tj, 0, th - 1), np.clip(ti, 0, tw - 1)]
    if shade is not None:
        tv = tv * (0.55 + 0.45 * shade)
    insf = inside.astype(np.float32)
    cov[y0:y1, x0:x1] = insf.reshape(ny, ss, nx, ss).mean(axis=(1, 3))
    val[y0:y1, x0:x1] = (tv * insf).reshape(ny, ss, nx, ss).mean(axis=(1, 3))
    return cov, val


# ----------------------------------------------------------------------------- camera

def _gauss_otf(shape, sigma):
    h, w = shape
    fy = np.fft.fftfreq(h)[:, None]
    fx = np.fft.rfftfreq(w)[None, :]
    return np.exp(-2 * (np.pi ** 2) * sigma ** 2 * (fx ** 2 + fy ** 2)).astype(np.float32)


def motion_psf(length, angle_rad):
    """Anti-aliased linear motion kernel (normalized), odd size."""
    L = max(1e-3, float(length))
    r = int(math.ceil(L / 2)) + 1
    n = 2 * r + 1
    sub = 8
    k = np.zeros((n * sub, n * sub), np.float32)
    ts = np.linspace(-L / 2, L / 2, max(2, int(L * sub * 2)))
    xs = (r + 0.5 + ts * math.cos(angle_rad)) * sub
    ys = (r + 0.5 + ts * math.sin(angle_rad)) * sub
    np.add.at(k, (np.clip(ys.astype(int), 0, n * sub - 1), np.clip(xs.astype(int), 0, n * sub - 1)), 1.0)
    k = k.reshape(n, sub, n, sub).sum(axis=(1, 3))
    return k / k.sum()


def _good_size(n):
    while True:
        m = n
        for f in (2, 3, 5):
            while m % f == 0:
                m //= f
        if m == 1:
            return n
        n += 1


def gauss_sep(img, sigma):
    """Separable Gaussian with reflect padding (fast path for small sigma)."""
    r = max(1, int(math.ceil(3 * sigma)))
    x = np.arange(-r, r + 1, dtype=np.float32)
    k = np.exp(-0.5 * (x / sigma) ** 2)
    k /= k.sum()
    p = np.pad(img, r, mode="reflect")
    h, w = img.shape
    tmp = np.zeros((h + 2 * r, w), np.float32)
    for i in range(2 * r + 1):
        tmp += k[i] * p[:, i:i + w]
    out = np.zeros((h, w), np.float32)
    for i in range(2 * r + 1):
        out += k[i] * tmp[i:i + h, :]
    return out


def optics_blur(img, sigma, motion_px=0.0, motion_angle=0.0):
    if motion_px <= 0.5:
        return gauss_sep(img, sigma) if sigma > 0.05 else img.astype(np.float32)
    pad = int(math.ceil(3 * sigma + motion_px / 2 + 2))
    h, w = img.shape
    ph, pw = _good_size(h + 2 * pad), _good_size(w + 2 * pad)
    p = np.pad(img, ((pad, ph - h - pad), (pad, pw - w - pad)), mode="reflect")
    F = np.fft.rfft2(p)
    if sigma > 0.05:
        F *= _gauss_otf(p.shape, sigma)
    if motion_px > 0.5:
        k = motion_psf(motion_px, motion_angle)
        kp = np.zeros(p.shape, np.float32)
        kh, kw = k.shape
        kp[:kh, :kw] = k
        kp = np.roll(kp, (-(kh // 2), -(kw // 2)), axis=(0, 1))
        F *= np.fft.rfft2(kp)
    out = np.fft.irfft2(F, s=p.shape).astype(np.float32)
    return out[pad:pad + h, pad:pad + w]


def _blur_small(img, sigma):
    return gauss_sep(img, sigma)


def glare_map(rng, kind, W, H, quad, peak):
    """Additive specular radiance over the code."""
    q = np.asarray(quad, np.float64)
    # code size scale: sqrt of the quad area (so a long, thin Code128 is not wiped out entirely)
    area = 0.5 * abs((q[2, 0] - q[0, 0]) * (q[3, 1] - q[1, 1]) - (q[3, 0] - q[1, 0]) * (q[2, 1] - q[0, 1]))
    d = 1.4 * math.sqrt(max(area, 1.0))
    a, b = rng.uniform(0.25, 0.75, size=2)
    top = q[0] + (q[1] - q[0]) * a
    bot = q[3] + (q[2] - q[3]) * a
    c = top + (bot - top) * b
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    dx, dy = xx - c[0], yy - c[1]
    ang = rng.uniform(0, np.pi)
    ca, sa = math.cos(ang), math.sin(ang)
    r1 = dx * ca + dy * sa
    r2 = -dx * sa + dy * ca
    if kind == "small":
        n = int(rng.integers(1, 3))
        out = np.zeros((H, W), np.float32)
        for i in range(n):
            if i:
                a, b = rng.uniform(0.15, 0.85, size=2)
                top = q[0] + (q[1] - q[0]) * a
                bot = q[3] + (q[2] - q[3]) * a
                c = top + (bot - top) * b
                dx, dy = xx - c[0], yy - c[1]
                r1 = dx * ca + dy * sa
                r2 = -dx * sa + dy * ca
            s1 = d * rng.uniform(0.03, 0.05)
            s2 = s1 * rng.uniform(0.5, 1.0)
            rr = (r1 / s1) ** 2 + (r2 / s2) ** 2
            out += peak * np.exp(-0.5 * rr ** 1.4)
        return out
    if kind == "large":
        s1 = d * rng.uniform(0.08, 0.12)
        s2 = s1 * rng.uniform(0.5, 1.0)
        rr = (r1 / s1) ** 2 + (r2 / s2) ** 2
        return (peak * np.exp(-0.5 * rr ** 1.3)).astype(np.float32)
    if kind == "stripe":
        wdt = d * rng.uniform(0.02, 0.045)
        mod = 1.0 + 0.15 * np.sin(r1 / max(4.0, d * 0.1))  # slight variation along the stripe
        out = peak * np.exp(-0.5 * np.abs(r2 / wdt) ** 2.5) * mod
        if rng.random() < 0.4:  # second, fainter parallel reflection (window frame)
            off = wdt * rng.uniform(3, 6)
            out += 0.5 * peak * np.exp(-0.5 * np.abs((r2 - off) / (wdt * 0.6)) ** 2.5)
        return out.astype(np.float32)
    raise ValueError(kind)


def illumination(rng, W, H, ambient, gradient, vignette):
    yy, xx = np.mgrid[0:H, 0:W].astype(np.float32)
    ang = rng.uniform(0, 2 * np.pi)
    t = ((xx - W / 2) * math.cos(ang) + (yy - H / 2) * math.sin(ang)) / (0.5 * math.hypot(W, H))
    L = 1.0 + 0.5 * gradient * t
    r2 = ((xx - W / 2) ** 2 + (yy - H / 2) ** 2) / ((W / 2) ** 2 + (H / 2) ** 2)
    L *= 1.0 - vignette * r2
    return (ambient * L).astype(np.float32)


def camera(rng, radiance_blurred, illum, glare, cond):
    """radiance_blurred: reflectance after optics. Returns uint8 image."""
    rad = radiance_blurred * illum
    if glare is not None:
        rad = rad + glare
    e = float(cond["exposure"])
    fw = float(cond["full_well_e"])
    electrons = np.maximum(rad * (e * fw), 0)
    electrons = shot_noise(rng, electrons)
    electrons += rng.standard_normal(electrons.shape).astype(np.float32) * float(cond["read_noise_e"])
    gain = min(1.0 / e, float(cond["gain_max"]))
    lin = electrons * gain / fw
    if gain > 1.5:  # high-ISO: row banding (readout), then ISP spatial NR (correlates the grain)
        lin += (rng.standard_normal((lin.shape[0], 1)).astype(np.float32) * 0.004 * gain / 4)
        lin = _blur_small(lin, 0.35 + 0.15 * min(gain, 4) / 4)
    amt = float(cond["sharpen"])
    if amt > 0:
        lin = lin + amt * (lin - _blur_small(lin, 1.2))
    lin = np.clip(lin, 0.0, 1.0)
    y = lin ** (1.0 / float(cond["gamma"]))
    img = np.clip(np.round(y * 255.0), 0, 255).astype(np.uint8)
    q = cond.get("jpeg_q")
    if q:
        buf = io.BytesIO()
        Image.fromarray(img).save(buf, format="JPEG", quality=int(q))
        img = np.asarray(Image.open(io.BytesIO(buf.getvalue())).convert("L"))
    return img


# ----------------------------------------------------------------------------- main entry

def render_sample(rng, symbology, conditions=None, size=(640, 480)):
    """Render one frame.

    rng: np.random.Generator. symbology: "qr" | "code128" (ignored when conditions["negative"]).
    conditions: dict of overrides of DEFAULTS (scalars, (lo, hi) ranges, or lists to choose from),
    typically one of CONDITIONS[...] or random_conditions(rng).
    Returns (img uint8[H, W], labels). labels = [] for negatives, else one dict:
      {"symbology", "text", "text_escaped", "gs1", "quad": [[x, y]*4] (TL, TR, BR, BL of the symbol
       without quiet zone, in the code's own frame), "module_px" (effective px per module),
       "angle_deg" (direction of the code's +x axis in the image)}
    """
    W, H = int(size[0]), int(size[1])
    cond = resolve(rng, conditions)
    negative = bool(cond["negative"])
    if symbology not in ("qr", "code128"):
        raise ValueError("symbology must be 'qr' or 'code128'")

    hard = rng.random() < float(cond["hard_negatives"])
    bg = background(rng, W, H, cond["background"], hard_negatives=hard)

    # ---- symbol
    if cond["text"] is not None:
        text = cond["text"]
        gs1 = bool(cond["gs1"]) if cond["gs1"] is not None else False
    else:
        text, meta = random_text(rng, symbology)
        gs1 = meta["gs1"]
    matrix, smeta = symbol_matrix(symbology, text, rng, gs1=gs1, ec=cond["ec"])
    if negative:
        matrix = np.zeros_like(matrix)
    qz = cond["quiet_zone"] if cond["quiet_zone"] is not None else (4 if symbology == "qr" else 10)
    tex, Wl, Hl, crect = _build_label(rng, matrix, symbology, int(qz), None if negative else text, cond)
    if negative:  # some text on the label so it is not a blank card
        im = Image.fromarray(np.clip(tex * 255, 0, 255).astype(np.uint8))
        d = ImageDraw.Draw(im)
        for _ in range(int(rng.integers(1, 6))):
            d.text((int(rng.integers(0, max(1, im.width - 40))), int(rng.integers(0, max(1, im.height - 20)))),
                   text[:24], fill=int(rng.integers(0, 80)), font=font(int(rng.integers(10, 40))))
        tex = np.asarray(im, np.float32) / 255.0

    # ---- geometry
    mp = cond["module_px"]
    if mp is None:
        lo, hi = SYMBOLOGY_MODULE_PX[symbology]
        mp = float(rng.uniform(lo, hi))
    m = float(mp)
    rot = math.radians(cond["rotation_deg"]) * (1 if rng.random() < 0.5 else -1)
    if symbology == "qr" and rng.random() < 0.5:
        rot += math.pi / 2 * int(rng.integers(0, 4))  # QR: any quarter turn
    elif symbology == "code128" and rng.random() < 0.3:
        rot += math.pi  # upside-down label
    tilt = math.radians(cond["tilt_deg"])
    tilt_axis = rng.uniform(0, 2 * math.pi)
    arc = math.radians(cond["curve_arc_deg"])
    curve_axis = int(rng.integers(0, 2))
    f = 0.75 * W
    for _ in range(12):
        g = Geometry(Wl, Hl, m, rot, tilt, tilt_axis, arc, curve_axis, f, (W / 2, H / 2))
        c = g.forward([[0, 0], [Wl, 0], [Wl, Hl], [0, Hl]])
        bw, bh = np.ptp(c[:, 0]), np.ptp(c[:, 1])
        k = min(0.94 * W / bw, 0.94 * H / bh)
        if k >= 1.0 or cond["module_px_fixed"]:
            break
        m *= k * 0.99
    # random placement inside the frame
    sx = max(0.0, (W - bw) / 2 - 2)
    sy = max(0.0, (H - bh) / 2 - 2)
    ctr = (W / 2 + rng.uniform(-sx, sx), H / 2 + rng.uniform(-sy, sy))
    g = Geometry(Wl, Hl, m, rot, tilt, tilt_axis, arc, curve_axis, f, ctr)
    cc = g.forward([[0, 0], [Wl, 0], [Wl, Hl], [0, Hl]])
    shift = np.array([0.0, 0.0])
    lo = cc.min(0)
    hi = cc.max(0)
    shift[0] = max(0, 1 - lo[0]) - max(0, hi[0] - (W - 1))
    shift[1] = max(0, 1 - lo[1]) - max(0, hi[1] - (H - 1))
    if shift.any():
        g = Geometry(Wl, Hl, m, rot, tilt, tilt_axis, arc, curve_axis, f, (ctr[0] + shift[0], ctr[1] + shift[1]))

    ss = int(min(4, max(2, math.ceil(3.0 / m))))
    cov, val = _rasterize(g, tex, W, H, ss)
    scene = bg * (1 - cov) + val

    # ---- camera
    x0, y0, x1, y1 = crect
    quad = g.forward([[x0, y0], [x1, y0], [x1, y1], [x0, y1]])
    sigma = math.hypot(float(cond["optics_sigma"]), float(cond["defocus_sigma"]))
    mang = cond["motion_angle_deg"]
    mang = rng.uniform(0, 180) if mang is None else float(mang)
    blurred = optics_blur(scene, sigma, float(cond["motion_px"]), math.radians(mang))
    illum = illumination(rng, W, H, float(cond["ambient"]), float(cond["illum_gradient"]), float(cond["vignette"]))
    glare = None
    if cond["glare"]:
        glare = glare_map(rng, cond["glare"], W, H, quad, float(cond["glare_peak"]))
    img = camera(rng, blurred, illum, glare, cond)

    if negative:
        return img, []
    top = np.linalg.norm(quad[1] - quad[0])
    left = np.linalg.norm(quad[3] - quad[0])
    nmod_x = x1 - x0
    nmod_y = y1 - y0
    mpx = float(top / nmod_x) if symbology == "code128" else float(0.5 * (top / nmod_x + left / nmod_y))
    angle = math.degrees(math.atan2(quad[1][1] - quad[0][1], quad[1][0] - quad[0][0]))
    label = {
        "symbology": symbology,
        "text": text,
        "text_escaped": escape_text(text),
        "gs1": bool(gs1),
        "quad": [[round(float(x), 2), round(float(y), 2)] for x, y in quad],
        "module_px": round(mpx, 3),
        "angle_deg": round(angle, 2),
    }
    label.update({k: v for k, v in smeta.items()})
    return img, [label]
