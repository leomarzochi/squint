"""CLI.  From the repo root:
  python3 -m ml.synth --bench quick            -> bench/datasets/synth-quick/
  python3 -m ml.synth --bench full             -> bench/datasets/synth-full/
  python3 -m ml.synth --bench quick --contact-sheets bench/report/contact-sheets
  python3 -m ml.synth --samples 100 --out /tmp/s --size 160x120   (random training-style samples + labels.jsonl)
"""
import argparse
import json
import os
import sys

import numpy as np
from PIL import Image

from . import BENCH_BUCKETS, contact_sheet, make_bench_set, random_conditions, render_sample

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))


def main(argv=None):
    ap = argparse.ArgumentParser(prog="python3 -m ml.synth")
    ap.add_argument("--bench", choices=["quick", "full"])
    ap.add_argument("--out")
    ap.add_argument("--seed", type=int, default=20261126)
    ap.add_argument("--workers", type=int, default=None)
    ap.add_argument("--buckets", default=None, help="comma list (default: all)")
    ap.add_argument("--per-symbology", type=int, default=None)
    ap.add_argument("--contact-sheets", default=None, help="dir to write <bucket>.png contact sheets")
    ap.add_argument("--samples", type=int, default=0)
    ap.add_argument("--size", default="640x480")
    a = ap.parse_args(argv)
    if a.bench:
        out = a.out or os.path.join(ROOT, "bench", "datasets", "synth-" + a.bench)
        buckets = a.buckets.split(",") if a.buckets else None
        make_bench_set(out, a.seed, a.bench, workers=a.workers, buckets=buckets, per_symbology=a.per_symbology)
        if a.contact_sheets:
            os.makedirs(a.contact_sheets, exist_ok=True)
            for b in buckets or BENCH_BUCKETS:
                contact_sheet(os.path.join(out, b), os.path.join(a.contact_sheets, b + ".png"))
            print("contact sheets in", a.contact_sheets)
        return 0
    if a.samples:
        W, H = map(int, a.size.lower().split("x"))
        out = a.out or "synth-samples"
        os.makedirs(out, exist_ok=True)
        rng = np.random.default_rng(a.seed)
        with open(os.path.join(out, "labels.jsonl"), "w") as f:
            for i in range(a.samples):
                sym = ("qr", "code128")[int(rng.integers(0, 2))]
                cond = random_conditions(rng, (W, H))
                img, labels = render_sample(rng, sym, cond, size=(W, H))
                name = "%06d.png" % i
                Image.fromarray(img).save(os.path.join(out, name))
                f.write(json.dumps({"file": name, "conditions": cond, "labels": labels}) + "\n")
        return 0
    ap.print_help()
    return 1


if __name__ == "__main__":
    sys.exit(main())
