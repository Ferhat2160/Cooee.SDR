#!/usr/bin/env python3
"""Compare an rttynn model with decoders/rtty_rx on the same 16 kHz test clips.

  ~/venv-ml/bin/python tools/rtty_nn/eval.py runs/d64/best.pt [--n 40] [--quant int8] [--c]

--c also runs the C port (decoders/rttynn_net.c with models/rttynn.bin, from
export.py) on the same clips. Build the two C runners first (from the repo root):
  cc -O2 -Idecoders tools/rtty_nn/rtty_eval.c decoders/rtty_rx.c -lm -o tools/rtty_nn/runs/rtty_eval
  cc -O2 -Idecoders '-DRTTYNN_MODEL_FILE="models/rttynn.bin"' tools/rtty_nn/rttynn_eval.c \
     decoders/rttynn_net.c decoders/rttynn_model.c -lm -o tools/rtty_nn/runs/rttynn_eval

Clips: 8 s, carrier on throughout (0.5 s of idle mark, ~30 characters, idle mark),
45.45 Bd / 170 Hz / 1.5 stop bits, tuned within +-5 Hz. Channels: AWGN, CCIR
moderate (2 paths, 1 ms, 0.5 Hz) and poor (2 ms, 1 Hz). Text: random letters,
or ham macros. Character error rate on the decoded text (after shifts),
Levenshtein / reference length; SNR in 2500 Hz.
"""
import argparse
import os
import random
import subprocess
import zlib
import sys

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rttynn as R


def load(path, dev, quant=None):
    ck = torch.load(path, map_location=dev)
    m = R.Net(**{k: v for k, v in ck['cfg'].items()}).to(dev)
    m.load_state_dict(ck['state'])
    if quant:
        with torch.no_grad():
            for name, p in m.named_parameters():
                if p.dim() >= 2 and p.numel() >= 1024:          # the large matrices
                    if quant == 'fp16':
                        p.copy_(p.half().float())
                    elif quant == 'int8':                       # per output row, symmetric
                        w = p.view(p.shape[0], -1)
                        s = w.abs().amax(1, keepdim=True).clamp(min=1e-12) / 127
                        p.copy_((torch.round(w / s) * s).view_as(p))
    m.eval()
    return m, ck


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('model')
    ap.add_argument('--n', type=int, default=40)
    ap.add_argument('--quant', choices=['fp16', 'int8'])
    ap.add_argument('--chans', default='awgn,wmod,wpoor')
    ap.add_argument('--kinds', default='random,macro')
    ap.add_argument('--c', action='store_true', help='also run the C port (runs/rttynn_eval, models/rttynn.bin)')
    a = ap.parse_args()
    dev = 'cuda'
    m, ck = load(a.model, dev, a.quant)
    print("model %s step %s params %d %s" % (a.model, ck.get('step'), sum(p.numel() for p in m.parameters()), a.quant or ''))
    exe = os.path.join(HERE, 'runs', 'rtty_eval')
    tmp = os.path.join(HERE, 'runs', 'eval_clips.f32')
    grids = {'awgn': range(-15, -1), 'wmod': range(-10, 11, 2), 'wpoor': range(-10, 11, 2)}
    for chan in a.chans.split(','):
        for kind in a.kinds.split(','):
            print("\n%s, %s text: CER %%   strict: rtty_rx  model | message: rtty_rx  model" % (chan, kind))
            rows = []
            for snr in grids[chan]:
                r = random.Random(zlib.crc32(("%s|%s|%d" % (chan, kind, snr)).encode()))
                audio, labels, texts = R.synth_batch(a.n, 8.0, r, dev, test={'snr': float(snr), 'chan': chan, 'text_kind': kind})
                with torch.no_grad():
                    lp = m(R.front_end(audio))
                got_m = [R.decode(R.greedy(lp[i])).strip() for i in range(a.n)]
                audio.cpu().numpy().astype('<f4').tofile(tmp)
                outp = subprocess.run([exe, tmp, str(a.n), str(audio.shape[1])], capture_output=True, text=True, check=True).stdout
                got_r = [l.strip() for l in outp.split('\n')[:a.n]]
                n = sum(len(t) for t in texts)
                cr = sum(R.lev(g, t) for g, t in zip(got_r, texts)) / n
                cm = sum(R.lev(g, t) for g, t in zip(got_m, texts)) / n
                mr = sum(R.lev_msg(t, g) for g, t in zip(got_r, texts)) / n
                mm = sum(R.lev_msg(t, g) for g, t in zip(got_m, texts)) / n
                rows.append((snr, cr, cm, mr, mm))
                extra = ''
                if a.c:
                    outc = subprocess.run([os.path.join(HERE, 'runs', 'rttynn_eval'), tmp, str(a.n), str(audio.shape[1])],
                                          capture_output=True, text=True, check=True).stdout.split('\n')[:a.n]
                    got_c = [R.decode([int(v) for v in l.split()]).strip() for l in outc]
                    mc = sum(R.lev_msg(t, g) for g, t in zip(got_c, texts)) / n
                    same = sum(gc == gm for gc, gm in zip(got_c, got_m))
                    extra = " | C %6.1f%%, %d/%d same text" % (100 * mc, same, a.n)
                    rows[-1] = rows[-1] + (mc,)
                print("  %+4d dB          %6.1f%% %6.1f%% |        %6.1f%% %6.1f%%%s" % (snr, 100 * cr, 100 * cm, 100 * mr, 100 * mm, extra), flush=True)
            for what, ia, ib in (("strict", 1, 2), ("message", 3, 4)) + ((("C msg", 3, 5),) if a.c else ()):
                for lvl in (0.10, 0.05, 0.01):
                    th = [thresh(rows, i, lvl) for i in (ia, ib)]
                    print("  %-7s SNR for %2.0f%% CER: rtty_rx %s, model %s, gain %s" % (
                        what, 100 * lvl, fmt(th[0]), fmt(th[1]),
                        ("%.1f dB" % (th[0] - th[1])) if None not in th else "-"))
    os.remove(tmp)


def thresh(rows, i, lvl):
    """lowest SNR above which CER stays <= lvl (linear interpolation)."""
    rows = sorted(rows)
    for j in range(len(rows) - 1, -1, -1):
        if rows[j][i] > lvl:
            if j == len(rows) - 1: return None
            s0, c0 = rows[j][0], rows[j][i]; s1, c1 = rows[j + 1][0], rows[j + 1][i]
            return s0 + (c0 - lvl) / (c0 - c1) * (s1 - s0)
    return rows[0][0]


def fmt(x):
    return "%+.1f dB" % x if x is not None else "n/a"


if __name__ == '__main__':
    main()
