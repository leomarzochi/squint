"""Converts the Code 128 entries (and negatives) of agent C's synthetic bench set to PGM + a flat list
for `bench_decode1d synth <list>` (the C++ driver has no PNG decoder).

Usage: python3 core/decode1d/tests/synth_to_pgm.py bench/datasets/synth-quick <out_dir>
List line: bucket \t pgm_path \t hex(text) \t gs1 \t module_px \t angle_rad \t 8 quad floats  ('-' text = negative)
"""
import glob
import json
import math
import os
import sys

from PIL import Image


def main(src, out):
    os.makedirs(out, exist_ok=True)
    lines = []
    for man in sorted(glob.glob(os.path.join(src, "*", "manifest.json"))):
        bucket = os.path.basename(os.path.dirname(man))
        items = json.load(open(man))["items"]
        for it in items:
            sym = it.get("symbology")
            if sym not in ("code128", None):
                continue
            dst_dir = os.path.join(out, bucket)
            os.makedirs(dst_dir, exist_ok=True)
            dst = os.path.join(dst_dir, os.path.splitext(it["file"])[0] + ".pgm")
            if not os.path.exists(dst):
                Image.open(os.path.join(os.path.dirname(man), it["file"])).convert("L").save(dst)
            if sym is None:
                lines.append("\t".join([bucket, dst, "-", "0", "0", "0"] + ["0"] * 8))
                continue
            q = it["quad"]
            ang = math.atan2(q[1][1] - q[0][1], q[1][0] - q[0][0])
            lines.append("\t".join([bucket, dst, it["text"].encode("utf-8").hex(), str(int(bool(it.get("gs1")))),
                                    "%.3f" % it["module_px"], "%.5f" % ang] +
                                   ["%.2f" % v for p in q for v in p]))
    with open(os.path.join(out, "list.tsv"), "w") as f:
        f.write("\n".join(lines) + "\n")
    print(len(lines), "entries")


if __name__ == "__main__":
    main(sys.argv[1], sys.argv[2])
