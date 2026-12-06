"""Data for the localizer: sample generation (ml/synth or fallback), cell labels, caches, datasets.

Cell labels on the stride-8 grid (15x20 for a 160x120 input):
  cls  : 0 none, 1 = 1D, 2 = 2D, -1 = ignore (0 < coverage < 30%, i.e. code borders)
         a cell is positive when > 30% of it is inside a code quad; the cell holding the code
         centre is always positive so tiny codes get at least one positive cell.
  ori  : (sin2θ, cos2θ) of the 1D scan direction, only meaningful where cls == 1.

Cache layout (ml/data/<name>/, gitignored): images.npy uint8 [N,120,160], cls.npy int8 [N,15,20],
ori.npy float16 [N,2,15,20], meta.json (per-sample conditions + label quads).
"""
from __future__ import annotations

import json
import math
import os
import sys
from multiprocessing import Pool

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
ML_DIR = os.path.dirname(HERE)
DATA_DIR = os.path.join(ML_DIR, "data")
STRIDE = 8
IN_W, IN_H = 160, 120
GW, GH = IN_W // STRIDE, IN_H // STRIDE
EVAL_CONDITIONS = ("clean", "blur", "glare", "dark", "small")


# ----------------------------------------------------------------------------- generator selection
def get_generator(prefer="auto"):
    """Returns (name, render_fn). render_fn(rng, symbology, conditions, size) -> (img, labels)."""
    if prefer in ("auto", "synth"):
        try:
            sys.path.insert(0, HERE)
            from synth_adapter import synth_render  # noqa
            return "ml/synth", synth_render
        except Exception as e:  # noqa
            if prefer == "synth":
                raise
    sys.path.insert(0, HERE)
    from fallback_data import render_sample
    return "fallback", render_sample


def sym_class(s):
    s = (s or "").lower()
    return 2 if s in ("qr", "qrcode", "qr_code", "datamatrix", "matrix2d", "2d") else 1


# ----------------------------------------------------------------------------- labels
def cell_labels(labels, w=IN_W, h=IN_H, ss=2):
    gw, gh = w // STRIDE, h // STRIDE
    cov = np.zeros((3, gh, gw), np.float32)
    ori = np.zeros((2, gh, gw), np.float32)
    best = np.zeros((gh, gw), np.float32)
    force = np.zeros((gh, gw), np.int8)
    for lab in labels:
        q = np.asarray(lab["quad"], np.float64)
        c = sym_class(lab["symbology"])
        m = Image.new("L", (w * ss, h * ss), 0)
        ImageDraw.Draw(m).polygon([(float(x) * ss, float(y) * ss) for x, y in q], fill=255)
        a = np.asarray(m, np.float32) / 255.0
        cv = a.reshape(gh, STRIDE * ss, gw, STRIDE * ss).mean(axis=(1, 3))
        cov[c] = np.maximum(cov[c], cv)
        ctr = q.mean(axis=0)
        cx, cy = int(np.clip(ctr[0] // STRIDE, 0, gw - 1)), int(np.clip(ctr[1] // STRIDE, 0, gh - 1))
        force[cy, cx] = c
        if c == 1:
            d = (q[1] - q[0]) + (q[2] - q[3])
            th = math.atan2(d[1], d[0])
            upd = cv > best
            ori[0][upd] = math.sin(2 * th)
            ori[1][upd] = math.cos(2 * th)
            best = np.maximum(best, cv)
    pos = np.maximum(cov[1], cov[2])
    cls = np.where(cov[2] >= cov[1], 2, 1).astype(np.int8)
    cls = np.where(pos > 0.30, cls, np.where(pos > 0.0, -1, 0)).astype(np.int8)
    cls = np.where(force > 0, force, cls).astype(np.int8)
    return cls, ori


# ----------------------------------------------------------------------------- sampling plans
def train_plan(rng):
    r = rng.random()
    sym = None if r < 0.15 else ("qr" if r < 0.575 else "code128")
    conds = [c for c, p in (("blur", 0.3), ("glare", 0.25), ("dark", 0.25), ("small", 0.25), ("lowcontrast", 0.15))
             if rng.random() < p]
    return sym, conds


def _gen_one(args):
    seed, gen_pref, plan = args
    name, render = get_generator(gen_pref)
    rng = np.random.default_rng(seed)
    if name == "ml/synth":
        if plan is None:
            img, labels, conds = render(rng, None, "train", (IN_W, IN_H))
            sym = labels[0]["symbology"] if labels else None
        else:
            sym, bucket = plan
            img, labels, _ = render(rng, sym, bucket, (IN_W, IN_H))
            conds = [bucket]
    else:
        if plan is None:
            sym, conds = train_plan(rng)
        else:
            sym, conds = plan
        img, labels = render(rng, sym, conds, (IN_W, IN_H))
    if img.shape != (IN_H, IN_W):
        sx, sy = IN_W / img.shape[1], IN_H / img.shape[0]
        img = np.asarray(Image.fromarray(img).resize((IN_W, IN_H), Image.BOX))
        for l in labels:
            l["quad"] = [[x * sx, y * sy] for x, y in l["quad"]]
            if l.get("module_px"):
                l["module_px"] = float(l["module_px"]) * sx
    cls, ori = cell_labels(labels)
    meta = {"seed": int(seed), "symbology": sym, "conditions": list(conds),
            "labels": [{"symbology": l["symbology"], "quad": [[float(a) for a in p] for p in l["quad"]],
                        "module_px": float(l.get("module_px") or 0)} for l in labels]}
    return img, cls, ori.astype(np.float16), meta


def build_cache(name, n, base_seed, plans=None, gen_pref="auto", procs=8):
    out = os.path.join(DATA_DIR, name)
    os.makedirs(out, exist_ok=True)
    gname, _ = get_generator(gen_pref)
    imgs = np.lib.format.open_memmap(os.path.join(out, "images.npy"), "w+", np.uint8, (n, IN_H, IN_W))
    clss = np.zeros((n, GH, GW), np.int8)
    oris = np.zeros((n, 2, GH, GW), np.float16)
    metas = []
    args = [(base_seed * 1_000_003 + i, gen_pref, None if plans is None else plans[i]) for i in range(n)]
    with Pool(procs) as pool:
        for i, (img, cls, ori, meta) in enumerate(pool.imap(_gen_one, args, chunksize=16)):
            imgs[i], clss[i], oris[i] = img, cls, ori
            metas.append(meta)
            if (i + 1) % 5000 == 0:
                print("  %s: %d/%d" % (name, i + 1, n), flush=True)
    imgs.flush()
    np.save(os.path.join(out, "cls.npy"), clss)
    np.save(os.path.join(out, "ori.npy"), oris)
    with open(os.path.join(out, "meta.json"), "w") as f:
        json.dump({"generator": gname, "n": n, "base_seed": base_seed, "samples": metas}, f)
    print("cache %s: %d samples from %s" % (name, n, gname), flush=True)


def eval_plans(n_per):
    plans = []
    for c in EVAL_CONDITIONS:
        conds = [] if c == "clean" else [c]
        for i in range(n_per):
            plans.append(("qr" if i % 2 == 0 else "code128", conds))
    for i in range(n_per):  # negatives across conditions
        c = EVAL_CONDITIONS[i % len(EVAL_CONDITIONS)]
        plans.append((None, [] if c == "clean" else [c]))
    return plans


BENCH_GROUPS = (("blur", "blur-"), ("glare", "glare-"), ("dark", "dark-"), ("small", "small-module-"),
                ("contrast", "contrast-"), ("angle", "angle-"), ("curved", "curved"), ("clean", "clean"),
                ("negatives", "negatives"))


def import_bench(bench_dir, name):
    """bench/datasets/<suite>/<bucket>/manifest.json (640x480 PNG + quads) -> eval cache at 160x120.
    Hold-out only: never used for training."""
    with open(os.path.join(bench_dir, "suite.json")) as f:
        suite = json.load(f)
    items = []
    for b in suite["buckets"]:
        with open(os.path.join(bench_dir, b, "manifest.json")) as f:
            man = json.load(f)
        group = next(g for g, p in BENCH_GROUPS if b.startswith(p))
        for it in man["items"]:
            items.append((b, group, it))
    out = os.path.join(DATA_DIR, name)
    os.makedirs(out, exist_ok=True)
    n = len(items)
    imgs = np.zeros((n, IN_H, IN_W), np.uint8)
    clss = np.zeros((n, GH, GW), np.int8)
    oris = np.zeros((n, 2, GH, GW), np.float16)
    metas = []
    for i, (b, group, it) in enumerate(items):
        im = Image.open(os.path.join(bench_dir, b, it["file"])).convert("L")
        sx, sy = IN_W / im.size[0], IN_H / im.size[1]
        imgs[i] = np.asarray(im.resize((IN_W, IN_H), Image.BOX))
        labels = [] if group == "negatives" or "quad" not in it else [
            {"symbology": it["symbology"], "quad": [[x * sx, y * sy] for x, y in it["quad"]],
             "module_px": float(it.get("module_px", 0)) * sx}]
        c, o = cell_labels(labels)
        clss[i], oris[i] = c, o
        metas.append({"symbology": None if not labels else it["symbology"], "conditions": [group], "bucket": b,
                      "file": b + "/" + it["file"], "labels": labels})
    np.save(os.path.join(out, "images.npy"), imgs)
    np.save(os.path.join(out, "cls.npy"), clss)
    np.save(os.path.join(out, "ori.npy"), oris)
    with open(os.path.join(out, "meta.json"), "w") as f:
        json.dump({"generator": "bench:" + bench_dir, "n": n, "samples": metas}, f)
    print("imported %d bench frames -> %s" % (n, name))


def load_cache(name):
    d = os.path.join(DATA_DIR, name)
    imgs = np.load(os.path.join(d, "images.npy"), mmap_mode="r")
    cls = np.load(os.path.join(d, "cls.npy"))
    ori = np.load(os.path.join(d, "ori.npy"))
    with open(os.path.join(d, "meta.json")) as f:
        meta = json.load(f)
    return imgs, cls, ori, meta


# ----------------------------------------------------------------------------- torch datasets
try:
    import torch
    from torch.utils.data import Dataset, IterableDataset

    class CachedDataset(Dataset):
        """Cached samples + label-consistent flips/rot180 + photometric jitter."""

        def __init__(self, names, augment=True):
            self.parts = [load_cache(n) for n in names]
            self.index = [(p, i) for p, part in enumerate(self.parts) for i in range(len(part[1]))]
            self.augment = augment

        def __len__(self):
            return len(self.index)

        def __getitem__(self, k):
            p, i = self.index[k]
            imgs, cls, ori, _ = self.parts[p]
            img = np.array(imgs[i], np.float32)
            c = cls[i].copy()
            o = ori[i].astype(np.float32)
            if self.augment:
                rng = np.random.default_rng((k * 7919 + torch.initial_seed()) & 0xFFFFFFFF)
                if rng.random() < 0.5:  # horizontal flip: θ -> π-θ
                    img, c, o = img[:, ::-1], c[:, ::-1], o[:, :, ::-1] * np.array([-1, 1], np.float32)[:, None, None]
                if rng.random() < 0.5:  # vertical flip: θ -> -θ
                    img, c, o = img[::-1], c[::-1], o[:, ::-1] * np.array([-1, 1], np.float32)[:, None, None]
                if rng.random() < 0.5:  # gain / gamma
                    g = rng.uniform(0.6, 1.4); gm = rng.uniform(0.7, 1.4)
                    img = np.clip(255.0 * (img / 255.0) ** gm * g, 0, 255)
                    img = np.floor(img + 0.5)
            return (torch.from_numpy(np.ascontiguousarray(img))[None],
                    torch.from_numpy(np.ascontiguousarray(c).astype(np.int64)),
                    torch.from_numpy(np.ascontiguousarray(o)))

    class OnTheFlyDataset(IterableDataset):
        """Endless on-the-fly generation (one RNG stream per worker, reproducible from seed)."""

        def __init__(self, seed=1234, gen_pref="auto"):
            self.seed, self.gen_pref = seed, gen_pref

        def __iter__(self):
            wi = torch.utils.data.get_worker_info()
            wid = wi.id if wi else 0
            i = 0
            while True:
                img, cls, ori, _ = _gen_one(((self.seed * 1000 + wid) * 10_000_019 + i, self.gen_pref, None))
                i += 1
                yield (torch.from_numpy(img.astype(np.float32))[None], torch.from_numpy(cls.astype(np.int64)),
                       torch.from_numpy(ori.astype(np.float32)))
except ImportError:  # pragma: no cover
    pass


if __name__ == "__main__":
    import argparse
    ap = argparse.ArgumentParser()
    ap.add_argument("--train", type=int, default=0, help="number of training samples to cache")
    ap.add_argument("--eval-per", type=int, default=0, help="eval samples per condition")
    ap.add_argument("--gen", default="auto", choices=["auto", "synth", "fallback"])
    ap.add_argument("--suffix", default="")
    ap.add_argument("--procs", type=int, default=8)
    ap.add_argument("--shard0", type=int, default=0)
    ap.add_argument("--bench", default="", help="import bench/datasets/<suite> as an eval cache")
    a = ap.parse_args()
    if a.bench:
        import_bench(a.bench, "bench_" + os.path.basename(a.bench.rstrip("/")))
    if a.eval_per:
        build_cache("eval" + a.suffix, a.eval_per * (len(EVAL_CONDITIONS) + 1), 777, eval_plans(a.eval_per), a.gen, a.procs)
    if a.train:  # shards of 10k so partial progress is usable: train<suffix>_s<k>, seed 1+k
        for k in range(a.shard0, a.shard0 + (a.train + 9999) // 10000):
            build_cache("train%s_s%d" % (a.suffix, k), 10000, 1 + k, None, a.gen, a.procs)
