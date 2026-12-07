"""fp32 vs int8 report. Operating point (score threshold for <= 0.5 FP/frame at cell threshold 0.25) is
picked on ml/data/val_syn (synth, own seeds) per model, then applied unchanged to eval_fb (fallback
generator) and bench_synth-quick (agent C's hold-out bench set, never trained on).

  python3 final_eval.py --run v1 > ../runs/v1/final_eval.md
"""
import argparse
import json
import os

import numpy as np

from dataset import load_cache
from evaluate import at_threshold, collect, pick_threshold, run_fp32, run_int8
from train import RUNS

HERE = os.path.dirname(os.path.abspath(__file__))
ORDER = ["clean", "blur", "glare", "dark", "small", "contrast", "angle", "curved", "negatives", "all"]


def table(per, keys):
    out = ["| condition | frames | GT | recall | FP/frame |", "|---|---|---|---|---|"]
    for c in keys:
        if c in per:
            d = per[c]
            out.append("| %s | %d | %d | %s | %.3f |" % (c, d["frames"], d["gt"],
                       ("%.1f%%" % (100 * d["recall"])) if d["gt"] else "-", d["fp_per_frame"]))
    return "\n".join(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default="v1")
    ap.add_argument("--cell-thr", type=float, default=0.25)
    ap.add_argument("--version", type=int, default=1)
    a = ap.parse_args()
    ct = a.cell_thr
    models = {"fp32": lambda im: run_fp32(os.path.join(RUNS, a.run, "fp32.pt"), im),
              "int8": lambda im: run_int8(os.path.join(HERE, "model_v%d.json" % a.version), im)}
    res = {}
    for name, fn in models.items():
        im, _, _, meta = load_cache("val_syn")
        thr = pick_threshold(collect(fn(im), meta, ct), 0.5)
        r = {"threshold": thr}
        for data in ("val_syn", "eval_fb", "bench_synth-quick"):
            im, _, _, meta = load_cache(data)
            outs = fn(im)
            r[data] = at_threshold(collect(outs, meta, ct), thr)
            if data.startswith("bench"):
                r[data + "/bucket"] = at_threshold(collect(outs, meta, ct, by_bucket=True), thr)
        res[name] = r
    print("# %s localizer eval" % a.run + " (cell threshold %.2f; score threshold from val_syn: fp32 %.3f, int8 %.3f)\n" % (
        ct, res["fp32"]["threshold"], res["int8"]["threshold"]))
    for data in ("val_syn", "eval_fb", "bench_synth-quick"):
        print("## %s\n" % data)
        keys = sorted(set(res["fp32"][data]) | set(res["int8"][data]), key=lambda k: ORDER.index(k) if k in ORDER else 99)
        print("| condition | GT | recall fp32 | recall int8 | FP/frame fp32 | FP/frame int8 |\n|---|---|---|---|---|---|")
        for k in keys:
            f, q = res["fp32"][data].get(k), res["int8"][data].get(k)
            if f is None or q is None:
                continue
            rec = lambda d: ("%.1f%%" % (100 * d["recall"])) if d["gt"] else "-"
            print("| %s | %d | %s | %s | %.3f | %.3f |" % (k, f["gt"], rec(f), rec(q), f["fp_per_frame"], q["fp_per_frame"]))
        print()
    print("## bench_synth-quick per bucket\n")
    b32, b8 = res["fp32"]["bench_synth-quick/bucket"], res["int8"]["bench_synth-quick/bucket"]
    print("| bucket | recall fp32 | recall int8 | FP/frame fp32 | FP/frame int8 |\n|---|---|---|---|---|")
    for k in sorted(b32):
        f, q = b32[k], b8[k]
        rec = lambda d: ("%.1f%%" % (100 * d["recall"])) if d["gt"] else "-"
        print("| %s | %s | %s | %.3f | %.3f |" % (k, rec(f), rec(q), f["fp_per_frame"], q["fp_per_frame"]))
    with open(os.path.join(RUNS, a.run, "final_eval.json"), "w") as fh:
        json.dump(res, fh, indent=1)


if __name__ == "__main__":
    main()
