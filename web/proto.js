/* proto.js — the screen-mirror wire format (ui/mirror.h), for the browser page and
 * for the Node test (web/test_proto.js). A classic script, not a module, so the
 * page also works when opened from a file. */
(function (root) {
  'use strict';
  const SYNC0 = 0xC5, SYNC1 = 0x5D, VERSION = 1;

  /* RGB565 -> canvas RGBA (little-endian 0xAABBGGRR), built once */
  let LUT = null;
  function lut() {
    if (LUT) return LUT;
    LUT = new Uint32Array(65536);
    for (let c = 0; c < 65536; ++c) {
      const r = (c >> 11) & 31, g = (c >> 5) & 63, b = c & 31;
      LUT[c] = (0xff000000 | ((b << 3 | b >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (r << 3 | r >> 2)) >>> 0;
    }
    return LUT;
  }

  class Decoder {
    constructor() {
      this.w = 480; this.h = 320;
      this.fb = new Uint16Array(this.w * this.h);   /* the screen, RGB565 */
      this.buf = new Uint8Array(1 << 17); this.n = 0;
      this.hello = null;                            /* { version, w, h, rev } once seen */
      this.dirty = true;
      this.frames = 0; this.bytes = 0; this.errors = 0;
      this.onhello = null;
    }

    push(bytes) {
      this.bytes += bytes.length;
      if (this.n + bytes.length > this.buf.length) {
        const nb = new Uint8Array(Math.max(this.buf.length * 2, this.n + bytes.length));
        nb.set(this.buf.subarray(0, this.n)); this.buf = nb;
      }
      this.buf.set(bytes, this.n); this.n += bytes.length;
      const b = this.buf;
      let i = 0;
      while (this.n - i >= 5) {
        if (b[i] !== SYNC0 || b[i + 1] !== SYNC1) {   /* joined mid-stream or a corrupt frame: find the next sync */
          let j = i + 1;
          while (j < this.n - 1 && !(b[j] === SYNC0 && b[j + 1] === SYNC1)) j++;
          i = j; continue;
        }
        const type = b[i + 2], len = b[i + 3] | b[i + 4] << 8;
        if (type !== 0x48 && type !== 0x52 && type !== 0x53) { i += 2; this.errors++; continue; }
        if (this.n - i < 5 + len) break;
        this.frame(type, b.subarray(i + 5, i + 5 + len));
        i += 5 + len;
      }
      this.buf.copyWithin(0, i, this.n); this.n -= i;
    }

    frame(type, p) {
      if (type === 0x48) {                          /* 'H' */
        if (p.length < 5) { this.errors++; return; }
        const w = p[1] | p[2] << 8, h = p[3] | p[4] << 8;
        if (w !== this.w || h !== this.h) { this.w = w; this.h = h; this.fb = new Uint16Array(w * h); }
        this.fb.fill(0);
        this.hello = { version: p[0], w, h, rev: String.fromCharCode.apply(null, p.subarray(5)) };
        this.dirty = true;
        if (this.onhello) this.onhello(this.hello);
        return;
      }
      if (!this.hello || p.length < 8) return;      /* before the hello: not ours to draw yet */
      const x = p[0] | p[1] << 8, y = p[2] | p[3] << 8, w = p[4] | p[5] << 8, h = p[6] | p[7] << 8;
      if (x + w > this.w || y + h > this.h) { this.errors++; return; }
      const fb = this.fb, W = this.w;
      this.frames++; this.dirty = true;
      if (type === 0x53) {                          /* 'S': scroll down by dy */
        if (p.length < 10) { this.errors++; return; }
        const dy = p[8] | p[9] << 8;
        for (let r = h - 1; r >= dy; --r) fb.copyWithin((y + r) * W + x, (y + r - dy) * W + x, (y + r - dy) * W + x + w);
        return;
      }
      /* 'R': RLE pixels, row-major over the rectangle */
      const npx = w * h;
      let i = 8, k = 0, cx = 0, row = y * W + x;
      const put = (c) => { fb[row + cx] = c; if (++cx === w) { cx = 0; row += W; } ++k; };
      while (i < p.length && k < npx) {
        const t = p[i++];
        if (t < 0x80) {
          for (let j = 0; j <= t && k < npx; ++j, i += 2) put(p[i] | p[i + 1] << 8);
        } else {
          const c = p[i] | p[i + 1] << 8; i += 2;
          for (let j = t - 0x7e; j > 0 && k < npx; --j) put(c);
        }
      }
      if (k !== npx || i !== p.length) this.errors++;
    }

    /* copy the screen into a canvas ImageData (Uint32 view of its data) */
    paint(rgba32) {
      const L = lut(), fb = this.fb;
      for (let i = 0; i < fb.length; ++i) rgba32[i] = L[fb[i]];
      this.dirty = false;
    }
  }

  function frame(type, payload) {
    const f = new Uint8Array(5 + payload.length);
    f[0] = SYNC0; f[1] = SYNC1; f[2] = type.charCodeAt(0); f[3] = payload.length & 255; f[4] = payload.length >> 8;
    f.set(payload, 5);
    return f;
  }
  const clamp8 = (v) => Math.max(-127, Math.min(127, v | 0)) & 255;

  const Proto = {
    VERSION, Decoder,
    hello: () => frame('H', []),
    touch: (x, y, down) => frame('T', [x & 255, x >> 8, y & 255, y >> 8, down ? 1 : 0]),
    knobs: (tune, vol) => frame('E', [clamp8(tune), clamp8(vol)]),
    button: (knob, long) => frame('B', [knob, long ? 1 : 0]),
  };
  if (typeof module !== 'undefined' && module.exports) module.exports = Proto;
  else root.CooeeProto = Proto;
})(typeof self !== 'undefined' ? self : this);
