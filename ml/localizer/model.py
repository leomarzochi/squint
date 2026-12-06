"""Tiny stride-8 localizer net (docs/05-ml-localizer.md), fp32 + QAT variants.

Input : N x 1 x 120 x 160 uint8 (as float 0..255), normalized in-graph: x = (u8 - 128) / 128.
Output: N x 5 x 15 x 20 = [none, 1D, 2D] logits, sin2θ, cos2θ   (θ = 1D scan-line direction).

The graph is a flat list of layers so that qat/export/reference_infer/C++ iterate the same thing:
  stem   conv3x3 s2 1->C0, ReLU6
  block  dw3x3(stride, dilation) + ReLU6 ; pw1x1 + ReLU6 ; (+ residual if cin==cout and stride==1)
  head   pw1x1 -> 5 (int32 output in the quantized graph)
"""
from __future__ import annotations

import torch
import torch.nn as nn
import torch.nn.functional as F

# (cin, cout, stride, dilation) per depthwise-separable block. Residual when cin==cout and stride==1.
ARCH_V1 = {
    "stem": 16,
    "blocks": [
        (16, 24, 1, 1),   # 60x80
        (24, 32, 2, 1),   # 30x40
        (32, 32, 1, 1),   # +res
        (32, 64, 2, 1),   # 15x20 (stride 8)
        (64, 64, 1, 1),   # +res
        (64, 96, 1, 2),   # dilation 2
        (96, 96, 1, 2),   # +res
    ],
    "head": 5,
}
IN_H, IN_W = 120, 160
NUM_OUT = 5


class ConvBN(nn.Module):
    def __init__(self, cin, cout, k, stride=1, dilation=1, groups=1, relu=True, bn=True):
        super().__init__()
        pad = dilation * (k // 2)
        self.conv = nn.Conv2d(cin, cout, k, stride, pad, dilation=dilation, groups=groups, bias=not bn)
        self.bn = nn.BatchNorm2d(cout) if bn else None
        self.relu = relu

    def forward(self, x):
        x = self.conv(x)
        if self.bn is not None:
            x = self.bn(x)
        return F.relu6(x) if self.relu else x


class Block(nn.Module):
    def __init__(self, cin, cout, stride, dilation):
        super().__init__()
        self.dw = ConvBN(cin, cin, 3, stride, dilation, groups=cin)
        self.pw = ConvBN(cin, cout, 1)
        self.residual = cin == cout and stride == 1

    def forward(self, x):
        y = self.pw(self.dw(x))
        return x + y if self.residual else y


class LocalizerNet(nn.Module):
    def __init__(self, arch=ARCH_V1):
        super().__init__()
        self.arch = arch
        self.stem = ConvBN(1, arch["stem"], 3, stride=2)
        self.blocks = nn.ModuleList([Block(*b) for b in arch["blocks"]])
        self.head = ConvBN(arch["blocks"][-1][1], arch["head"], 1, relu=False, bn=False)

    def forward(self, x_u8):
        x = (x_u8 - 128.0) / 128.0
        x = self.stem(x)
        for b in self.blocks:
            x = b(x)
        return self.head(x)


def count_params_macs(arch=ARCH_V1, h=IN_H, w=IN_W):
    rows = []
    h, w = (h + 1) // 2, (w + 1) // 2
    c0 = arch["stem"]
    rows.append(("stem conv3x3 s2 1->%d" % c0, 9 * c0 + c0, h * w * 9 * c0))
    for (cin, cout, s, d) in arch["blocks"]:
        if s == 2:
            h, w = (h + 1) // 2, (w + 1) // 2
        rows.append(("dw3x3 s%d d%d %d" % (s, d, cin), 9 * cin + cin, h * w * 9 * cin))
        rows.append(("pw %d->%d%s" % (cin, cout, " +res" if cin == cout and s == 1 else ""), cin * cout + cout, h * w * cin * cout))
    cl = arch["blocks"][-1][1]
    rows.append(("head pw %d->%d" % (cl, arch["head"]), cl * arch["head"] + arch["head"], h * w * cl * arch["head"]))
    return rows, (h, w)


if __name__ == "__main__":
    rows, (oh, ow) = count_params_macs()
    for r in rows:
        print("%-28s params %6d  MACs %9d" % r)
    print("total params %d, MACs %.2fM, output %dx%d" % (sum(r[1] for r in rows), sum(r[2] for r in rows) / 1e6, oh, ow))
    net = LocalizerNet()
    print("torch params", sum(p.numel() for p in net.parameters() if p.requires_grad))
    y = net(torch.zeros(2, 1, IN_H, IN_W))
    print(y.shape)
