"""BN folding + quantization-aware fine-tuning, matching the integer graph run by core/ml.

Quantization scheme (exported by export.py, executed by reference_infer.py and core/ml):
  * input      : uint8 u, in-graph x = (u - 128) / 128  -> int8 value u-128, scale 1/128, pad 0
  * weights    : int8 per-output-channel symmetric, q in [-127, 127], s_w[c] = max|w_c| / 127
  * bias       : int32, scale s_in * s_w[c]
  * activations: uint8 asymmetric with zero-point 0 (all are post-ReLU6 or sums of them),
                 s = range / 255 with range = EMA of the batch max (≤ 6 for ReLU6 outputs) — so
                 ReLU6 is exactly the requant clamp [0, 255]
  * requant    : out = clamp((acc * m[c] + 2^(S-1)) >> S, 0, 255), m[c] ≈ s_in*s_w[c]/s_out · 2^S,
                 one shift S per layer (lets the SIMD path use one i64x2 shift), int64 product
  * residual   : out = clamp((qa*ma + qb*mb + 2^(S-1)) >> S, 0, 255), int32
  * head       : int32 accumulators (+bias), dequantized in post-processing with s_in*s_w[c]

  python3 qat.py --run v1 --data train_fb_s0,... --steps 1500
"""
from __future__ import annotations

import argparse
import os

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
from torch.utils.data import DataLoader

from dataset import CachedDataset
from model import LocalizerNet
from train import RUNS, train_loop


def fold_bn(cbn):
    w = cbn.conv.weight.detach().clone()
    b = cbn.conv.bias.detach().clone() if cbn.conv.bias is not None else torch.zeros(w.shape[0])
    if cbn.bn is not None:
        bn = cbn.bn
        g = bn.weight.detach() / torch.sqrt(bn.running_var + bn.eps)
        w = w * g[:, None, None, None]
        b = (b - bn.running_mean) * g + bn.bias.detach()
    return w, b


def ste_round(x):
    return x + (torch.round(x) - x).detach()


class ActQ(nn.Module):
    """uint8 zero-point-0 activation fake quant with an EMA max observer (cap = 6 for ReLU6)."""

    def __init__(self, cap=6.0, momentum=0.01):
        super().__init__()
        self.cap, self.momentum = cap, momentum
        self.register_buffer("maxv", torch.tensor(0.0))
        self.register_buffer("frozen", torch.tensor(False))
        self.enabled = True

    def scale(self):
        return (self.maxv.clamp(min=1e-4) / 255.0)

    def forward(self, y):
        if self.training and not bool(self.frozen):
            m = y.detach().max().clamp(max=self.cap) if self.cap else y.detach().max()
            if float(self.maxv) == 0.0:
                self.maxv.copy_(m)
            else:
                self.maxv.mul_(1 - self.momentum).add_(self.momentum * m)
        if not self.enabled:
            return y
        s = self.scale()
        yc = torch.minimum(y.clamp(min=0), self.maxv)
        return s * ste_round(yc / s)


class QConv(nn.Module):
    def __init__(self, w, b, stride, dilation, groups, relu, out_q=True):
        super().__init__()
        self.weight = nn.Parameter(w.clone()); self.bias = nn.Parameter(b.clone())
        self.stride, self.dilation, self.groups, self.relu = stride, dilation, groups, relu
        self.pad = dilation * (w.shape[-1] // 2)
        self.act = ActQ() if out_q else None
        self.qenabled = True

    def wscale(self):
        return self.weight.detach().abs().amax(dim=(1, 2, 3)).clamp(min=1e-8) / 127.0

    def forward(self, x, s_in):
        w, b = self.weight, self.bias
        if self.qenabled:
            sw = self.wscale()
            w = sw[:, None, None, None] * torch.clamp(ste_round(w / sw[:, None, None, None]), -127, 127)
            sb = s_in * sw
            b = sb * ste_round(b / sb)
        y = F.conv2d(x, w, b, self.stride, self.pad, self.dilation, self.groups)
        if self.relu:
            y = F.relu6(y)
        if self.act is not None:
            return self.act(y), self.act.scale().detach()
        return y, None


class QATNet(nn.Module):
    def __init__(self, fp32: LocalizerNet):
        super().__init__()
        self.arch = fp32.arch
        w, b = fold_bn(fp32.stem)
        self.stem = QConv(w, b, 2, 1, 1, True)
        self.dws, self.pws, self.adds = nn.ModuleList(), nn.ModuleList(), nn.ModuleList()
        self.residual = []
        for blk, (cin, cout, s, d) in zip(fp32.blocks, fp32.arch["blocks"]):
            w, b = fold_bn(blk.dw); self.dws.append(QConv(w, b, s, d, cin, True))
            w, b = fold_bn(blk.pw); self.pws.append(QConv(w, b, 1, 1, 1, True))
            self.residual.append(blk.residual)
            self.adds.append(ActQ(cap=None) if blk.residual else nn.Identity())
        w, b = fold_bn(fp32.head)
        self.head = QConv(w, b, 1, 1, 1, False, out_q=False)

    def set_quant(self, on):
        for m in self.modules():
            if isinstance(m, QConv):
                m.qenabled = on
            if isinstance(m, ActQ):
                m.enabled = on

    def freeze_observers(self):
        for m in self.modules():
            if isinstance(m, ActQ):
                m.frozen.fill_(True)

    def forward(self, x_u8):
        x = (x_u8 - 128.0) / 128.0
        s = torch.tensor(1.0 / 128.0)
        x, s = self.stem(x, s)
        for dw, pw, add, res in zip(self.dws, self.pws, self.adds, self.residual):
            inp, s_inp = x, s
            x, s = dw(x, s)
            x, s = pw(x, s)
            if res:
                x = add(inp + x); s = add.scale().detach()
        y, _ = self.head(x, s)
        return y


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default="v1")
    ap.add_argument("--data", required=True)
    ap.add_argument("--steps", type=int, default=1500)
    ap.add_argument("--calib", type=int, default=60)
    ap.add_argument("--bs", type=int, default=64)
    ap.add_argument("--lr", type=float, default=4e-4)
    ap.add_argument("--threads", type=int, default=6)
    ap.add_argument("--workers", type=int, default=2)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    torch.manual_seed(a.seed); np.random.seed(a.seed); torch.set_num_threads(a.threads)
    run = os.path.join(RUNS, a.run)
    fp = LocalizerNet(); fp.load_state_dict(torch.load(os.path.join(run, "fp32.pt"))["model"]); fp.eval()
    q = QATNet(fp)
    ds = CachedDataset(a.data.split(","))
    g = torch.Generator(); g.manual_seed(a.seed)
    loader = DataLoader(ds, batch_size=a.bs, shuffle=True, num_workers=a.workers, generator=g, drop_last=True,
                        persistent_workers=a.workers > 0)
    # 1) calibrate observers with quantization on (sequentially: each layer sees quantized inputs)
    q.train()
    with torch.no_grad():
        for i, (x, _, _) in enumerate(loader):
            q(x)
            if i + 1 >= a.calib:
                break
    print("calibrated", flush=True)
    # 2) QAT fine-tune; freeze observers at 50%
    freeze_at = a.steps // 2

    def on_step(step):
        if step == freeze_at:
            q.freeze_observers(); print("observers frozen", flush=True)
    with open(os.path.join(run, "qat.log"), "a") as log:
        train_loop(q, loader, a.steps, a.lr, 0.0, log, run, "qat", 10 ** 9, warmup=50, extra_step=on_step,
                   ckpt_name="qat_last.pt")
    q.freeze_observers()
    torch.save({"model": q.state_dict(), "arch": q.arch}, os.path.join(run, "qat.pt"))
    print("saved", os.path.join(run, "qat.pt"))


def load_qat(run_dir):
    fp = LocalizerNet()
    q = QATNet(fp)
    ck = torch.load(os.path.join(run_dir, "qat.pt"))
    q.load_state_dict(ck["model"])
    q.eval()
    return q


if __name__ == "__main__":
    main()
