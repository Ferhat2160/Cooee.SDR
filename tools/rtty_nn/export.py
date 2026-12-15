#!/usr/bin/env python3
"""Export a trained rttynn model for decoders/rttynn_net.c, and the host test's golden file.

  ~/venv-ml/bin/python tools/rtty_nn/export.py tools/rtty_nn/runs/d48/best.pt \
      models/rttynn.bin host/rttynn_golden.bin

Model blob "RNN1" (little endian):
  char magic[4]; u32 nbytes (after this 12-byte header); u32 crc32 (of those bytes);
  i32 cfg[9] = d, ff, heads, blocks, k, c1, c2, nbin, ncls;
  then the tensors in the order of write_model() below. A float tensor is its
  float32 values. A matrix ("q8") is float32 scale[rows] then int8 q[rows][cols],
  w = q * scale (per output row, symmetric, as eval.py --quant int8), padded with
  zeros to a multiple of 4 bytes.

Golden file "RNG1": u32 ns, T, N; int16 audio[ns] (scale 1/8192: the clip, 16 kHz);
float32 raw[T][25] (front end magnitudes, the network's input); float32
spec[T][25] (normalised, the network input); float32 logp[N][33] (the network
with the int8 weights, as stored); then the decoded text (NUL terminated).
"""
import argparse
import math
import os
import random
import struct
import sys
import zlib

import numpy as np
import torch

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import rttynn as R
from eval import load

AUDIO_SCALE = 8192.0


def q8(w):
    w = w.detach().float().reshape(w.shape[0], -1).cpu()
    s = w.abs().amax(1).clamp(min=1e-12) / 127
    q = torch.round(w / s[:, None]).clamp(-127, 127).to(torch.int8)
    b = s.numpy().astype('<f4').tobytes() + q.numpy().tobytes()
    return b + b'\0' * (-len(b) % 4)


def f32(t):
    return t.detach().float().cpu().numpy().astype('<f4').tobytes()


def write_model(m):
    c = m.cfg
    out = [struct.pack('<9i', c['d'], c['ff'], c['heads'], c['blocks'], c['k'], c['c1'], c['c2'], R.NBIN, R.NCLS)]
    out += [f32(m.c1.weight), f32(m.g1.weight), f32(m.g1.bias),
            q8(m.c2.weight), f32(m.g2.weight), f32(m.g2.bias),
            q8(m.inp.weight), f32(m.inp.bias), f32(m.ln_in.weight), f32(m.ln_in.bias)]
    d = c['d']
    div = torch.exp(torch.arange(0, d, 2, dtype=torch.float32) * (-math.log(10000.0) / d))
    out.append(f32(div))
    for b in m.blocks:
        for ln, w1, w2 in ((b.ln_ff1, b.ff1a, b.ff1b),):
            out += [f32(ln.weight), f32(ln.bias), q8(w1.weight), f32(w1.bias), q8(w2.weight), f32(w2.bias)]
        out += [f32(b.ln_att.weight), f32(b.ln_att.bias), q8(b.qkv.weight), f32(b.qkv.bias),
                q8(b.out.weight), f32(b.out.bias),
                f32(b.ln_cv.weight), f32(b.ln_cv.bias), q8(b.pw_in.weight), f32(b.pw_in.bias),
                f32(b.dw.weight), f32(b.dw.bias), q8(b.pw_out.weight), f32(b.pw_out.bias),
                f32(b.ln_ff2.weight), f32(b.ln_ff2.bias), q8(b.ff2a.weight), f32(b.ff2a.bias),
                q8(b.ff2b.weight), f32(b.ff2b.bias), f32(b.ln_out.weight), f32(b.ln_out.bias)]
    out += [f32(m.ln_o.weight), f32(m.ln_o.bias), q8(m.cls.weight), f32(m.cls.bias)]
    body = b''.join(out)
    return b'RNN1' + struct.pack('<II', len(body), zlib.crc32(body)) + body


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('ckpt')
    ap.add_argument('blob')
    ap.add_argument('golden')
    ap.add_argument('--seconds', type=float, default=4.0)
    a = ap.parse_args()
    dev = 'cpu'
    m, ck = load(a.ckpt, dev, 'int8')         # weights rounded as stored
    m.float()
    blob = write_model(m)
    os.makedirs(os.path.dirname(os.path.abspath(a.blob)), exist_ok=True)
    open(a.blob, 'wb').write(blob)
    print("model step %s cfg %s -> %s, %d bytes" % (ck.get('step'), m.cfg, a.blob, len(blob)))

    # golden: one training-style clip at -6 dB (any channel), int16 as stored
    r = random.Random(1234)
    torch.manual_seed(1234)
    audio, labels, texts = R.synth_batch(1, a.seconds, r, dev, snr_range=(-6.0, -6.0))
    a16 = torch.clamp(torch.round(audio * AUDIO_SCALE), -32768, 32767)
    audio = a16 / AUDIO_SCALE
    with torch.no_grad():
        spec = R.front_end(audio)                          # [1, 1, T, 25]
        raw = front_raw(audio)
        lp = m(spec)[0]
    txt = R.decode(R.greedy(lp))
    T, N = spec.shape[2], lp.shape[0]
    g = (b'RNG1' + struct.pack('<III', audio.shape[1], T, N)
         + a16[0].numpy().astype('<i2').tobytes() + f32(raw[0]) + f32(spec[0, 0]) + f32(lp) + txt.encode() + b'\0')
    open(a.golden, 'wb').write(g)
    print("golden: %d samples, T %d, N %d, sent %r, got %r -> %s, %d bytes" % (audio.shape[1], T, N, texts[0], txt, a.golden, len(g)))


def front_raw(audio):
    """front_end without the normalisation (the magnitudes)."""
    saved = R.normalise
    try:
        R.normalise = lambda mag: mag
        return R.front_end(audio)[:, 0]
    finally:
        R.normalise = saved


if __name__ == '__main__':
    main()
