#!/usr/bin/env python3
"""Train an rttynn model (see rttynn.py). Data is generated on the fly on the GPU.

  ~/venv-ml/bin/python tools/rtty_nn/train.py --out tools/rtty_nn/runs/d64 [--d 64 --ff 128 --blocks 3]
"""
import argparse
import json
import math
import os
import random
import sys
import time

import torch
import torch.nn.functional as F

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rttynn as R


def val_sets(dev, n=32):
    r = random.Random(12345)
    sets = []
    for snr in (-12, -10, -8, -6):
        for kind in ('random', 'macro'):
            a, lab, txt = R.synth_batch(n, 8.0, r, dev, test={'snr': snr, 'chan': 'awgn', 'text_kind': kind})
            sets.append(((snr, kind), R.front_end(a), txt))
    return sets


def evaluate(m, sets):
    m.eval()
    res = {}
    with torch.no_grad():
        for key, spec, txt in sets:
            lp = m(spec)
            e = n = 0
            for i, t in enumerate(txt):
                got = R.decode(R.greedy(lp[i])).strip()
                e += R.lev(got, t); n += len(t)
            res[key] = e / n
    m.train()
    return res


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--out', required=True)
    ap.add_argument('--d', type=int, default=64)
    ap.add_argument('--ff', type=int, default=128)
    ap.add_argument('--blocks', type=int, default=3)
    ap.add_argument('--heads', type=int, default=4)
    ap.add_argument('--steps', type=int, default=30000)
    ap.add_argument('--batch', type=int, default=64)
    ap.add_argument('--lr', type=float, default=2e-3)
    ap.add_argument('--seed', type=int, default=1)
    a = ap.parse_args()
    os.makedirs(a.out, exist_ok=True)
    dev = 'cuda'
    torch.manual_seed(a.seed)
    r = random.Random(a.seed)
    m = R.Net(d=a.d, ff=a.ff, blocks=a.blocks, heads=a.heads).to(dev)
    npar = sum(p.numel() for p in m.parameters())
    print("params %d" % npar, json.dumps(m.cfg), flush=True)
    opt = torch.optim.AdamW(m.parameters(), lr=a.lr, weight_decay=0.01)
    warm = 1000
    sched = torch.optim.lr_scheduler.LambdaLR(
        opt, lambda s: min(1.0, (s + 1) / warm) * 0.5 * (1 + math.cos(math.pi * min(1.0, s / a.steps))))
    sets = val_sets(dev)
    best = 1e9
    t0 = time.time()
    run = 0.0
    for step in range(1, a.steps + 1):
        audio, labels, _ = R.synth_batch(a.batch, 8.0, r, dev)
        with torch.no_grad():
            spec = R.front_end(audio)
        lp = m(spec)                                    # [B, T, 33]
        T = lp.shape[1]
        tgt = torch.tensor([c for l in labels for c in l], dtype=torch.long, device=dev)
        tl = torch.tensor([len(l) for l in labels], dtype=torch.long, device=dev)
        il = torch.full((a.batch,), T, dtype=torch.long, device=dev)
        loss = F.ctc_loss(lp.transpose(0, 1), tgt, il, tl, blank=R.BLANK, zero_infinity=True)
        opt.zero_grad(set_to_none=True)
        loss.backward()
        torch.nn.utils.clip_grad_norm_(m.parameters(), 1.0)
        opt.step(); sched.step()
        run = 0.98 * run + 0.02 * loss.item() if step > 1 else loss.item()
        if step % 1000 == 0 or step == a.steps:
            res = evaluate(m, sets)
            mean = sum(res.values()) / len(res)
            line = " ".join("%+d%s %.1f" % (k[0], k[1][0], 100 * v) for k, v in res.items())
            print("step %6d loss %.3f lr %.2e  CER%%: %s  mean %.2f  (%.0f s)" %
                  (step, run, sched.get_last_lr()[0], line, 100 * mean, time.time() - t0), flush=True)
            if mean < best:
                best = mean
                torch.save({'cfg': m.cfg, 'state': m.state_dict(), 'step': step, 'val': mean}, os.path.join(a.out, 'best.pt'))
            torch.save({'cfg': m.cfg, 'state': m.state_dict(), 'step': step}, os.path.join(a.out, 'last.pt'))


if __name__ == '__main__':
    main()
