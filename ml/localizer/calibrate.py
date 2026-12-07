"""Component-level FP calibration (agent R; reproduces agent K's wave-3 fit, which lived in scratch scripts).

The C++ post-processing (core/ml/localizer.cpp localizerPostprocess) drops a component when the logistic
P(code | features) < minCalibrated. This script refits the 9 weights + bias for a new model:
  1. int32 heads of the exact int8 graph: `ml_dump images.npy heads.bin` (core/ml tool) per cache;
  2. components + features exactly as the C++ (cell threshold, 8-connected flood fill, same moments);
  3. label = component is a true region (>= 30% of its quad on a GT code, evaluate.py rule);
  4. L2-regularized logistic regression (Newton), components with score >= min_score only.

  python3 calibrate.py --model model_v2.json --ml-dump ../../build/R-native/core/ml/ml_dump \
      --data val_syn,train_neg_s0 --out ../runs/v2/calib.json
Score, peak and kind_prob weights are kept >= 0 (monotone filter). Writes {"w": [9 feature weights], "b": bias, "features": [...]} for export.py --calib.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import subprocess
import tempfile

import numpy as np

from dataset import DATA_DIR, load_cache
from evaluate import match_sample

GH, GW, C, STRIDE = 15, 20, 8, 8
FEATURES = ["score", "peak", "log_cells", "kind_frac", "kind_prob", "aspect_min4", "orient_mag_min1.5",
            "orient_coh", "is2d"]


def heads_for(name, ml_dump, head_scale):
    path = os.path.join(DATA_DIR, name, "images.npy")
    with tempfile.TemporaryDirectory() as td:
        out = os.path.join(td, "h.bin")
        subprocess.run([ml_dump, path, out], check=True, stdout=subprocess.DEVNULL)
        h = np.fromfile(out, "<i4").reshape(-1, GH, GW, C)
    return h[..., :5].astype(np.float64) * np.asarray(head_scale[:5])[None, None, None]


def components(head, cell_thr):
    """Mirror of localizerPostprocess (C++), returns [(quad, score, features)]."""
    l = head[..., :3]
    m = l.max(-1, keepdims=True)
    e = np.exp(l - m)
    p = e / e.sum(-1, keepdims=True)
    pc, p1, p2 = 1.0 - p[..., 0], p[..., 1], p[..., 2]
    s2, c2 = head[..., 3], head[..., 4]
    lab = -np.ones((GH, GW), np.int32)
    out = []
    n = 0
    for seed in range(GH * GW):
        sy0, sx0 = divmod(seed, GW)
        if lab[sy0, sx0] >= 0 or not (pc[sy0, sx0] > cell_thr):
            continue
        stack = [(sy0, sx0)]
        lab[sy0, sx0] = n
        sw = swx = swy = swxx = swyy = swxy = sp1 = sp2 = ss = sc = smag = wmax = 0.0
        cells = 0
        while stack:
            cy, cx = stack.pop()
            w = pc[cy, cx]
            x, y = (cx + 0.5) * STRIDE, (cy + 0.5) * STRIDE
            sw += w; swx += w * x; swy += w * y; swxx += w * x * x; swyy += w * y * y; swxy += w * x * y
            sp1 += p1[cy, cx]; sp2 += p2[cy, cx]; ss += w * s2[cy, cx]; sc += w * c2[cy, cx]
            smag += w * math.hypot(s2[cy, cx], c2[cy, cx])
            wmax = max(wmax, w)
            cells += 1
            for dy in (-1, 0, 1):
                for dx in (-1, 0, 1):
                    yy, xx = cy + dy, cx + dx
                    if 0 <= yy < GH and 0 <= xx < GW and lab[yy, xx] < 0 and pc[yy, xx] > cell_thr:
                        lab[yy, xx] = n
                        stack.append((yy, xx))
        n += 1
        score = sw / cells
        kind = 1 if sp1 >= sp2 else 2
        mx, my = swx / sw, swy / sw
        sxx, syy, sxy = swxx / sw - mx * mx, swyy / sw - my * my, swxy / sw - mx * my
        if kind == 1:
            th = 0.5 * math.atan2(ss, sc)
        else:
            tr, det = sxx + syy, sxx * syy - sxy * sxy
            disc = math.sqrt(max(tr * tr / 4 - det, 0.0))
            l1, l2 = tr / 2 + disc, tr / 2 - disc
            th = 0.5 * math.atan2(2 * sxy, sxx - syy) if l1 > 1.3 * l2 + 1e-6 else 0.0
        ux, uy = math.cos(th), math.sin(th)
        vx, vy = -uy, ux
        var_u = sxx * ux * ux + 2 * sxy * ux * uy + syy * uy * uy
        var_v = sxx * vx * vx + 2 * sxy * vx * vy + syy * vy * vy
        hu = 0.5 * math.sqrt(12 * max(var_u, 0.0) + 64)
        hv = 0.5 * math.sqrt(12 * max(var_v, 0.0) + 64)
        quad = [(mx + su * hu * ux + sv * hv * vx, my + su * hu * uy + sv * hv * vy)
                for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1))]
        kf = max(sp1, sp2) / max(sp1 + sp2, 1e-12)
        kp = (sp1 if kind == 1 else sp2) / cells
        asp = max(hu, hv) / min(hu, hv)
        coh = math.hypot(ss, sc) / max(smag, 1e-9)
        f = [score, wmax, math.log(max(cells, 1)), kf, kp, min(asp, 4.0), min(smag / sw, 1.5), coh,
             1.0 if kind == 2 else 0.0]
        out.append((quad, score, f))
    return out


def dataset_rows(name, ml_dump, head_scale, cell_thr, min_score):
    _, _, _, meta = load_cache(name)
    heads = heads_for(name, ml_dump, head_scale)
    X, y = [], []
    for h, s in zip(heads, meta["samples"]):
        comps = [c for c in components(h, cell_thr) if c[1] >= min_score]
        if not comps:
            continue
        cres, _ = match_sample([{"quad": q, "score": sc} for q, sc, _ in comps], s["labels"])
        for (_, _, f), (_, ok) in zip(comps, cres):
            X.append(f)
            y.append(1.0 if ok else 0.0)
    return np.asarray(X), np.asarray(y)


def fit_logistic(X, y, l2=1e-3, iters=50):
    A = np.hstack([X, np.ones((len(X), 1))])
    w = np.zeros(A.shape[1])
    R = l2 * np.eye(A.shape[1]); R[-1, -1] = 0
    for _ in range(iters):
        z = np.clip(A @ w, -30, 30)
        p = 1 / (1 + np.exp(-z))
        g = A.T @ (p - y) + R @ w
        H = (A * (p * (1 - p))[:, None]).T @ A + R
        step = np.linalg.solve(H, g)
        w -= step
        if np.abs(step).max() < 1e-8:
            break
    return w[:-1], w[-1]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", required=True, help="model_vN.json (head scales, cell threshold, min score)")
    ap.add_argument("--ml-dump", required=True)
    ap.add_argument("--data", default="val_syn")
    ap.add_argument("--min-score", type=float, default=None)
    ap.add_argument("--out", required=True)
    a = ap.parse_args()
    meta = json.load(open(a.model))
    hs = meta["layers"][-1]["head_scale"]
    ct = meta["cell_threshold"]
    ms = meta["default_min_score"] if a.min_score is None else a.min_score
    Xs, ys = [], []
    for name in a.data.split(","):
        X, y = dataset_rows(name, a.ml_dump, hs, ct, ms)
        print("%s: %d components, %d true" % (name, len(y), int(y.sum())), flush=True)
        Xs.append(X); ys.append(y)
    X, y = np.vstack(Xs), np.concatenate(ys)
    # monotone in score / peak / kind prob (a more confident CNN must never lower P(code)): features whose
    # free fit goes negative (collinearity, e.g. score vs kind_prob) are pinned to 0 and the rest refit
    keep = list(range(X.shape[1]))
    while True:
        w_, b = fit_logistic(X[:, keep], y)
        w = np.zeros(X.shape[1]); w[keep] = w_
        bad = [i for i in (0, 1, 4) if i in keep and w[i] < 0]
        if not bad:
            break
        keep.remove(bad[0])
    p = 1 / (1 + np.exp(-(X @ w + b)))
    for t in (0.02, 0.05, 0.1, 0.2):
        keep = p >= t
        print("thr %.2f: keeps %.1f%% of true, %.1f%% of false" % (t, 100 * keep[y > 0].mean(), 100 * keep[y == 0].mean()))
    res = {"features": FEATURES, "w": [float(v) for v in w], "b": float(b), "data": a.data, "min_score": ms,
           "cell_threshold": ct, "n": int(len(y)), "n_true": int(y.sum())}
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w") as f:
        json.dump(res, f, indent=1)
    print(json.dumps(res))


if __name__ == "__main__":
    main()
