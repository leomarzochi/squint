"""Heatmap -> oriented candidates. Mirrors core/ml/localizer_post.cpp (float; same algorithm).

1. p = softmax(logits[0:3]) per cell; code prob pc = 1 - p_none.
2. cells with pc > cell_thr; 8-connected components.
3. kind = argmax(Σp1D, Σp2D) over the component; score = mean pc.
4. oriented rect from probability-weighted moments of cell centres:
   1D: axis u = mean predicted scan direction (θ = ½·atan2(Σw·sin2θ, Σw·cos2θ)),
   2D: PCA major axis (axis-aligned if nearly isotropic).
   half extent along an axis with variance var: ½·sqrt(12·var + 64)  (uniform rect of 8-px cells).
5. quad TL,TR,BR,BL with p0->p1 along u (scan direction), p0->p3 along v (bars), scaled to full res.
"""
from __future__ import annotations

import math

import numpy as np

STRIDE = 8
CELL_THR = 0.25
MIN_SCORE = 0.0


def softmax3(l):
    m = l.max(axis=0, keepdims=True)
    e = np.exp(l - m)
    return e / e.sum(axis=0, keepdims=True)


def components(mask):
    h, w = mask.shape
    lab = -np.ones((h, w), np.int32)
    n = 0
    for y in range(h):
        for x in range(w):
            if mask[y, x] and lab[y, x] < 0:
                stack = [(y, x)]; lab[y, x] = n
                while stack:
                    cy, cx = stack.pop()
                    for dy in (-1, 0, 1):
                        for dx in (-1, 0, 1):
                            yy, xx = cy + dy, cx + dx
                            if 0 <= yy < h and 0 <= xx < w and mask[yy, xx] and lab[yy, xx] < 0:
                                lab[yy, xx] = n; stack.append((yy, xx))
                n += 1
    return lab, n


def candidates(out, scale_x=1.0, scale_y=1.0, cell_thr=CELL_THR, max_out=16):
    """out: float [5,H,W] (logits 0..2, sin2θ, cos2θ). Returns list of dicts sorted by score."""
    p = softmax3(out[:3].astype(np.float64))
    pc = 1.0 - p[0]
    lab, n = components(pc > cell_thr)
    res = []
    for k in range(n):
        ys, xs = np.nonzero(lab == k)
        w = pc[ys, xs]
        sw = w.sum()
        kind = 1 if p[1, ys, xs].sum() >= p[2, ys, xs].sum() else 2
        score = float(w.mean())
        cx = ((xs + 0.5) * STRIDE * w).sum() / sw
        cy = ((ys + 0.5) * STRIDE * w).sum() / sw
        dx, dy = (xs + 0.5) * STRIDE - cx, (ys + 0.5) * STRIDE - cy
        sxx, syy, sxy = (w * dx * dx).sum() / sw, (w * dy * dy).sum() / sw, (w * dx * dy).sum() / sw
        if kind == 1:
            th = 0.5 * math.atan2((w * out[3, ys, xs]).sum(), (w * out[4, ys, xs]).sum())
        else:
            tr, det = sxx + syy, sxx * syy - sxy * sxy
            disc = math.sqrt(max(tr * tr / 4 - det, 0.0))
            l1, l2 = tr / 2 + disc, tr / 2 - disc
            th = 0.5 * math.atan2(2 * sxy, sxx - syy) if l1 > 1.3 * l2 + 1e-6 else 0.0
        ux, uy = math.cos(th), math.sin(th)
        vx, vy = -uy, ux
        var_u = sxx * ux * ux + 2 * sxy * ux * uy + syy * uy * uy
        var_v = sxx * vx * vx + 2 * sxy * vx * vy + syy * vy * vy
        hu = 0.5 * math.sqrt(12 * max(var_u, 0) + 64)
        hv = 0.5 * math.sqrt(12 * max(var_v, 0) + 64)
        corners = []
        for su, sv in ((-1, -1), (1, -1), (1, 1), (-1, 1)):
            corners.append(((cx + su * hu * ux + sv * hv * vx) * scale_x, (cy + su * hu * uy + sv * hv * vy) * scale_y))
        ang = math.atan2(uy * scale_y, ux * scale_x)
        res.append({"quad": corners, "kind": kind, "score": score, "angle": ang, "cells": len(xs)})
    res.sort(key=lambda r: -r["score"])
    return res[:max_out]
