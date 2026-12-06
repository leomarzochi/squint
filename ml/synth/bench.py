"""Fixed-seed benchmark sets (docs/07) and contact sheets.

make_bench_set(out_dir, seed, suite="quick") writes
  out_dir/suite.json                       {"suite", "seed", "size", "buckets": [...], "count"}
  out_dir/<bucket>/manifest.json           {"bucket", "conditions", "items": [
        {"file": "qr_0000.png", "symbology": "qr"|"code128"|null, "text": str|null,
         "text_escaped": str|null, "quad": [[x,y]*4]|null, "module_px": float|null, ...}]}
  out_dir/<bucket>/*.png                   8-bit grayscale frames (640x480)
Every image's rng is SeedSequence([seed, crc32(bucket), symbology_id, index]) -> the set is
bit-identical regardless of worker count or bucket subset.
"""
from __future__ import annotations

import json
import os
import time
import zlib
from concurrent.futures import ProcessPoolExecutor

import numpy as np
from PIL import Image

from .conditions import BENCH_BUCKETS, CONDITIONS
from .render import render_sample

SUITES = {"quick": 38, "full": 185}  # images per symbology per bucket (27 buckets x 2 -> ~2k / ~10k)
SIZE = (640, 480)
_SYM_ID = {"qr": 1, "code128": 2}


def _jsonable(c):
    return {k: (list(v) if isinstance(v, tuple) else v) for k, v in c.items()}


def _job(args):
    out_dir, seed, bucket, sym, idx = args
    ss = np.random.SeedSequence([seed, zlib.crc32(bucket.encode()), _SYM_ID[sym], idx])
    rng = np.random.default_rng(ss)
    img, labels = render_sample(rng, sym, CONDITIONS[bucket], size=SIZE)
    name = "%s_%04d.png" % ("neg" if bucket == "negatives" else sym, idx if bucket != "negatives" else idx + (0 if sym == "qr" else 100000))
    Image.fromarray(img).save(os.path.join(out_dir, bucket, name), compress_level=1)
    if labels:
        lab = labels[0]
        item = {"file": name, **lab}
    else:
        item = {"file": name, "symbology": None, "text": None, "text_escaped": None, "quad": None, "module_px": None}
    return bucket, item


def make_bench_set(out_dir, seed=20261126, suite="quick", workers=None, buckets=None, per_symbology=None, verbose=True):
    n = per_symbology or SUITES[suite]
    buckets = buckets or BENCH_BUCKETS
    os.makedirs(out_dir, exist_ok=True)
    jobs = []
    for b in buckets:
        os.makedirs(os.path.join(out_dir, b), exist_ok=True)
        for sym in ("qr", "code128"):
            for i in range(n):
                jobs.append((out_dir, int(seed), b, sym, i))
    t0 = time.time()
    items = {b: [] for b in buckets}
    workers = workers or os.cpu_count() or 4
    with ProcessPoolExecutor(max_workers=workers) as ex:
        for k, (b, item) in enumerate(ex.map(_job, jobs, chunksize=8)):
            items[b].append(item)
            if verbose and (k + 1) % 250 == 0:
                print("  %d/%d images (%.0fs)" % (k + 1, len(jobs), time.time() - t0), flush=True)
    for b in buckets:
        items[b].sort(key=lambda it: it["file"])
        with open(os.path.join(out_dir, b, "manifest.json"), "w") as f:
            json.dump({"bucket": b, "conditions": _jsonable(CONDITIONS[b]), "items": items[b]}, f, indent=1)
    meta = {"suite": suite, "seed": int(seed), "size": list(SIZE), "buckets": list(buckets),
            "per_symbology": n, "count": len(jobs), "generator": "ml/synth", "seconds": round(time.time() - t0, 1)}
    with open(os.path.join(out_dir, "suite.json"), "w") as f:
        json.dump(meta, f, indent=1)
    if verbose:
        print("wrote %d images to %s in %.1fs" % (len(jobs), out_dir, time.time() - t0))
    return meta


def contact_sheet(bucket_dir, out_png, n_full=4, n_crop=8, crop=200):
    """Top row: full frames at 1/2 scale. Below: native-resolution crops around the code (QR and Code128)."""
    with open(os.path.join(bucket_dir, "manifest.json")) as f:
        man = json.load(f)
    items = man["items"]
    qr = [it for it in items if it["symbology"] == "qr"]
    c1 = [it for it in items if it["symbology"] == "code128"]
    neg = [it for it in items if it["symbology"] is None]
    pick_full = (qr[:n_full // 2] + c1[:n_full // 2]) if (qr or c1) else neg[:n_full]
    pick_crop = (qr[n_full // 2:n_full // 2 + n_crop // 2] + c1[n_full // 2:n_full // 2 + n_crop // 2]) if (qr or c1) else neg[n_full:n_full + n_crop]
    fw, fh = SIZE[0] // 2, SIZE[1] // 2
    cols = 4
    rows_crop = (len(pick_crop) + cols - 1) // cols
    sheet = Image.new("L", (cols * max(fw, crop * 2) + 5 * cols, fh + rows_crop * crop * 2 // 1 + 10 + 5 * rows_crop), 128)
    cw = max(fw, crop * 2) + 5
    for i, it in enumerate(pick_full):
        im = Image.open(os.path.join(bucket_dir, it["file"])).convert("L").resize((fw, fh), Image.BILINEAR)
        sheet.paste(im, (i * cw, 0))
    y0 = fh + 10
    for i, it in enumerate(pick_crop):
        im = Image.open(os.path.join(bucket_dir, it["file"])).convert("L")
        a = np.asarray(im)
        if it["quad"]:
            q = np.array(it["quad"])
            cx, cy = q.mean(0)
        else:
            cx, cy = a.shape[1] / 2, a.shape[0] / 2
        x0 = int(np.clip(cx - crop / 2, 0, a.shape[1] - crop))
        y0c = int(np.clip(cy - crop / 2, 0, a.shape[0] - crop))
        c = Image.fromarray(a[y0c:y0c + crop, x0:x0 + crop]).resize((crop * 2, crop * 2), Image.NEAREST)
        r, k = divmod(i, cols)
        sheet.paste(c, (k * cw, y0 + r * (crop * 2 + 5)))
    sheet.save(out_png, optimize=True)
    return out_png
