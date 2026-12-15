#!/usr/bin/env python3
"""DeepCW narrow model: export weights for the firmware and write the host test golden.

The model is the single-signal ("narrow", 3-bin) English CW model from
https://github.com/e04/web-deep-cw-decoder (MIT, (c) 2026 e04), file
public/models/en_narrow/4C1FFB1B-6F80-4B73-A5D2-6089EAF8E102 (an ONNX file).

  deepcw_export.py MODEL.onnx                 check the graph, write third_party/deepcw/model_en_narrow.bin
  deepcw_export.py MODEL.onnx --golden FILE   also write the host test golden (see host/test_deepcw.c)

Needs only numpy: the ONNX protobuf is read by the small parser below, and the
golden output comes from running the ONNX graph itself, node by node
(run_graph), so it is independent of the C port it checks.

The .bin layout (little endian): "DCW3", u32 body bytes, u32 CRC-32 of the
body, then each tensor of layout() in order: the matrices (Q8: the Conformer
blocks, the input projection and the classifier) as float32 scale[rows] then
int8 q[rows][cols], w = q * scale (per output row, symmetric), zero padded to
a multiple of 4 bytes; everything else as float32. decoders/deepcw_net.c reads
them in the same order. (int8 keeps the firmware well under 1 MB: the radio's
ROM bootloader cannot write flash bank 2. DCW2 had half floats: 428 KB.)
"""
import struct
import sys
import zlib

import numpy as np

# ---------------------------------------------------------------- ONNX reader

def _varint(b, i):
    r = s = 0
    while True:
        c = b[i]; i += 1
        r |= (c & 0x7F) << s; s += 7
        if c < 0x80:
            return r, i

def _fields(b):
    i = 0
    while i < len(b):
        k, i = _varint(b, i)
        f, w = k >> 3, k & 7
        if w == 0:
            v, i = _varint(b, i)
        elif w == 1:
            v = b[i:i + 8]; i += 8
        elif w == 5:
            v = b[i:i + 4]; i += 4
        elif w == 2:
            n, i = _varint(b, i); v = b[i:i + n]; i += n
        else:
            raise ValueError("wire type %d" % w)
        yield f, w, v

def _packed(v, w):
    if w == 0:
        return [v]
    out, j = [], 0
    while j < len(v):
        x, j = _varint(v, j); out.append(x)
    return out

def _sint(x):
    return x - (1 << 64) if x >= 1 << 63 else x

_DT = {1: np.float32, 2: np.uint8, 3: np.int8, 6: np.int32, 7: np.int64, 9: np.bool_, 11: np.float64}

def _tensor(v):
    dims, typ, name, raw, fl, i64, i32 = [], 0, "", None, [], [], []
    for f, w, x in _fields(v):
        if f == 1: dims += _packed(x, w)
        elif f == 2: typ = x
        elif f == 8: name = x.decode()
        elif f == 9: raw = x
        elif f == 4: fl += list(struct.unpack("<%df" % (len(x) // 4), x)) if w == 2 else [struct.unpack("<f", x)[0]]
        elif f == 7: i64 += [_sint(y) for y in _packed(x, w)]
        elif f == 5: i32 += [_sint(y) for y in _packed(x, w)]
    dt = _DT[typ]
    if raw is not None: a = np.frombuffer(raw, dtype=dt).copy()
    elif fl: a = np.array(fl, dtype=dt)
    elif i64: a = np.array(i64, dtype=dt)
    elif i32: a = np.array(i32, dtype=dt)
    else: a = np.zeros(0, dtype=dt)
    return name, a.reshape([int(d) for d in dims])

def _attr(v):
    name, val, ints, floats = "", None, [], []
    for f, w, x in _fields(v):
        if f == 1: name = x.decode()
        elif f == 2: val = struct.unpack("<f", x)[0]
        elif f == 3: val = _sint(x)
        elif f == 4: val = x.decode("latin1")
        elif f == 5: val = _tensor(x)[1]
        elif f == 7: floats += list(struct.unpack("<%df" % (len(x) // 4), x)) if w == 2 else [struct.unpack("<f", x)[0]]
        elif f == 8: ints += [_sint(y) for y in _packed(x, w)]
    if ints: val = ints
    if floats: val = floats
    return name, val

def _node(v):
    n = dict(op="", ins=[], outs=[], attrs={})
    for f, w, x in _fields(v):
        if f == 1: n["ins"].append(x.decode())
        elif f == 2: n["outs"].append(x.decode())
        elif f == 4: n["op"] = x.decode()
        elif f == 5:
            k, a = _attr(x); n["attrs"][k] = a
    return n

def load_onnx(path):
    b = open(path, "rb").read()
    g = [v for f, w, v in _fields(b) if f == 7][0]
    nodes, inits, inputs, outputs = [], {}, [], []
    for f, w, v in _fields(g):
        if f == 1: nodes.append(_node(v))
        elif f == 5:
            n, a = _tensor(v); inits[n] = a
        elif f == 11: inputs.append([x.decode() for ff, ww, x in _fields(v) if ff == 1][0])
        elif f == 12: outputs.append([x.decode() for ff, ww, x in _fields(v) if ff == 1][0])
    return nodes, inits, inputs, outputs

# ------------------------------------------------- reference graph interpreter

def _conv(x, w, b, a):
    """ONNX Conv, NCHW / NCW, float32."""
    nd = w.ndim - 2
    strides = a.get("strides", [1] * nd); pads = a.get("pads", [0] * 2 * nd)
    group = a.get("group", 1)
    if a.get("dilations", [1] * nd) != [1] * nd or a.get("auto_pad", "NOTSET") != "NOTSET":
        raise NotImplementedError("conv attrs")
    if nd == 1:
        x = x[:, :, None, :]; w = w[:, :, None, :]
        strides = [1] + strides; pads = [0, pads[0], 0, pads[1]]
    N, C, H, W = x.shape
    O, Cg, KH, KW = w.shape
    xp = np.zeros((N, C, H + pads[0] + pads[2], W + pads[1] + pads[3]), np.float32)
    xp[:, :, pads[0]:pads[0] + H, pads[1]:pads[1] + W] = x
    OH = (xp.shape[2] - KH) // strides[0] + 1
    OW = (xp.shape[3] - KW) // strides[1] + 1
    y = np.zeros((N, O, OH, OW), np.float32)
    og = O // group
    for gi in range(group):
        xs = xp[:, gi * Cg:(gi + 1) * Cg]
        ws = w[gi * og:(gi + 1) * og]
        for kh in range(KH):
            for kw in range(KW):
                patch = xs[:, :, kh:kh + strides[0] * OH:strides[0], kw:kw + strides[1] * OW:strides[1]]
                y[:, gi * og:(gi + 1) * og] += np.einsum("nchw,oc->nohw", patch, ws[:, :, kh, kw]).astype(np.float32)
    if b is not None:
        y += b[None, :, None, None]
    return y[:, :, 0, :] if nd == 1 else y

def _layernorm(x, g, b, eps, axis):
    assert axis == -1
    m = x.mean(-1, keepdims=True, dtype=np.float32)
    v = ((x - m) ** 2).mean(-1, keepdims=True, dtype=np.float32)
    return ((x - m) / np.sqrt(v + np.float32(eps)) * g + b).astype(np.float32)

def run_graph(nodes, inits, inputs, outputs, feed):
    env = dict(inits); env.update(feed)
    f32 = np.float32
    for n in nodes:
        op, a = n["op"], n["attrs"]
        x = [env[i] if i else None for i in n["ins"]]
        if op == "Shape":
            s = np.array(x[0].shape, np.int64); y = s[a.get("start", 0):a.get("end", len(s))]
        elif op == "Squeeze":
            y = np.squeeze(x[0], axis=tuple(int(i) for i in x[1])) if len(x) > 1 else np.squeeze(x[0])
        elif op == "Unsqueeze":
            y = x[0]
            for ax in sorted(int(i) % (y.ndim + len(x[1])) for i in x[1]):
                y = np.expand_dims(y, ax)
        elif op == "QuantizeLinear":
            zp = x[2]; info = np.iinfo(zp.dtype)
            y = np.clip(np.rint(x[0] / x[1]) + zp.astype(f32), info.min, info.max).astype(zp.dtype)
        elif op == "DequantizeLinear":
            q, s, zp = x; ax = a.get("axis", 1)
            if s.ndim == 1 and q.ndim > 1:
                shp = [1] * q.ndim; shp[ax] = -1; s = s.reshape(shp); zp = zp.reshape(shp)
            y = ((q.astype(np.int32) - zp.astype(np.int32)).astype(f32) * s).astype(f32)
        elif op == "Conv":
            y = _conv(x[0], x[1], x[2] if len(x) > 2 else None, a)
        elif op == "Reshape":
            shp = [int(d) for d in x[1]]
            if not a.get("allowzero", 0):
                shp = [x[0].shape[i] if d == 0 else d for i, d in enumerate(shp)]
            y = x[0].reshape(shp)
        elif op == "InstanceNormalization":
            v = x[0]; axes = tuple(range(2, v.ndim))
            m = v.mean(axes, keepdims=True, dtype=f32); var = ((v - m) ** 2).mean(axes, keepdims=True, dtype=f32)
            shp = [1, -1] + [1] * (v.ndim - 2)
            y = ((v - m) / np.sqrt(var + f32(a["epsilon"])) * x[1].reshape(shp) + x[2].reshape(shp)).astype(f32)
        elif op == "Mul": y = x[0] * x[1]
        elif op == "Add": y = x[0] + x[1]
        elif op == "Div":
            y = (x[0] // x[1]) if x[0].dtype.kind == "i" else x[0] / x[1]
        elif op == "Relu": y = np.maximum(x[0], 0).astype(x[0].dtype)
        elif op == "Sigmoid": y = (1 / (1 + np.exp(-x[0]))).astype(f32)
        elif op == "Sin": y = np.sin(x[0]).astype(f32)
        elif op == "Cos": y = np.cos(x[0]).astype(f32)
        elif op == "Transpose": y = np.transpose(x[0], a["perm"])
        elif op == "Concat": y = np.concatenate(x, axis=a["axis"])
        elif op == "MatMul": y = np.matmul(x[0], x[1]).astype(f32)
        elif op == "Gemm":
            A = x[0].T if a.get("transA", 0) else x[0]; B = x[1].T if a.get("transB", 0) else x[1]
            y = (f32(a.get("alpha", 1.0)) * (A @ B) + f32(a.get("beta", 1.0)) * x[2]).astype(f32)
        elif op == "LayerNormalization":
            y = _layernorm(x[0], x[1], x[2], a["epsilon"], a.get("axis", -1))
        elif op == "Cast":
            y = x[0].astype({1: f32, 7: np.int64}[a["to"]])
        elif op == "Range": y = np.arange(x[0], x[1], x[2]).astype(x[0].dtype)
        elif op == "Expand": y = x[0] * np.ones([int(d) for d in x[1]], x[0].dtype)
        elif op == "Gather": y = np.take(x[0], x[1], axis=a.get("axis", 0))
        elif op == "Slice":
            v = x[0]; starts, ends = x[1], x[2]
            axes = x[3] if len(x) > 3 and x[3] is not None else range(len(starts))
            steps = x[4] if len(x) > 4 and x[4] is not None else [1] * len(starts)
            sl = [slice(None)] * v.ndim
            for s, e, ax, st in zip(starts, ends, axes, steps):
                big = 1 << 62
                s = int(s); e = int(e)
                e = None if e >= big else e; s = 0 if s <= -big else s
                sl[int(ax)] = slice(s, e, int(st))
            y = v[tuple(sl)]
        elif op == "ScatterND":
            assert a.get("reduction", "none") == "none"
            y = x[0].copy()
            for idx in np.ndindex(x[1].shape[:-1]):
                y[tuple(x[1][idx])] = x[2][idx]
        elif op == "Split":
            k = a["num_outputs"]; ys = np.split(x[0], k, axis=a["axis"])
            for o, v in zip(n["outs"], ys): env[o] = v
            continue
        elif op == "Softmax":
            v = x[0] - x[0].max(-1, keepdims=True); e = np.exp(v); y = (e / e.sum(-1, keepdims=True)).astype(f32)
        elif op == "LogSoftmax":
            v = x[0] - x[0].max(-1, keepdims=True); y = (v - np.log(np.exp(v).sum(-1, keepdims=True))).astype(f32)
        else:
            raise NotImplementedError(op)
        env[n["outs"][0]] = y
    return [env[o] for o in outputs]

# ----------------------------------------------------------- weight export

D, FF, NB, NCLS, KDW = 64, 128, 3, 42, 15
SRC = {}        # exported tensor name -> ONNX initializer it comes from
TRANS = set()   # exported names stored transposed in the ONNX graph ([in,out] MatMul weights)

def collect(nodes, inits):
    """Name every weight the C port needs, from the graph (biases name the MatMuls)."""
    prod = {o: n for n in nodes for o in n["outs"]}
    cons = {}
    for n in nodes:
        for i in n["ins"]:
            cons.setdefault(i, []).append(n)
    W = {}
    SRC.clear(); TRANS.clear()
    for n in nodes:
        if n["op"] == "MatMul" and n["ins"][1] in inits:
            add = [c for c in cons[n["outs"][0]] if c["op"] == "Add"][0]
            bias = [i for i in add["ins"] if i in inits][0]
            role = bias[:-len("_bias")] if bias.endswith("in_proj_bias") else bias.rsplit(".", 1)[0]
            W[role + ".weight"] = inits[n["ins"][1]].T.copy()      # [in,out] -> [out,in]
            SRC[role + ".weight"] = n["ins"][1]
            TRANS.add(role + ".weight")
            W[role + ".bias"] = inits[bias]
        elif n["op"] == "Gemm":
            assert n["attrs"].get("transB") == 1
            W[n["ins"][1]] = inits[n["ins"][1]]                    # already [out,in]
            SRC[n["ins"][1]] = n["ins"][1]
            W[n["ins"][2]] = inits[n["ins"][2]]
    for k, v in inits.items():
        if k.endswith((".weight", ".bias")) and k not in W:
            W[k] = v; SRC[k] = k
    # frontend: int8 weights, per-output-channel scale, zero point 0
    for i in (0, 1):
        q = inits["frontend_qdq_%d_weight_int8" % i]; s = inits["frontend_qdq_%d_weight_scale" % i]
        assert not inits["frontend_qdq_%d_weight_zero_point" % i].any()
        assert not inits["frontend_qdq_%d_input_zero_point" % i].any()
        assert inits["frontend_qdq_%d_input_zero_point" % i].dtype == np.uint8
        W["frontend.conv%d" % i] = (q.astype(np.int32).astype(np.float32) * s[:, None, None, None]).astype(np.float32)
        W["frontend.qscale%d" % i] = inits["frontend_qdq_%d_input_scale" % i].reshape(1)
    # group norm affine: the Mul/Add after each InstanceNormalization
    gn = [n for n in nodes if n["op"] == "InstanceNormalization"]
    for i, n in enumerate(gn):
        assert np.all(inits[n["ins"][1]] == 1) and not inits[n["ins"][2]].any()
        x = n["outs"][0]
        while True:
            c = cons[x][0]
            if c["op"] == "Mul" and any(j in inits and inits[j].ndim == 3 for j in c["ins"]):
                W["frontend.gn%d.weight" % i] = inits[[j for j in c["ins"] if j in inits][0]].ravel()
            if c["op"] == "Add" and any(j in inits and inits[j].ndim == 3 for j in c["ins"]):
                W["frontend.gn%d.bias" % i] = inits[[j for j in c["ins"] if j in inits][0]].ravel()
                break
            x = c["outs"][0]
    W["pe.exp"] = inits["exp"]
    # constants the C code hard-wires
    assert float(inits["val_157"]) == 0.5 and float(inits["val_223"][0]) == 0.5
    assert [int(v) for v in inits["val_13"]] == [0, 6, -1] and [int(v) for v in inits["val_44"]] == [0, 8, -1]
    assert int(inits["val_186"][0]) == 4 and int(inits["val_172"][0]) == 16
    return W

def layout():
    """(name, shape) in .bin order; mirrors deepcw_net.c."""
    L = [("frontend.conv0", (12, 1, 3, 3)), ("frontend.gn0.weight", (12,)), ("frontend.gn0.bias", (12,)),
         ("frontend.conv1", (24, 12, 3, 3)), ("frontend.gn1.weight", (24,)), ("frontend.gn1.bias", (24,)),
         ("frontend.qscale0", (1,)), ("frontend.qscale1", (1,)),
         ("input_projection.weight", (D, 24)), ("input_projection.bias", (D,)),
         ("input_norm.weight", (D,)), ("input_norm.bias", (D,)), ("pe.exp", (D // 2,))]
    for b in range(NB):
        p = "encoder.%d." % b
        L += [(p + "ffn1.norm.weight", (D,)), (p + "ffn1.norm.bias", (D,)),
              (p + "ffn1.linear1.weight", (FF, D)), (p + "ffn1.linear1.bias", (FF,)),
              (p + "ffn1.linear2.weight", (D, FF)), (p + "ffn1.linear2.bias", (D,)),
              (p + "attn_norm.weight", (D,)), (p + "attn_norm.bias", (D,)),
              (p + "self_attn.in_proj.weight", (3 * D, D)), (p + "self_attn.in_proj.bias", (3 * D,)),
              (p + "self_attn.out_proj.weight", (D, D)), (p + "self_attn.out_proj.bias", (D,)),
              (p + "conv_module.norm.weight", (D,)), (p + "conv_module.norm.bias", (D,)),
              (p + "conv_module.pointwise_in.weight", (2 * D, D, 1)), (p + "conv_module.pointwise_in.bias", (2 * D,)),
              (p + "conv_module.depthwise.weight", (D, 1, KDW)), (p + "conv_module.depthwise.bias", (D,)),
              (p + "conv_module.pointwise_out.weight", (D, D, 1)), (p + "conv_module.pointwise_out.bias", (D,)),
              (p + "ffn2.norm.weight", (D,)), (p + "ffn2.norm.bias", (D,)),
              (p + "ffn2.linear1.weight", (FF, D)), (p + "ffn2.linear1.bias", (FF,)),
              (p + "ffn2.linear2.weight", (D, FF)), (p + "ffn2.linear2.bias", (D,)),
              (p + "final_norm.weight", (D,)), (p + "final_norm.bias", (D,))]
    L += [("output_norm.weight", (D,)), ("output_norm.bias", (D,)),
          ("classifier.weight", (NCLS, D)), ("classifier.bias", (NCLS,))]
    return L

Q8 = ("ffn1.linear1.weight", "ffn1.linear2.weight", "ffn2.linear1.weight", "ffn2.linear2.weight",
      "self_attn.in_proj.weight", "self_attn.out_proj.weight",
      "conv_module.pointwise_in.weight", "conv_module.pointwise_out.weight",
      "input_projection.weight", "classifier.weight")

def q8(a):
    """per-row symmetric int8: (bytes for the .bin, the dequantised array)"""
    w = a.reshape(a.shape[0], -1).astype(np.float32)
    s = (np.maximum(np.abs(w).max(1), 1e-12) / 127).astype(np.float32)
    q = np.clip(np.round(w / s[:, None]), -127, 127).astype(np.int8)
    b = s.astype("<f4").tobytes() + q.tobytes()
    return b + b"\0" * (-len(b) % 4), (q.astype(np.float32) * s[:, None]).reshape(a.shape)

def export(W):
    """the .bin, and W with the int8 tensors as stored (what the firmware computes with)"""
    parts, n, Wq = [], 0, dict(W)
    for name, shp in layout():
        a = W[name]
        if a.shape != shp:
            raise ValueError("%s: %s, want %s" % (name, a.shape, shp))
        if name.endswith(Q8):
            b, Wq[name] = q8(a)
            parts.append(b)
        else:
            parts.append(a.astype("<f4").ravel().tobytes())
        n += a.size
    body = b"".join(parts)
    return b"DCW3" + struct.pack("<II", len(body), zlib.crc32(body)) + body, n, Wq

# --------------------------------------------- preprocessing (web app, 3200 Hz)

FS, NFFT, HOP = 3200, 256, 48

def narrow_spectrogram(audio, target_hz):
    """audioToNarrowShiftedSpectrogramTensor() at the model's native 3200 Hz."""
    pad = NFFT // 2
    x = np.concatenate([audio[1:pad + 1][::-1], audio, audio[-pad - 1:-1][::-1]]).astype(np.float64)
    win = 0.5 * (1 - np.cos(2 * np.pi * np.arange(NFFT) / NFFT))
    nfr = (len(x) - NFFT) // HOP + 1
    tb = int(round(target_hz / (FS / NFFT)))
    S = np.zeros((nfr, 3))
    for t in range(nfr):
        X = np.fft.rfft(x[t * HOP:t * HOP + NFFT] * win)
        S[t] = np.abs(X[tb - 1:tb + 2])
    s = np.sort(S.ravel())
    noise = max(s[int(np.floor(0.9 * (len(s) - 1)))] / np.sqrt(-2 * np.log(0.1)), s[-1] * 1e-3, 1e-5)
    return np.log1p(S / noise).astype(np.float32)

# deterministic test audio, reproduced exactly by host/test_deepcw.c
MORSE = {"A": ".-", "B": "-...", "C": "-.-.", "D": "-..", "E": ".", "F": "..-.", "G": "--.", "H": "....",
         "I": "..", "J": ".---", "K": "-.-", "L": ".-..", "M": "--", "N": "-.", "O": "---", "P": ".--.",
         "Q": "--.-", "R": ".-.", "S": "...", "T": "-", "U": "..-", "V": "...-", "W": ".--", "X": "-..-",
         "Y": "-.--", "Z": "--..", "0": "-----", "1": ".----", "2": "..---", "3": "...--", "4": "....-",
         "5": ".....", "6": "-....", "7": "--...", "8": "---..", "9": "----."}

def golden_audio(text="CQ DE VK3TR", wpm=20.0, pitch=700.0, snr_amp=0.25, lead=0.5, tail=0.5):
    dot = 1.2 / wpm
    keys = []                       # (start, end) seconds; gaps 1 / 3 / 7 dots
    t = lead
    for wi, word in enumerate(text.split(" ")):
        if wi: t += 7 * dot
        for ci, ch in enumerate(word):
            if ci: t += 3 * dot
            for ei, el in enumerate(MORSE[ch]):
                if ei: t += dot
                d = dot if el == "." else 3 * dot
                keys.append((t, t + d)); t += d
    n = int(round((t + tail) * FS))
    st = np.uint32(12345)
    out = np.zeros(n)
    for i in range(n):
        ts = i / FS
        env = 0.0
        for a, b in keys:
            if a - 0.005 <= ts < b + 0.005:
                if ts < a + 0.005: env = 0.5 - 0.5 * np.cos(np.pi * (ts - (a - 0.005)) / 0.01)
                elif ts >= b - 0.005: env = 0.5 + 0.5 * np.cos(np.pi * (ts - (b - 0.005)) / 0.01)
                else: env = 1.0
                break
        u = 0.0
        for _ in range(12):         # xorshift32, sum of 12 uniforms: ~N(0,1)
            st ^= np.uint32(st << np.uint32(13)); st ^= np.uint32(st >> np.uint32(17)); st ^= np.uint32(st << np.uint32(5))
            u += float(st) / 4294967296.0
        out[i] = env * np.sin(2 * np.pi * pitch * ts) + snr_amp * (u - 6.0)
    return out.astype(np.float32)

def main():
    import warnings
    warnings.simplefilter("ignore")
    if len(sys.argv) < 2:
        print(__doc__); sys.exit(2)
    nodes, inits, inputs, outputs = load_onnx(sys.argv[1])
    W = collect(nodes, inits)
    blob, nf, Wq = export(W)
    out = "third_party/deepcw/model_en_narrow.bin"
    open(out, "wb").write(blob)
    print("%s: %d weights (%d bytes)" % (out, nf, len(blob)))
    if "--golden" in sys.argv:
        path = sys.argv[sys.argv.index("--golden") + 1]
        audio = golden_audio()
        spec = narrow_spectrogram(audio, 700.0)
        (lp,) = run_graph(nodes, inits, inputs, outputs, {inputs[0]: spec[None, None]})
        lp = lp[0]
        # the same graph with the int8 matrices as in the .bin: what the C
        # port must reproduce exactly
        iq = dict(inits)
        for name in Wq:
            if name.endswith(Q8):
                d = Wq[name].T if name in TRANS else Wq[name]
                assert d.shape == inits[SRC[name]].shape, name
                iq[SRC[name]] = d.astype(np.float32)
        (lpq,) = run_graph(nodes, iq, inputs, outputs, {inputs[0]: spec[None, None]})
        lpq = lpq[0]
        print("int8 weights: log-prob max change %.3g, best class changes %d of %d" % (
            np.abs(lpq - lp)[lp > -30].max(), int((lpq.argmax(-1) != lp.argmax(-1)).sum()), lp.shape[0]))
        voc = ",./0123456789?ABCDEFGHIJKLMNOPQRSTUVWXYZ "
        best = lp.argmax(-1); txt, prev = [], None
        for k in best:
            if k == 41: prev = None; continue
            if k == prev: continue
            prev = k; txt.append(voc[k])
        print("golden: %d samples, %d frames, %d outputs, text %r" % (len(audio), spec.shape[0], lp.shape[0], "".join(txt)))
        with open(path, "wb") as f:
            f.write(b"DCWG" + struct.pack("<III", len(audio), spec.shape[0], lp.shape[0]))
            f.write(spec.astype("<f4").tobytes()); f.write(lp.astype("<f4").tobytes())
            f.write(lpq.astype("<f4").tobytes())
        print("wrote", path)

if __name__ == "__main__":
    main()
