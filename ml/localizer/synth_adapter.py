"""Adapter from agent C's ml/synth (v1.0 API) to the localizer's training samples.

Frames are rendered at 640x480 (the camera model's native scale: noise, blur and module sizes are
defined there) and box-downsampled 4x to 160x120, as the runtime does with real frames. Raises
ImportError when ml/synth is not importable, so dataset.get_generator falls back.
"""
import math
import os
import sys

import numpy as np
from PIL import Image

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
if ROOT not in sys.path:
    sys.path.insert(0, ROOT)

from ml.synth import CONDITIONS, random_conditions, render_sample  # noqa: E402

RENDER = (640, 480)


def _down(img, labels, size):
    sx, sy = size[0] / img.shape[1], size[1] / img.shape[0]
    out = np.asarray(Image.fromarray(img).resize(size, Image.BOX), np.uint8)
    labs = [{"symbology": l["symbology"], "text": l.get("text", ""),
             "quad": [[x * sx, y * sy] for x, y in l["quad"]], "module_px": float(l.get("module_px", 0)) * sx}
            for l in labels]
    return out, labs


def train_conditions(rng):
    """random_conditions() mix + wider module range (big codes too) + 12% negatives."""
    if rng.random() < 0.12:
        return None, dict(CONDITIONS["negatives"]), ["negatives"]
    c = random_conditions(rng, RENDER)
    # module px at 640x480: 1.6 .. 16 (0.4 .. 4 px at 160x120); codes shrink to fit the frame
    c["module_px"] = float(math.exp(rng.uniform(math.log(1.6), math.log(16.0))))
    names = [k for k, key in (("blur", "motion_px"), ("blur", "defocus_sigma"), ("glare", "glare"),
                              ("dark", "exposure"), ("lowcontrast", "contrast")) if key in c]
    sym = "qr" if rng.random() < 0.5 else "code128"
    return sym, c, sorted(set(names))


def synth_render(rng, symbology, conditions, size):
    """Same call shape as fallback_data.render_sample. `conditions` is a synth condition dict, or a
    bucket name from CONDITIONS, or the string "train" (random training mix)."""
    names = None
    if conditions == "train":
        symbology, conditions, names = train_conditions(rng)
    elif isinstance(conditions, str):
        conditions = CONDITIONS[conditions]
    img, labels = render_sample(rng, symbology or "qr", conditions, RENDER)
    img, labels = _down(img, labels, size)
    return img, labels, names
