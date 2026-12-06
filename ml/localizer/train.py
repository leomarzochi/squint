"""fp32 training of the localizer: AdamW + cosine (with warmup), focal loss (γ=2) + masked L1.

  python3 train.py --run v1 --data train_fb --epochs 3
Checkpoints: ml/runs/<run>/last.pt (+ epochN.pt). Reproducible: fixed seeds, deterministic sampler.
"""
from __future__ import annotations

import argparse
import json
import math
import os
import time

import numpy as np
import torch
import torch.nn.functional as F
from torch.utils.data import DataLoader

from dataset import CachedDataset, OnTheFlyDataset, ML_DIR
from model import LocalizerNet

RUNS = os.path.join(ML_DIR, "runs")


def focal_loss(logits, cls, gamma=2.0):
    """Softmax focal loss over 3 classes; cls -1 = ignore. Normalized by the number of positive cells."""
    logp = F.log_softmax(logits, dim=1)  # N,3,H,W
    valid = cls >= 0
    t = cls.clamp(min=0)
    logpt = logp.gather(1, t[:, None]).squeeze(1)
    pt = logpt.exp()
    fl = -((1 - pt) ** gamma) * logpt
    fl = fl * valid
    npos = (cls > 0).sum().clamp(min=1).float()
    return fl.sum() / npos


def ori_loss(pred, ori, cls):
    m = (cls == 1).float()[:, None]
    n = m.sum().clamp(min=1)
    return (torch.abs(pred - ori) * m).sum() / (2 * n)


def loss_fn(out, cls, ori, w_ori=1.0):
    lf = focal_loss(out[:, :3], cls)
    lo = ori_loss(out[:, 3:5], ori, cls)
    return lf + w_ori * lo, lf.detach(), lo.detach()


def param_groups(net, wd):
    decay, no = [], []
    for n, p in net.named_parameters():
        (no if p.ndim <= 1 else decay).append(p)
    return [{"params": decay, "weight_decay": wd}, {"params": no, "weight_decay": 0.0}]


def train_loop(net, loader, steps, lr, wd, log, ckpt_dir, tag, steps_per_epoch, warmup=300, extra_step=None,
               ckpt_name="last.pt"):
    opt = torch.optim.AdamW(param_groups(net, wd), lr=lr)
    sched = torch.optim.lr_scheduler.LambdaLR(
        opt, lambda s: min(1.0, (s + 1) / warmup) * 0.5 * (1 + math.cos(math.pi * min(1.0, s / steps))))
    step, t0 = 0, time.time()
    agg = np.zeros(3)
    net.train()
    while step < steps:
        for x, cls, ori in loader:
            out = net(x)
            loss, lf, lo = loss_fn(out, cls, ori)
            opt.zero_grad(set_to_none=True)
            loss.backward()
            torch.nn.utils.clip_grad_norm_(net.parameters(), 5.0)
            opt.step(); sched.step(); step += 1
            if extra_step:
                extra_step(step)
            agg += [loss.item(), lf.item(), lo.item()]
            if step % 100 == 0:
                agg /= 100
                msg = "%s step %d/%d loss %.4f focal %.4f ori %.4f lr %.2e  %.0f img/s" % (
                    tag, step, steps, agg[0], agg[1], agg[2], sched.get_last_lr()[0],
                    100 * x.shape[0] / (time.time() - t0))
                print(msg, flush=True); log.write(msg + "\n"); log.flush()
                agg[:] = 0; t0 = time.time()
            if step % steps_per_epoch == 0 or step == steps:
                torch.save({"model": net.state_dict(), "step": step, "arch": net.arch},
                           os.path.join(ckpt_dir, ckpt_name))
            if step >= steps:
                break
    return net


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--run", default="v1")
    ap.add_argument("--data", default="train_fb", help="comma-separated cache names, or 'onthefly'")
    ap.add_argument("--epochs", type=float, default=3)
    ap.add_argument("--steps", type=int, default=0, help="override total steps")
    ap.add_argument("--bs", type=int, default=64)
    ap.add_argument("--lr", type=float, default=3e-3)
    ap.add_argument("--wd", type=float, default=1e-4)
    ap.add_argument("--threads", type=int, default=6)
    ap.add_argument("--workers", type=int, default=2)
    ap.add_argument("--seed", type=int, default=0)
    ap.add_argument("--init", default="")
    a = ap.parse_args()

    torch.manual_seed(a.seed); np.random.seed(a.seed)
    torch.set_num_threads(a.threads)
    ckpt_dir = os.path.join(RUNS, a.run); os.makedirs(ckpt_dir, exist_ok=True)
    with open(os.path.join(ckpt_dir, "train_args.json"), "w") as f:
        json.dump(vars(a), f, indent=1)
    if a.data == "onthefly":
        ds = OnTheFlyDataset(seed=a.seed)
        loader = DataLoader(ds, batch_size=a.bs, num_workers=a.workers)
        spe = 1000
        steps = a.steps or int(a.epochs * spe)
    else:
        ds = CachedDataset(a.data.split(","))
        g = torch.Generator(); g.manual_seed(a.seed)
        loader = DataLoader(ds, batch_size=a.bs, shuffle=True, num_workers=a.workers, generator=g,
                            drop_last=True, persistent_workers=True)
        spe = len(ds) // a.bs
        steps = a.steps or int(a.epochs * spe)
    net = LocalizerNet()
    if a.init:
        net.load_state_dict(torch.load(a.init)["model"])
    print("params", sum(p.numel() for p in net.parameters()), "steps", steps, flush=True)
    with open(os.path.join(ckpt_dir, "train.log"), "a") as log:
        train_loop(net, loader, steps, a.lr, a.wd, log, ckpt_dir, "fp32", spe)
    torch.save({"model": net.state_dict(), "step": steps, "arch": net.arch}, os.path.join(ckpt_dir, "fp32.pt"))
    print("saved", os.path.join(ckpt_dir, "fp32.pt"))


if __name__ == "__main__":
    main()
