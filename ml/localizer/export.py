"""Export the QAT model to the integer graph.

Writes:
  ml/localizer/model_v1.json         metadata: input norm, layer list, scales, shifts, head dequant
  ml/localizer/model_v1_weights.npz  canonical integer tensors (used by reference_infer.py)
  core/ml/weights_v1.h               packed const arrays + layer table for the C++ runner

Packed layouts (header only; reference_infer uses canonical [cout][cin/g][kh][kw]):
  stem : [5 tap-pairs][Cout][2] int8 (tap 9 is a zero pad) -> one i32x4.dot_i16x8_s per 4 out channels
  dw   : [5 tap-pairs][C][2] int8 (tap 9 = 0) -> interleave 2 taps' NHWC loads, one dot_i16x8_s per 4 ch
  pw   : [Cout/8][Cin/2][8 oc][2] int8 -> extend lo/hi gives (oc0..3, oc4..7) x (ic pair) for dot_i16x8_s
  bias/mult int32 [CoutPad], one shift per layer; Cout padded to a multiple of 8 with zeros.

  python3 export.py --run v1 [--version 1]
"""
from __future__ import annotations

import argparse
import json
import math
import os

import numpy as np
import torch

from qat import load_qat
from train import RUNS

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(os.path.dirname(HERE))


def pad8(n):
    return (n + 7) // 8 * 8


def requant_params(M):
    """Per-channel real multipliers M -> (int32 m[c], one shift S) with max m < 2^31."""
    M = np.asarray(M, np.float64)
    mx = float(M.max())
    S = int(math.floor(math.log2((2 ** 31 - 1) / mx)))
    S = max(1, min(S, 50))
    m = np.round(M * 2.0 ** S).astype(np.int64)
    assert m.max() < 2 ** 31 and m.min() >= 0
    return m.astype(np.int32), S


def add_params(sa, sb, so):
    mx = max(sa / so, sb / so)
    S = int(math.floor(math.log2((2 ** 21 - 1) / mx)))
    S = max(1, min(S, 30))
    return int(round(sa / so * 2 ** S)), int(round(sb / so * 2 ** S)), S


def quant_conv(qc, s_in):
    w = qc.weight.detach().double().numpy()
    b = qc.bias.detach().double().numpy()
    sw = qc.wscale().double().numpy()
    wq = np.clip(np.round(w / sw[:, None, None, None]), -127, 127).astype(np.int8)
    bq = np.round(b / (s_in * sw)).astype(np.int64)
    assert np.abs(bq).max() < 2 ** 30
    return wq, bq.astype(np.int32), sw


def build(q):
    layers, arrays = [], {}
    h, w = 120, 160
    s = 1.0 / 128.0

    def conv_layer(name, op, qc, cin, cout, stride, dil, s_in, h, w):
        oh, ow = (h + 2 * dil - 2 * dil - 1) // stride + 1, (w + 2 * dil - 2 * dil - 1) // stride + 1
        if op == "pw" or op == "head":
            oh, ow = h, w
        wq, bq, sw = quant_conv(qc, s_in)
        L = {"name": name, "op": op, "cin": cin, "cout": cout, "cout_pad": pad8(cout), "stride": stride,
             "dilation": dil, "in_h": h, "in_w": w, "out_h": oh, "out_w": ow, "s_in": s_in}
        arrays[name + ".w"], arrays[name + ".b"] = wq, bq
        if qc.act is not None:
            s_out = float(qc.act.scale())
            m, S = requant_params(s_in * sw / s_out)
            # SIMD requant keeps only the low 32 bits of (acc*m + r) >> S: require it < 2^31
            xmax = 128 if op == "stem" else 255
            accmax = np.abs(wq.astype(np.int64)).reshape(wq.shape[0], -1).sum(1) * xmax + np.abs(bq)
            assert float((accmax * (s_in * sw / s_out)).max()) < 2 ** 30, name
            arrays[name + ".m"] = m
            L.update({"s_out": s_out, "shift": S, "qmin": 0, "qmax": 255, "relu6": True})
        else:
            L.update({"head_scale": (s_in * sw).tolist()})
        layers.append(L)
        return L, oh, ow

    c0 = q.arch["stem"]
    L, h, w = conv_layer("stem", "stem", q.stem, 1, c0, 2, 1, s, h, w)
    s = L["s_out"]
    for i, (cin, cout, st, d) in enumerate(q.arch["blocks"]):
        s_blk = s
        L, h, w = conv_layer("b%d.dw" % i, "dw", q.dws[i], cin, cin, st, d, s, h, w)
        s = L["s_out"]
        L, h, w = conv_layer("b%d.pw" % i, "pw", q.pws[i], cin, cout, 1, 1, s, h, w)
        s = L["s_out"]
        if q.residual[i]:
            so = float(q.adds[i].scale())
            ma, mb, S = add_params(s_blk, s, so)
            L["residual"] = {"ma": ma, "mb": mb, "shift": S, "s_a": s_blk, "s_b": s, "s_out": so}
            s = so
    cl = q.arch["blocks"][-1][1]
    conv_layer("head", "head", q.head, cl, q.arch["head"], 1, 1, s, h, w)
    return layers, arrays


def pack(L, arrays):
    w = arrays[L["name"] + ".w"].astype(np.int8)
    cout, cp = L["cout"], L["cout_pad"]
    if L["op"] in ("stem", "dw"):  # [5 tap-pairs][C][2], tap 9 = 0
        taps = np.zeros((10, cp), np.int8)
        taps[:9, :cout] = w[:, 0].reshape(cout, 9).T
        return taps.reshape(5, 2, cp).transpose(0, 2, 1).reshape(-1)
    cin = L["cin"]
    wp = np.zeros((cp, cin), np.int8)
    wp[:cout] = w[:, :, 0, 0]
    return wp.reshape(cp // 8, 8, cin // 2, 2).transpose(0, 2, 1, 3).reshape(-1)  # [ocb][icpair][8][2]


def padded(a, n, dtype):
    out = np.zeros(n, dtype); out[:len(a)] = a
    return out


def c_array(name, ctype, arr, per_line=24):
    vals = [str(int(v)) for v in np.asarray(arr).reshape(-1)]
    lines = [", ".join(vals[i:i + per_line]) for i in range(0, len(vals), per_line)]
    return "alignas(16) static const %s %s[%d] = {\n  %s\n};\n" % (ctype, name, len(vals), ",\n  ".join(lines))


def write_header(layers, arrays, path, version, min_score, cell_thr, calib=None, min_calib=0.05):
    out = ["// Generated by ml/localizer/export.py: localizer model v%d. Do not edit." % version,
           "#pragma once", "#include \"ml/localizer_graph.h\"", "", "namespace se::ml::v%d {" % version, ""]
    descs = []
    total_bytes = 0
    for i, L in enumerate(layers):
        n = L["name"].replace(".", "_")
        wp = pack(L, arrays)
        cp = L["cout_pad"]
        out.append(c_array("kW_%s" % n, "int8_t", wp))
        out.append(c_array("kB_%s" % n, "int32_t", padded(arrays[L["name"] + ".b"], cp, np.int32)))
        total_bytes += wp.size + 4 * cp
        if "shift" in L:
            out.append(c_array("kM_%s" % n, "int32_t", padded(arrays[L["name"] + ".m"], cp, np.int32)))
            total_bytes += 4 * cp
        op = {"stem": "LayerOp::Stem", "dw": "LayerOp::Depthwise", "pw": "LayerOp::Pointwise", "head": "LayerOp::Head"}[L["op"]]
        r = L.get("residual", {"ma": 0, "mb": 0, "shift": 0})
        descs.append("  {%s, %d, %d, %d, %d, %d, %d, %d, %d, %d, kW_%s, kB_%s, %s, %d, %d, %d, %d, %d}," % (
            op, L["cin"], L["cout"], cp, L["stride"], L["dilation"], L["in_h"], L["in_w"], L["out_h"], L["out_w"],
            n, n, ("kM_%s" % n) if "shift" in L else "nullptr", L.get("shift", 0),
            1 if "residual" in L else 0, r["ma"], r["mb"], r["shift"]))
    head = layers[-1]
    out.append("static const float kHeadScale[%d] = {%s};" % (
        head["cout_pad"], ", ".join("%.9ef" % v for v in padded(head["head_scale"], head["cout_pad"], np.float64))))
    out.append("")
    out.append("static const LayerDesc kLayers[] = {")
    out += descs
    out.append("};")
    out.append("constexpr int kNumLayers = %d;" % len(layers))
    out.append("constexpr float kDefaultCellThreshold = %.4ff;" % cell_thr)
    out.append("constexpr float kDefaultMinScore = %.4ff;  // eval operating point (FP/frame <= 0.5)" % min_score)
    out.append("constexpr int kWeightBytes = %d;" % total_bytes)
    if calib is not None:  # component FP filter (calibrate.py): P = sigmoid(w . features + b)
        out.append("// FP filter, calibrate.py on %s: features %s" % (calib["data"], ", ".join(calib["features"])))
        out.append("static const float kCalibW[%d] = {%s};" % (len(calib["w"]), ", ".join("%.6ff" % v for v in calib["w"])))
        out.append("constexpr float kCalibB = %.6ff;" % calib["b"])
        out.append("constexpr float kDefaultMinCalibrated = %.4ff;" % min_calib)
    out.append("")
    out.append("}  // namespace se::ml::v%d" % version)
    with open(path, "w") as f:
        f.write("\n".join(out) + "\n")
    return total_bytes


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default="v1")
    ap.add_argument("--version", type=int, default=1)
    ap.add_argument("--min-score", type=float, default=0.5)
    ap.add_argument("--cell-thr", type=float, default=0.25)
    ap.add_argument("--calib", default="", help="calibrate.py json -> kCalibW/kCalibB in the header")
    ap.add_argument("--min-calib", type=float, default=0.05)
    a = ap.parse_args()
    q = load_qat(os.path.join(RUNS, a.run))
    with torch.no_grad():
        layers, arrays = build(q)
    v = a.version
    meta = {"model": "se-localizer", "version": v, "input": {"h": 120, "w": 160, "c": 1, "dtype": "uint8",
            "norm": "x = (u8 - 128) / 128", "int_value": "u8 - 128", "pad_value_u8": 128},
            "output": {"h": layers[-1]["out_h"], "w": layers[-1]["out_w"], "stride": 8, "dtype": "int32",
                       "channels": ["none", "1D", "2D", "sin2theta", "cos2theta"],
                       "dequant": "real[c] = acc[c] * head_scale[c]"},
            "quant": {"weights": "int8 per-channel symmetric [-127,127]", "bias": "int32 (s_in*s_w)",
                      "activations": "uint8, zero-point 0, s = range/255 (ReLU6 = clamp [0,255])",
                      "requant": "clamp((acc*m[c] + 2^(S-1)) >> S, 0, 255), int64 product, one S per layer",
                      "residual": "clamp((a*ma + b*mb + 2^(S-1)) >> S, 0, 255), int32"},
            "layers": layers, "train_run": a.run, "default_min_score": a.min_score, "cell_threshold": a.cell_thr,
            "params": int(sum(arrays[k].size for k in arrays if k.endswith(".w") or k.endswith(".b")))}
    with open(os.path.join(HERE, "model_v%d.json" % v), "w") as f:
        json.dump(meta, f, indent=1)
    np.savez(os.path.join(HERE, "model_v%d_weights.npz" % v), **arrays)
    nb = write_header(layers, arrays, os.path.join(ROOT, "core", "ml", "weights_v%d.h" % v), v, a.min_score, a.cell_thr,
                      json.load(open(a.calib)) if a.calib else None, a.min_calib)
    print("exported v%d: %d layers, %d params, %.1f KB packed weights+bias+mult" % (v, len(layers), meta["params"], nb / 1024))


if __name__ == "__main__":
    main()
