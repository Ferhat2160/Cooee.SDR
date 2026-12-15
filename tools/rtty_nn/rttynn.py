"""rttynn — a small neural RTTY demodulator for the Cooee SDR (step 1: data, model, training).

Everything the model sees is made here, on the GPU, the way the radio will make
it: real 16 kHz audio (as rtty_rx gets from dsp/rx_chain) -> mix the RTTY centre
(2210 Hz, mark below space, as rtty_rx's defaults for LSB) to 0 Hz -> FIR low
pass and decimate by 20 to 800 Hz complex -> STFT (24-sample Hann window in a
64-point FFT, hop 6 = 7.5 ms, 25 bins of 12.5 Hz = +-150 Hz) -> log1p of the
magnitude over a noise estimate from the window's 25 % quantile.

Network: the DeepCW narrow layout (two strided 3x3 convs + GroupNorm + ReLU,
linear to d, LayerNorm, sinusoidal positions, Conformer blocks, LayerNorm,
classifier, log-softmax), so decoders/deepcw_net.c can run it with other
sizes. Output: one frame per 30 ms, 32 Baudot codes + CTC blank (32).

Channel model for training and test: AWGN; flat Rayleigh fading; Watterson two
path (delay 0.5..2.5 ms, Doppler spread 0.1..1.5 Hz, sum-of-sinusoids); tuning
offset; baud error; keying shaped like a transmitter's; 1 / 1.5 / 2 stop bits;
steady mark or LTRS "diddles" when idle; sometimes a second carrier or RTTY
signal nearby. SNR: key-down signal power over noise in 2500 Hz (as DeepRTTY's
benchmark).
"""
import math
import random

import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F

FS = 16000           # audio rate (the radio's RX_FS_OUT)
FC = 2210.0          # RTTY centre in the audio (rtty_rx default)
DEC = 20             # -> 800 Hz complex
FSB = FS // DEC
NFFT, WIN, HOP = 64, 24, 6
KBIN = 12            # bins -KBIN..KBIN (25)
NBIN = 2 * KBIN + 1
NCLS = 33            # 32 codes + blank
BLANK = 32
LTRS_CODE, FIGS_CODE, SPACE_CODE = 0x1F, 0x1B, 0x04

# Baudot, as decoders/rtty_rx.c (US-TTY figures); '\0' = not printed
K_LTRS = ['\0', 'E', '\n', 'A', ' ', 'S', 'I', 'U', '\r', 'D', 'R', 'J', 'N', 'F', 'C', 'K',
          'T', 'Z', 'L', 'W', 'H', 'Y', 'P', 'Q', 'O', 'B', 'G', '\0', 'M', 'X', 'V', '\0']
K_FIGS = ['\0', '3', '\n', '-', ' ', '\a', '8', '7', '\r', '$', '4', "'", ',', '!', ':', '(',
          '5', '"', ')', '2', '#', '6', '0', '1', '9', '?', '&', '\0', '.', '/', ';', '\0']
L_OF = {c: i for i, c in enumerate(K_LTRS) if c not in '\0\r\n '}
F_OF = {c: i for i, c in enumerate(K_FIGS) if c not in '\0\r\n \a'}


def encode(text):
    """text -> Baudot codes, sent for a receiver with unshift-on-space (LTRS after a space)."""
    out, figs = [], False
    for ch in text:
        if ch == ' ':
            out.append(SPACE_CODE); figs = False
        elif ch == '\n':
            out += [0x08, 0x02]
        elif ch in L_OF:
            if figs: out.append(LTRS_CODE); figs = False
            out.append(L_OF[ch])
        elif ch in F_OF:
            if not figs: out.append(FIGS_CODE); figs = True
            out.append(F_OF[ch])
    return out


def decode(codes, usos=True):
    """Baudot codes -> text, starting in LTRS (as rtty_rx)."""
    s, figs = [], False
    for c in codes:
        if c == LTRS_CODE: figs = False; continue
        if c == FIGS_CODE: figs = True; continue
        ch = (K_FIGS if figs else K_LTRS)[c]
        if ch == ' ' and usos: figs = False
        if ch in '\0\r\a': continue
        s.append(ch)
    return ''.join(s)


# ---------------------------------------------------------------- text
_W = ("CQ DE TEST QRZ TU 599 5NN K KN BK SK TNX FER CALL UR RST NAME QTH HW AGN PSE QSL OK RR "
      "GL GE GM GA 73 DX RIG ANT WX TEMP ES FB OM BTU CFM NR CONTEST ROUNDUP WPX SPRINT").split()
_NAMES = "BOB JIM STEVE ANNA MARIA JOHN PETER LUIS KEN YURI HANS PAUL MIKE TOM SUE".split()
_QTH = "MELBOURNE PARIS TOKYO BERLIN DENVER OHIO TEXAS SYDNEY LIMA ROME OSLO".split()


def callsign(r):
    a = ''.join(r.choice('ABCDEFGHIJKLMNOPQRSTUVWXYZ') for _ in range(r.choice([1, 2, 2])))
    b = ''.join(r.choice('ABCDEFGHIJKLMNOPQRSTUVWXYZ') for _ in range(r.choice([1, 2, 3, 3])))
    c = a + str(r.randrange(10)) + b
    return c + ('/P' if r.random() < 0.05 else '')


def make_text(r, n):
    """About n characters: random letters, random letters + figures, or ham macros."""
    k = r.random()
    if k < 0.35:
        s = ''.join(r.choice('ABCDEFGHIJKLMNOPQRSTUVWXYZ') for _ in range(n))
        if r.random() < 0.5:   # some spaces
            s = ''.join(c if r.random() > 0.15 else ' ' for c in s)
        return s.strip() or 'E'
    if k < 0.5:
        al = 'ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789 -/?.,'
        return ''.join(r.choice(al) for _ in range(n)).strip() or 'T'
    parts = []
    while sum(len(p) + 1 for p in parts) < n:
        t = r.random()
        if t < 0.25: parts.append(callsign(r))
        elif t < 0.4: parts.append(str(r.choice([599, 579, 589, 5, 59])) if r.random() < 0.5 else '%03d' % r.randrange(1000))
        elif t < 0.47: parts.append(r.choice(_NAMES))
        elif t < 0.52: parts.append(r.choice(_QTH))
        elif t < 0.55: parts.append('RYRYRY')
        else: parts.append(r.choice(_W))
    return ' '.join(parts)[:n].strip() or 'K'


# ---------------------------------------------------------------- keying
def keying(codes, baud, stop, fs, lead_idle, diddle, r, pauses=True):
    """Per-sample tone state for a transmission: +1 mark, -1 space.
    Returns (state int8 array, list of (start, end) sample spans per code)."""
    bit = fs / baud
    seg, spans, t = [], [], 0.0

    def put(v, nbits):
        nonlocal t
        a, t2 = int(round(t)), t + nbits * bit
        seg.append((v, int(round(t2)) - a))
        t = t2

    def char(c):
        s0 = int(round(t))
        put(-1, 1)
        for i in range(5): put(1 if (c >> i) & 1 else -1, 1)
        put(1, stop)
        spans.append((s0, int(round(t))))

    # idle before
    if diddle:
        for _ in range(int(lead_idle * baud / 7.5)): char(LTRS_CODE)
    else:
        put(1, lead_idle * baud)
    for c in codes:
        char(c)
        if pauses and r.random() < 0.03: put(1, r.uniform(0.5, 6.0))     # a pause (typing)
    put(1, r.uniform(1.0, 5.0) if pauses else 10.0)      # tests: carrier on to the window's end
    st = np.concatenate([np.full(n, v, np.int8) for v, n in seg]) if seg else np.zeros(0, np.int8)
    return st, spans


# ---------------------------------------------------------------- synthesis (GPU)
def _gauss_kernel(ms, fs, dev):
    s = ms * 1e-3 * fs
    n = int(3 * s) | 1
    x = torch.arange(n, device=dev) - n // 2
    k = torch.exp(-0.5 * (x / max(s, 1e-3)) ** 2)
    return (k / k.sum()).view(1, 1, -1)


def _fading(n, fs, fd, dev, K=16):
    """Unit-power complex fading, Doppler spread ~fd Hz (sum of sinusoids)."""
    t = torch.arange(n, device=dev, dtype=torch.float64) / fs
    th = torch.rand(K, device=dev, dtype=torch.float64) * 2 * math.pi
    ph = torch.rand(K, device=dev, dtype=torch.float64) * 2 * math.pi
    f = fd * torch.cos(th)
    g = torch.exp(1j * (2 * math.pi * f[:, None] * t[None, :] + ph[:, None])).sum(0) / math.sqrt(K)
    return g.to(torch.complex64)


def synth_batch(B, seconds, r, dev, snr_range=(-16.0, 8.0), test=None):
    """B windows of real 16 kHz audio and their labels.
    test: dict for fixed test conditions {'snr', 'chan', 'text_kind'}, else random.
    Returns audio [B, N] float32 (on dev), list of label code lists, list of texts."""
    N = int(seconds * FS)
    S = np.zeros((B, N), np.float32)            # tone state +1 mark / -1 space / 0
    ON = np.zeros((B, N), np.float32)
    P = {k: np.zeros(B) for k in ('off', 'drift', 'snr', 'shift', 'ksm', 'ph', 'tau', 'fd', 'chan', 'qrm', 'qf', 'qa')}
    labels, texts = [], []
    for b in range(B):
        if test:
            baud, stop, off, drift = 45.45, 1.5, r.uniform(-5, 5), 0.0
            snr, chan = test['snr'], test['chan']
            diddle, lead_idle, t0 = False, 0.5, 0             # carrier on for the whole clip
            txt = make_text(_KindRand(r, test.get('text_kind')), 30)
            shift, ksm = 170.0, 2.0
        else:
            baud = 45.45 * (1 + r.uniform(-0.01, 0.01))
            stop = r.choice([1.5, 1.5, 1.5, 1.0, 2.0])
            off = r.uniform(-40, 40) if r.random() < 0.7 else r.uniform(-5, 5)
            drift = r.uniform(-2, 2) if r.random() < 0.2 else 0.0
            snr = r.uniform(*snr_range)
            u = r.random()
            chan = 'awgn' if u < 0.4 else ('flat' if u < 0.55 else 'watterson')
            diddle = r.random() < 0.3
            lead_idle = r.uniform(0.0, 1.0)
            v = r.random()
            t0 = int(r.uniform(-3.0, 0.0) * FS) if v < 0.4 else int(r.uniform(0, seconds * 0.5) * FS)
            txt = make_text(r, r.randint(10, 70))
            shift, ksm = 170.0 * (1 + r.uniform(-0.03, 0.03)), r.uniform(1.0, 4.0)
        codes = [LTRS_CODE] + encode(txt)
        st, spans = keying(codes, baud, stop, FS, lead_idle, diddle, r, pauses=not test)
        if not test and r.random() < 0.15:
            st = st[:int(r.uniform(0.3, 1.0) * len(st))]
        a0, a1 = max(t0, 0), min(t0 + len(st), N)
        if a1 > a0:
            S[b, a0:a1] = st[a0 - t0:a1 - t0]
            ON[b, a0:a1] = 1
        lab = [c for c, (p, q) in zip(_codes_with_idle(codes, st, spans), spans)
               if p + t0 >= 0 and q + t0 <= min(N, t0 + len(st))]
        if test: assert len(lab) == len(codes), (len(lab), len(codes), txt)
        labels.append(lab); texts.append(txt)
        if chan == 'flat': tau, fd, ci = 0.0, r.uniform(0.1, 1.0), 1
        elif chan == 'watterson': tau, fd, ci = r.uniform(0.5e-3, 2.5e-3), r.uniform(0.1, 1.5), 2
        elif chan == 'wmod': tau, fd, ci = 1e-3, 0.5, 2
        elif chan == 'wpoor': tau, fd, ci = 2e-3, 1.0, 2
        else: tau, fd, ci = 0.0, 0.0, 0
        qrm = 0 if test or r.random() >= 0.2 else (1 if r.random() < 0.5 else 2)
        for k, v in (('off', off), ('drift', drift), ('snr', snr), ('shift', shift), ('ksm', ksm),
                     ('ph', r.uniform(0, 2 * math.pi)), ('tau', tau), ('fd', fd), ('chan', ci), ('qrm', qrm),
                     ('qf', r.choice([-1, 1]) * r.uniform(100, 400)), ('qa', 10 ** (r.uniform(-15, 6) / 20))):
            P[k][b] = v
    T = lambda k: torch.tensor(P[k], device=dev, dtype=torch.float64).view(B, 1)
    tt = (torch.arange(N, device=dev, dtype=torch.float64) / FS).view(1, N)
    # keying shape: Gaussian, per-row width (grouped conv with per-row kernels)
    sv = torch.from_numpy(S).to(dev)
    kn = 3 * int(4.0e-3 * FS) | 1
    xk = (torch.arange(kn, device=dev) - kn // 2).float().view(1, -1)
    sk = torch.tensor(P['ksm'], device=dev, dtype=torch.float32).view(B, 1) * 1e-3 * FS
    ker = torch.exp(-0.5 * (xk / sk) ** 2); ker = ker / ker.sum(1, keepdim=True)
    sv = F.conv1d(sv.unsqueeze(0), ker.unsqueeze(1), padding=kn // 2, groups=B).squeeze(0)
    ev = F.conv1d(torch.from_numpy(ON).to(dev).unsqueeze(1), _gauss_kernel(3.0, FS, dev), padding='same').squeeze(1)
    freq = T('off') + T('drift') * (tt / seconds) - sv.double() * T('shift') / 2
    ph = 2 * math.pi * torch.cumsum(freq, 1) / FS + T('ph')
    bb = (ev.double() * torch.exp(1j * ph)).to(torch.complex64)
    del freq, ph
    chan = torch.tensor(P['chan'], device=dev).view(B, 1)
    fdv = torch.tensor(P['fd'], device=dev, dtype=torch.float32).view(B, 1)
    tf = tt.float()

    def fading():
        g = torch.zeros(B, N, dtype=torch.complex64, device=dev)
        K = 12
        for _ in range(K):
            th = torch.rand(B, 1, device=dev) * 2 * math.pi
            p0 = torch.rand(B, 1, device=dev) * 2 * math.pi
            g += torch.exp(1j * (2 * math.pi * fdv * torch.cos(th) * tf + p0))
        return g / math.sqrt(K)

    if (chan > 0).any():
        g1 = fading()
        d = torch.tensor(np.round(P['tau'] * FS).astype(np.int64), device=dev)
        idx = (torch.arange(N, device=dev).view(1, N) - d.view(B, 1)).clamp(min=0)
        bb2 = torch.gather(bb, 1, idx) * (torch.arange(N, device=dev).view(1, N) >= d.view(B, 1))
        g2 = fading()
        faded = torch.where(chan == 2, (bb * g1 + bb2 * g2) / math.sqrt(2), bb * g1)
        bb = torch.where(chan > 0, faded, bb)
    qrm = torch.tensor(P['qrm'], device=dev).view(B, 1)
    if (qrm > 0).any():
        key = (torch.rand(B, int(seconds * 20) + 1, device=dev) < 0.6).float().repeat_interleave(FS // 20, 1)[:, :N]
        q1 = torch.exp(1j * (2 * math.pi * T('qf') * tt)).to(torch.complex64) * key
        bits = (torch.rand(B, int(seconds * 46) + 1, device=dev) < 0.5).float().repeat_interleave(int(FS / 45.45), 1)
        bits = F.pad(bits, (0, max(0, N - bits.shape[1])))[:, :N]
        q2 = torch.exp(1j * 2 * math.pi * torch.cumsum(T('qf') - (bits * 2 - 1).double() * 85, 1) / FS).to(torch.complex64)
        qa = torch.tensor(P['qa'], device=dev, dtype=torch.float32).view(B, 1)
        bb = bb + qa * torch.where(qrm == 1, q1, torch.where(qrm == 2, q2, torch.zeros_like(q1)))
    x = (bb * torch.exp(1j * 2 * math.pi * FC * tt).to(torch.complex64)).real
    sigma = torch.sqrt(0.5 / 10 ** (T('snr') / 10) / 2500 * (FS / 2)).float()
    return x + sigma * torch.randn(B, N, device=dev), labels, texts


def _codes_with_idle(codes, st, spans):
    """Codes in the order of spans: diddles (LTRS) first, then the message."""
    nd = len(spans) - len(codes)
    return [LTRS_CODE] * nd + codes


class _KindRand(random.Random):
    """make_text with the text kind forced (test sets)."""
    def __init__(self, r, kind):
        super().__init__(r.random())
        self.kind = kind
        self.first = True

    def random(self):
        if self.first and self.kind is not None:
            self.first = False
            return {'random': 0.1, 'mixed': 0.4, 'macro': 0.9}[self.kind]
        return super().random()


# ---------------------------------------------------------------- front end
_fir_cache = {}


def fir(dev):
    if dev not in _fir_cache:
        n = 241
        x = np.arange(n) - (n - 1) / 2
        fc = 330.0 / FS
        h = 2 * fc * np.sinc(2 * fc * x) * np.blackman(n)
        h /= h.sum()
        _fir_cache[dev] = torch.tensor(h, dtype=torch.float32, device=dev).view(1, 1, -1)
    return _fir_cache[dev]


def front_end(audio):
    """[B, N] real 16 kHz -> [B, 1, T, 25] normalised spectrogram (T = (N/20 - 24) / 6 + 1)."""
    B, N = audio.shape
    dev = audio.device
    t = torch.arange(N, device=dev, dtype=torch.float64) / FS
    lo = torch.exp(-1j * 2 * math.pi * FC * t).to(torch.complex64)
    z = audio * lo
    h = fir(dev)
    zr = F.conv1d(z.real.unsqueeze(1), h, stride=DEC).squeeze(1)
    zi = F.conv1d(z.imag.unsqueeze(1), h, stride=DEC).squeeze(1)
    zb = torch.complex(zr, zi)                                    # [B, M] at 800 Hz
    fr = zb.unfold(1, WIN, HOP)                                   # [B, T, 24]
    w = torch.hann_window(WIN, periodic=True, device=dev)
    spec = torch.fft.fft(fr * w, n=NFFT, dim=-1)                  # bins 0..63
    idx = torch.arange(-KBIN, KBIN + 1, device=dev) % NFFT
    mag = spec[..., idx].abs()                                    # [B, T, 25], -150..+150 Hz
    return normalise(mag).unsqueeze(1)


def normalise(mag):
    B = mag.shape[0]
    flat = mag.reshape(B, -1)
    q = torch.quantile(flat, 0.25, dim=1) / 0.7585276164
    mx = flat.max(1).values
    noise = torch.maximum(torch.maximum(q, mx * 1e-3), torch.full_like(q, 1e-9))
    return torch.log1p(mag / noise.view(B, 1, 1))


# ---------------------------------------------------------------- model
class Block(nn.Module):
    def __init__(self, d, ff, h, k):
        super().__init__()
        self.h = h
        self.ln_ff1, self.ff1a, self.ff1b = nn.LayerNorm(d), nn.Linear(d, ff), nn.Linear(ff, d)
        self.ln_att, self.qkv, self.out = nn.LayerNorm(d), nn.Linear(d, 3 * d), nn.Linear(d, d)
        self.ln_cv, self.pw_in = nn.LayerNorm(d), nn.Linear(d, 2 * d)
        self.dw = nn.Conv1d(d, d, k, padding=k // 2, groups=d)
        self.pw_out = nn.Linear(d, d)
        self.ln_ff2, self.ff2a, self.ff2b = nn.LayerNorm(d), nn.Linear(d, ff), nn.Linear(ff, d)
        self.ln_out = nn.LayerNorm(d)

    def forward(self, x):
        x = x + 0.5 * self.ff1b(F.silu(self.ff1a(self.ln_ff1(x))))
        B, T, D = x.shape
        q, k, v = self.qkv(self.ln_att(x)).view(B, T, 3, self.h, D // self.h).permute(2, 0, 3, 1, 4)
        a = F.scaled_dot_product_attention(q, k, v).transpose(1, 2).reshape(B, T, D)
        x = x + self.out(a)
        c = F.glu(self.pw_in(self.ln_cv(x)), dim=-1).transpose(1, 2)
        c = F.silu(self.dw(c)).transpose(1, 2)
        x = x + self.pw_out(c)
        x = x + 0.5 * self.ff2b(F.silu(self.ff2a(self.ln_ff2(x))))
        return self.ln_out(x)


class Net(nn.Module):
    def __init__(self, d=64, ff=128, heads=4, blocks=3, k=15, c1=12, c2=24):
        super().__init__()
        self.cfg = dict(d=d, ff=ff, heads=heads, blocks=blocks, k=k, c1=c1, c2=c2)
        self.c1 = nn.Conv2d(1, c1, 3, stride=2, padding=1, bias=False)
        self.g1 = nn.GroupNorm(c1 // 2, c1)
        self.c2 = nn.Conv2d(c1, c2, 3, stride=2, padding=1, bias=False)
        self.g2 = nn.GroupNorm(c2 // 3, c2)
        f2 = ((NBIN + 1) // 2 + 1) // 2                           # 25 -> 13 -> 7
        self.inp = nn.Linear(c2 * f2, d)
        self.ln_in = nn.LayerNorm(d)
        self.blocks = nn.ModuleList(Block(d, ff, heads, k) for _ in range(blocks))
        self.ln_o = nn.LayerNorm(d)
        self.cls = nn.Linear(d, NCLS)
        self.d = d

    def forward(self, s):                                         # s [B, 1, T, 25]
        x = F.relu(self.g1(self.c1(s)))
        x = F.relu(self.g2(self.c2(x)))                           # [B, c2, T/4, 7]
        B, C, T, Fq = x.shape
        x = self.ln_in(self.inp(x.permute(0, 2, 1, 3).reshape(B, T, C * Fq)))
        pos = torch.arange(T, device=s.device, dtype=torch.float32)[:, None]
        div = torch.exp(torch.arange(0, self.d, 2, device=s.device, dtype=torch.float32) * (-math.log(10000.0) / self.d))
        pe = torch.zeros(T, self.d, device=s.device)
        pe[:, 0::2], pe[:, 1::2] = torch.sin(pos * div), torch.cos(pos * div)
        x = x + pe
        for b in self.blocks: x = b(x)
        return F.log_softmax(self.cls(self.ln_o(x)), dim=-1)     # [B, T', 33]


def greedy(lp):
    """[T, 33] log-probs -> code list (CTC collapse)."""
    best = lp.argmax(-1).tolist()
    out, prev = [], BLANK
    for c in best:
        if c != prev and c != BLANK: out.append(c)
        prev = c
    return out


def lev(a, b):
    if not a: return len(b)
    prev = list(range(len(b) + 1))
    for i, ca in enumerate(a, 1):
        cur = [i]
        for j, cb in enumerate(b, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (ca != cb)))
        prev = cur
    return prev[-1]


def lev_msg(ref, got):
    """Edit distance of ref against the best-matching substring of got: output
    before and after the message (junk decoded from the idle tone) is free."""
    if not ref: return 0
    prev = [0] * (len(got) + 1)                     # free prefix
    for i, ca in enumerate(ref, 1):
        cur = [i]
        for j, cb in enumerate(got, 1):
            cur.append(min(prev[j] + 1, cur[j - 1] + 1, prev[j - 1] + (ca != cb)))
        prev = cur
    return min(prev)                                # free suffix
