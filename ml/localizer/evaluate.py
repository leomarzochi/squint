"""Recall of code regions at a fixed false-positive rate (≤ 0.5 FP / frame), per condition.

A candidate is a true detection if ≥ 30% of its area lies on a code; a GT code is recalled if one
candidate covers ≥ 50% of its visible area. GT codes with < 30% (or < 12 px²) visible area are
don't-care. One global score threshold is picked on the whole eval set (positives + negatives) so
that FP/frame ≤ 0.5; per-condition recall/FP are reported at that threshold.

  python3 evaluate.py --ckpt ../runs/v1/fp32.pt --data eval_fb          (fp32)
  python3 evaluate.py --qmodel model_v1.json --data eval_fb             (int8 reference_infer)
"""
from __future__ import annotations

import argparse
import json

import numpy as np
from PIL import Image, ImageDraw

from postprocess import candidates

W, H, SS = 160, 120, 2


def poly_mask(q):
    m = Image.new("L", (W * SS, H * SS), 0)
    ImageDraw.Draw(m).polygon([(float(x) * SS, float(y) * SS) for x, y in q], fill=1)
    return np.asarray(m, bool)


def full_area(q):
    q = np.asarray(q)
    x, y = q[:, 0], q[:, 1]
    return 0.5 * abs(np.dot(x, np.roll(y, 1)) - np.dot(y, np.roll(x, 1))) * SS * SS


def match_sample(cands, labels):
    """Returns per-candidate (score, is_tp_region) and per-GT list of (best score covering it) or None (don't care)."""
    gts = []
    for l in labels:
        m = poly_mask(l["quad"])
        vis = m.sum()
        fa = full_area(l["quad"])
        care = vis >= 0.3 * fa and vis >= 12 * SS * SS
        gts.append((m, vis, care))
    cres, gbest = [], [(-1.0 if g[2] else None) for g in gts]
    for c in cands:
        cm = poly_mask(c["quad"])
        ca = max(cm.sum(), 1)
        on_code = False
        for gi, (gm, vis, care) in enumerate(gts):
            inter = (cm & gm).sum()
            if inter >= 0.3 * ca:
                on_code = True
            if care and vis > 0 and inter >= 0.5 * vis:
                gbest[gi] = max(gbest[gi], c["score"])
        cres.append((c["score"], on_code))
    return cres, gbest


def collect(outputs, meta, cell_thr=0.5, by_bucket=False):
    rows = []
    for out, s in zip(outputs, meta["samples"]):
        cands = candidates(out, cell_thr=cell_thr)
        cres, gbest = match_sample(cands, s["labels"])
        cond = "negatives" if s["symbology"] is None else (s["conditions"][0] if s["conditions"] else "clean")
        if by_bucket and s.get("bucket"):
            cond = s["bucket"]
        rows.append((cond, cres, gbest, s))
    return rows


def at_threshold(rows, thr):
    per = {}
    for cond, cres, gbest, s in rows:
        d = per.setdefault(cond, {"frames": 0, "fp": 0, "gt": 0, "tp": 0})
        d["frames"] += 1
        d["fp"] += sum(1 for sc, ok in cres if sc >= thr and not ok)
        for g in gbest:
            if g is not None:
                d["gt"] += 1
                d["tp"] += int(g >= thr)
    tot = {"frames": 0, "fp": 0, "gt": 0, "tp": 0}
    for d in per.values():
        for k in tot:
            tot[k] += d[k]
    per["all"] = tot
    for d in per.values():
        d["recall"] = d["tp"] / max(d["gt"], 1)
        d["fp_per_frame"] = d["fp"] / max(d["frames"], 1)
    return per


def pick_threshold(rows, max_fp=0.5):
    scores = sorted({sc for _, cres, _, _ in rows for sc, _ in cres})
    best = 1.01
    for t in [0.0] + scores:
        r = at_threshold(rows, t)["all"]
        if r["fp_per_frame"] <= max_fp:
            best = t
            break
    return best


def report(outputs, meta, label, max_fp=0.5, cell_thr=0.5, by_bucket=False, thr=None):
    rows = collect(outputs, meta, cell_thr, by_bucket)
    if thr is None:
        thr = pick_threshold(rows, max_fp)
    per = at_threshold(rows, thr)
    lines = ["%s: score threshold %.3f (global FP/frame <= %.2f), cell_thr %.2f" % (label, thr, max_fp, cell_thr),
             "| condition | frames | GT | recall | FP/frame |", "|---|---|---|---|---|"]
    order = ["clean", "blur", "glare", "dark", "small", "negatives", "all"]
    for c in order + sorted(k for k in per if k not in order):
        if c in per:
            d = per[c]
            lines.append("| %s | %d | %d | %s | %.3f |" % (c, d["frames"], d["gt"],
                         ("%.1f%%" % (100 * d["recall"])) if d["gt"] else "-", d["fp_per_frame"]))
    return "\n".join(lines), per, thr


def run_fp32(ckpt, imgs, bs=128):
    import torch
    from model import LocalizerNet
    net = LocalizerNet(); net.load_state_dict(torch.load(ckpt)["model"]); net.eval()
    outs = []
    with torch.no_grad():
        for i in range(0, len(imgs), bs):
            x = torch.from_numpy(np.asarray(imgs[i:i + bs], np.float32))[:, None]
            outs.append(net(x).numpy())
    return np.concatenate(outs)


def run_int8(qmodel, imgs):
    from reference_infer import QModel
    qm = QModel.load(qmodel)
    return np.stack([qm.dequant_head(qm.run(np.asarray(im, np.uint8))) for im in imgs])


if __name__ == "__main__":
    from dataset import load_cache
    ap = argparse.ArgumentParser()
    ap.add_argument("--ckpt", default="")
    ap.add_argument("--qmodel", default="")
    ap.add_argument("--data", default="eval_fb")
    ap.add_argument("--cell-thr", type=float, default=0.5)
    ap.add_argument("--out", default="")
    ap.add_argument("--by-bucket", action="store_true")
    ap.add_argument("--thr", type=float, default=None, help="fixed score threshold instead of the FP<=0.5 pick")
    a = ap.parse_args()
    imgs, _, _, meta = load_cache(a.data)
    if a.ckpt and a.qmodel:
        raise SystemExit("one of --ckpt / --qmodel")
    if a.ckpt:
        outs, label = run_fp32(a.ckpt, imgs), "fp32 " + a.ckpt
    else:
        outs, label = run_int8(a.qmodel, imgs), "int8 " + a.qmodel
    txt, per, thr = report(outs, meta, label + " on " + a.data, cell_thr=a.cell_thr,
                           by_bucket=a.by_bucket, thr=a.thr)
    print(txt)
    if a.out:
        with open(a.out, "w") as f:
            json.dump({"label": label, "data": a.data, "threshold": thr, "per": per}, f, indent=1)
