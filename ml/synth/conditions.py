"""Condition registry (benchmark buckets, docs/07) and a random augmentation sampler (docs/05).

CONDITIONS[name] -> dict of overrides for render.DEFAULTS. Values may be scalars, (lo, hi) ranges
(uniform) or lists (choice); they are resolved per sample with the sample's rng.
"""
from __future__ import annotations

import math

CONDITIONS = {
    "clean": {},
    # optics
    "blur-motion-2px": {"motion_px": 2.0},
    "blur-motion-5px": {"motion_px": 5.0},
    "blur-motion-8px": {"motion_px": 8.0},
    "blur-motion-12px": {"motion_px": 12.0},
    "blur-defocus-1": {"defocus_sigma": 1.0},
    "blur-defocus-2": {"defocus_sigma": 2.0},
    "blur-defocus-3": {"defocus_sigma": 3.0},
    # specular glare (additive, saturating)
    "glare-small": {"glare": "small"},
    "glare-large": {"glare": "large"},
    "glare-stripe": {"glare": "stripe", "glare_peak": (0.6, 1.6)},
    # print contrast signal
    "contrast-40%": {"contrast": 0.40},
    "contrast-25%": {"contrast": 0.25},
    "contrast-15%": {"contrast": 0.15},
    "contrast-10%": {"contrast": 0.10},
    # low light: relative exposure, photon-noise model (AE gain capped at 4x)
    "dark-0.3": {"exposure": 0.30},
    "dark-0.15": {"exposure": 0.15},
    "dark-0.08": {"exposure": 0.08},
    # small modules (QR module / Code128 narrow bar, px); never resized to fit
    "small-module-3px": {"module_px": 3.0, "module_px_fixed": True},
    "small-module-2px": {"module_px": 2.0, "module_px_fixed": True},
    "small-module-1.5px": {"module_px": 1.5, "module_px_fixed": True},
    "small-module-1.2px": {"module_px": 1.2, "module_px_fixed": True},
    # in-plane rotation N deg (random sign) + perspective tilt N/3 deg
    "angle-0": {"rotation_deg": 0.0, "tilt_deg": 0.0},
    "angle-30": {"rotation_deg": 30.0, "tilt_deg": 10.0},
    "angle-60": {"rotation_deg": 60.0, "tilt_deg": 20.0},
    # cylinder (bottle / can): label wraps 70-110 deg of arc
    "curved": {"curve_arc_deg": (70.0, 110.0), "tilt_deg": (0.0, 8.0)},
    # no code at all: false-read measurement. Mild random degradations + barcode-lookalike clutter.
    "negatives": {"negative": True, "hard_negatives": 0.6, "motion_px": [0.0, 0.0, 3.0, 8.0],
                  "exposure": [1.0, 1.0, 0.3, 0.1], "glare": [None, None, None, "large"],
                  "contrast": (0.3, 0.85)},
}

BENCH_BUCKETS = list(CONDITIONS)  # stable order: clean first, negatives last


def random_conditions(rng, size=(640, 480)):
    """Random augmentation mix following docs/05 (training data for the ML localizer).

    One or more degradations per image, by probability. Module size is log-uniform so that
    1D narrow bars go down to ~0.7 px at 160x120.
    """
    W, H = size
    c = {}
    lo = 0.7 if min(W, H) <= 160 else 1.2
    hi = max(lo * 1.5, min(W, H) / 60.0)
    c["module_px"] = float(math.exp(rng.uniform(math.log(lo), math.log(hi))))
    c["rotation_deg"] = float(rng.uniform(0, 180))
    c["tilt_deg"] = float(rng.uniform(0, 40)) if rng.random() < 0.5 else float(rng.uniform(0, 10))
    if rng.random() < 0.15:
        c["curve_arc_deg"] = float(rng.uniform(30, 110))
    if rng.random() < 0.3:
        c["motion_px"] = float(rng.uniform(0, 15) * min(1.0, W / 640 * 2))
    if rng.random() < 0.3:
        c["defocus_sigma"] = float(rng.uniform(0, 3) * min(1.0, W / 640 * 2))
    if rng.random() < 0.25:
        c["glare"] = ["small", "large", "stripe"][int(rng.integers(0, 3))]
    if rng.random() < 0.3:
        c["exposure"] = float(rng.uniform(0.05, 0.4))
    if rng.random() < 0.25:
        c["contrast"] = float(rng.uniform(0.10, 0.40))
    c["illum_gradient"] = float(rng.uniform(0, 0.8))
    if rng.random() < 0.3:
        c["jpeg_q"] = int(rng.integers(30, 91))
    c["hard_negatives"] = 0.2
    return c
