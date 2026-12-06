"""Pure-NumPy, integer-exact reference of the quantized localizer graph (model_vN.json + _weights.npz).

Every op uses only integer arithmetic (int32/int64), so its output is the bit-exact target for
core/ml (scalar and WASM SIMD). Activations are NHWC uint8 (zero-point 0); head output is int32
[out_h, out_w, cout_pad].

  python3 reference_infer.py --export-tests 24     # writes core/tests/data/ml/ parity vectors
"""
from __future__ import annotations

import argparse
import json
import os

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def requant(acc, m, S):
    r = (acc.astype(np.int64) * m.astype(np.int64) + (np.int64(1) << np.int64(S - 1))) >> np.int64(S)
    return np.clip(r, 0, 255).astype(np.uint8)


def conv3x3(x, w, stride, dil, depthwise):
    """x: int32 [H,W,C] (already zero-padded semantics: pad value 0), w: [Cout, Cin/g, 3, 3] int8."""
    H, W, C = x.shape
    p = dil
    xp = np.zeros((H + 2 * p, W + 2 * p, C), np.int32)
    xp[p:p + H, p:p + W] = x
    OH, OW = (H - 1) // stride + 1, (W - 1) // stride + 1
    cout = w.shape[0]
    acc = np.zeros((OH, OW, cout), np.int32)
    w32 = w.astype(np.int32)
    for ky in range(3):
        for kx in range(3):
            t = xp[ky * dil: ky * dil + stride * (OH - 1) + 1: stride, kx * dil: kx * dil + stride * (OW - 1) + 1: stride]
            if depthwise:
                acc += t * w32[:, 0, ky, kx][None, None, :]
            else:  # stem: C == 1
                acc += t[:, :, 0:1] * w32[:, 0, ky, kx][None, None, :]
    return acc


class QModel:
    def __init__(self, meta, arrays):
        self.meta, self.a = meta, arrays

    @classmethod
    def load(cls, path):
        with open(path) as f:
            meta = json.load(f)
        arr = dict(np.load(path.replace(".json", "_weights.npz")))
        return cls(meta, arr)

    def run(self, img_u8, trace=None):
        assert img_u8.shape == (120, 160) and img_u8.dtype == np.uint8
        x = (img_u8.astype(np.int32) - 128)[:, :, None]
        blk_in = None
        for L in self.meta["layers"]:
            n, op = L["name"], L["op"]
            w, b = self.a[n + ".w"], self.a[n + ".b"].astype(np.int32)
            if op == "dw":
                blk_in = x
            if op in ("stem", "dw"):
                acc = conv3x3(x.astype(np.int32), w, L["stride"], L["dilation"], op == "dw") + b
            else:
                Hh, Ww, C = x.shape
                acc = (x.reshape(-1, C).astype(np.int64) @ w[:, :, 0, 0].T.astype(np.int64)).astype(np.int32)
                acc = acc.reshape(Hh, Ww, -1) + b
            if op == "head":
                out = np.zeros(acc.shape[:2] + (L["cout_pad"],), np.int32)
                out[:, :, :L["cout"]] = acc
                if trace is not None:
                    trace.append(out)
                return out
            y = requant(acc, self.a[n + ".m"], L["shift"])
            if "residual" in L:
                r = L["residual"]
                s = (blk_in.astype(np.int32) * np.int32(r["ma"]) + y.astype(np.int32) * np.int32(r["mb"])
                     + np.int32(1 << (r["shift"] - 1))) >> np.int32(r["shift"])
                y = np.clip(s, 0, 255).astype(np.uint8)
            if trace is not None:
                trace.append(y)
            x = y
        raise RuntimeError("no head")

    def dequant_head(self, acc):
        L = self.meta["layers"][-1]
        sc = np.zeros(L["cout_pad"]); sc[:L["cout"]] = L["head_scale"]
        return (acc.astype(np.float64) * sc[None, None, :]).transpose(2, 0, 1)[:L["cout"]].astype(np.float32)


def export_tests(qm, n, data, version):
    """Saves n inputs (+ expected int32 head) to core/tests/data/ml/: inputs are eval-cache frames plus
    synthetic edge cases (all-black/white/128, noise, checkerboard)."""
    out_dir = os.path.join(ROOT, "core", "tests", "data", "ml")
    os.makedirs(out_dir, exist_ok=True)
    imgs = []
    rng = np.random.default_rng(42)
    imgs.append(np.zeros((120, 160), np.uint8)); imgs.append(np.full((120, 160), 255, np.uint8))
    imgs.append(np.full((120, 160), 128, np.uint8)); imgs.append(rng.integers(0, 256, (120, 160)).astype(np.uint8))
    yy, xx = np.mgrid[0:120, 0:160]
    imgs.append((((xx // 3 + yy // 3) % 2) * 255).astype(np.uint8))
    imgs.append(((xx % 4 < 2) * 230 + 10).astype(np.uint8))
    if data:
        from dataset import load_cache
        im, _, _, meta = load_cache(data)
        idx = rng.choice(len(im), size=max(0, n - len(imgs)), replace=False)
        imgs += [np.asarray(im[i]) for i in sorted(idx)]
    allin = np.stack(imgs[:n])
    outs = np.stack([qm.run(x) for x in allin])
    L = qm.meta["layers"][-1]
    allin.tofile(os.path.join(out_dir, "parity_inputs_v%d.u8" % version))
    outs.astype("<i4").tofile(os.path.join(out_dir, "parity_expected_v%d.i32" % version))
    with open(os.path.join(out_dir, "parity_v%d.json" % version), "w") as f:
        json.dump({"count": int(len(allin)), "in_h": 120, "in_w": 160, "out_h": L["out_h"], "out_w": L["out_w"],
                   "out_c": L["cout_pad"], "inputs": "parity_inputs_v%d.u8" % version,
                   "expected": "parity_expected_v%d.i32" % version, "generator": "ml/localizer/reference_infer.py"}, f, indent=1)
    print("wrote %d parity vectors to %s" % (len(allin), out_dir))


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--model", default=os.path.join(HERE, "model_v1.json"))
    ap.add_argument("--export-tests", type=int, default=0)
    ap.add_argument("--data", default="eval_fb")
    a = ap.parse_args()
    qm = QModel.load(a.model)
    if a.export_tests:
        export_tests(qm, a.export_tests, a.data, qm.meta["version"])
