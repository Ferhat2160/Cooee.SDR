/* test_flash.js — the DfuSe code of web/flash.html (its <script id="dfuse"> block) against a simulated
 * STM32H7 ROM bootloader: install, verify, backup reads, error recovery, and that the radio's own
 * sector at 0x080E0000 is never erased or written.
 *   node web/test_flash.js [image.bin]   (without an image, a synthetic one is used) */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

const html = fs.readFileSync(path.join(__dirname, 'flash.html'), 'utf8');
const m = html.match(/<script id="dfuse">([\s\S]*?)<\/script>/);
if (!m) { console.log('FAIL: no <script id="dfuse"> in flash.html'); process.exit(1); }
const sandbox = { module: { exports: {} }, setTimeout, clearTimeout, Promise, Date, Uint8Array, Error, Math, Number };
vm.runInNewContext(m[1], sandbox, { filename: 'flash.html#dfuse' });
const F = sandbox.module.exports;

let fails = 0;
const check = (ok, what) => { if (!ok) { console.log('FAIL: ' + what); fails++; } };

const LAYOUT = '@Internal Flash  /0x08000000/16*128Kg';
const SEC = 128 * 1024, SIZE = 16 * SEC, BASE = 0x08000000;

/* the bootloader: DFU states, DfuSe commands on block 0, data on block >= 2, erase before program */
class SimDfu {
  constructor(xfer) {
    this.xfer = xfer; this.flash = new Uint8Array(SIZE);
    for (let i = 0; i < SIZE; ++i) this.flash[i] = (i * 7 + (i >> 9)) & 255;   /* "stock" contents */
    this.state = 2; this.status = 0; this.ptr = BASE; this.pending = null; this.erased = []; this.writes = [];
    this.gone = false; this.left = false; this.busyPolls = 0;
    this.vendorId = 0x0483; this.productId = 0xdf11;
    const alt = (n, s) => ({ alternateSetting: n, interfaceClass: 0xfe, interfaceSubclass: 1, interfaceName: s });
    this.configuration = { configurationValue: 1, interfaces: [{ interfaceNumber: 0, alternates: [alt(0, LAYOUT), alt(1, '@Option Bytes   /0x5200201C/01*128 e')] }] };
    this.configurations = [this.configuration];
  }
  fail(st) { this.status = st; this.state = 10; }
  async controlTransferOut(s, data) {
    if (this.gone) throw new Error('device gone');
    const d = new Uint8Array(data.buffer || data, data.byteOffset || 0, data.byteLength);
    if (s.request === 1) {                                    /* DNLOAD */
      if (this.state !== 2 && this.state !== 5) { this.fail(0x0f); return { status: 'stall' }; }
      if (s.value === 0) {
        if (d.length === 5 && (d[0] === 0x21 || d[0] === 0x41)) this.pending = { cmd: d[0], addr: (d[1] | d[2] << 8 | d[3] << 16 | d[4] << 24) >>> 0 };
        else if (d.length === 1 && d[0] === 0x41) this.pending = { cmd: 'mass' };
        else { this.fail(0x0f); return { status: 'stall' }; }
      } else if (s.value >= 2) {
        if (d.length === 0) this.pending = { cmd: 'leave' };
        else if (d.length > this.xfer) { this.fail(0x0f); return { status: 'stall' }; }
        else this.pending = { cmd: 'write', addr: this.ptr + (s.value - 2) * this.xfer, data: d.slice() };
      } else { this.fail(0x0f); return { status: 'stall' }; }
      this.state = 3; this.busyPolls = 2;
      return { status: 'ok', bytesWritten: d.length };
    }
    if (s.request === 4) { if (this.state === 10) { this.state = 2; this.status = 0; } return { status: 'ok' }; }
    if (s.request === 6) { if (this.state !== 10) this.state = 2; return { status: 'ok' }; }
    return { status: 'stall' };
  }
  run(p) {
    const off = p.addr - BASE;
    if (p.cmd === 0x21) { this.ptr = p.addr; return; }
    if (p.cmd === 0x41) {
      if (off < 0 || off >= SIZE) return this.fail(0x08);
      const s0 = Math.floor(off / SEC) * SEC; this.flash.fill(0xff, s0, s0 + SEC); this.erased.push(BASE + s0); return;
    }
    if (p.cmd === 'mass') { this.flash.fill(0xff); this.erased.push('mass'); return; }
    if (p.cmd === 'write') {
      if (off < 0 || off + p.data.length > SIZE || p.data.length % 32) return this.fail(0x08);
      for (let i = 0; i < p.data.length; ++i) if (this.flash[off + i] !== 0xff) return this.fail(0x06);   /* errPROG: not erased */
      this.flash.set(p.data, off); this.writes.push([p.addr, p.data.length]); return;
    }
    if (p.cmd === 'leave') { this.left = this.ptr; this.gone = true; }
  }
  async controlTransferIn(s, len) {
    if (this.gone) throw new Error('device gone');
    if (s.request === 3) {                                    /* GETSTATUS */
      if (this.state === 3 && this.pending) {
        if (this.busyPolls-- > 1) { this.state = 4; return this.st(len, 3); }
      }
      if ((this.state === 3 || this.state === 4) && this.pending) {
        const p = this.pending; this.pending = null; this.state = 5;
        this.run(p);
        if (this.gone) throw new Error('device gone');
      }
      return this.st(len, 1);
    }
    if (s.request === 2) {                                    /* UPLOAD */
      if (this.state !== 2 && this.state !== 9) { this.fail(0x0f); return { status: 'stall' }; }
      if (s.value < 2) return { status: 'stall' };
      this.state = 9;
      const off = this.ptr - BASE + (s.value - 2) * this.xfer;
      const n = Math.max(0, Math.min(len, SIZE - off));
      return { status: 'ok', data: new DataView(this.flash.slice(off, off + n).buffer) };
    }
    return { status: 'stall' };
  }
  st(len, poll) { return { status: 'ok', data: new DataView(new Uint8Array([this.status, poll, 0, 0, this.state, 0]).buffer) }; }
}

function synthImage(n) {
  const b = new Uint8Array(n);
  for (let i = 0; i < n; ++i) b[i] = (i * 31 + 5) & 255;
  const w = (o, v) => { b[o] = v & 255; b[o + 1] = (v >>> 8) & 255; b[o + 2] = (v >>> 16) & 255; b[o + 3] = (v >>> 24) & 255; };
  w(0, 0x20020000); w(4, 0x08000299);
  b.set(Buffer.from('Cooee SDR abc1234'), 1000);
  return b;
}

(async () => {
  /* layout and descriptors */
  const lay = F.parseLayout(LAYOUT);
  check(lay && lay.name === 'Internal Flash' && lay.sectors.length === 16 && lay.sectors[15].addr === 0x081e0000 && lay.sectors[3].size === SEC, 'layout parse');
  const l2 = F.parseLayout('@Internal Flash  /0x08000000/04*016Kg,01*064Kg,07*128Kg');
  check(l2 && l2.sectors.length === 12 && l2.sectors[4].addr === 0x08010000 && l2.sectors[5].addr === 0x08020000, 'mixed layout parse');
  check(F.parseLayout('Internal Flash') === null, 'non-layout string');
  const cfg = new Uint8Array([9, 2, 36, 0, 1, 1, 0, 0xc0, 50, 9, 4, 0, 0, 0, 0xfe, 1, 2, 4, 9, 0x21, 0x0b, 0xff, 0, 0x00, 0x04, 0x1a, 0x01]);
  check(F.parseTransferSize(cfg) === 1024, 'functional descriptor transfer size');
  check(F.findDfu(new SimDfu(1024)).alt === 0, 'finds the internal-flash alternate');
  /* a browser that leaves interfaceName empty: the names come from the string descriptors instead */
  const noname = new SimDfu(1024);
  noname.configuration.interfaces[0].alternates.forEach((a) => { a.interfaceName = null; });
  check(F.findDfu(noname) === null, 'no names: nothing found');
  const f2 = F.findDfu(noname, { '0/1': '@Option Bytes   /0x5200201C/01*128 e', '0/0': '@Internal Flash   /0x08000000/16*128Kg' });
  check(f2 && f2.alt === 0 && f2.layout.sectors.length === 16, 'names from string descriptors');
  const cfg2 = new Uint8Array([9, 2, 45, 0, 1, 1, 0, 0xc0, 50, 9, 4, 0, 0, 0, 0xfe, 1, 2, 4, 9, 4, 0, 1, 0, 0xfe, 1, 2, 5, 9, 0x21, 0x0b, 0xff, 0, 0x00, 0x04, 0x1a, 0x01]);
  const alts = F.parseDfuAlts(cfg2);
  check(alts.length === 2 && alts[0].iName === 4 && alts[1].alt === 1 && alts[1].iName === 5, 'DFU alternates from the configuration descriptor');
  check(F.parseTransferSize(cfg2) === 1024, 'transfer size after two alternates');

  /* image checks */
  const img = process.argv[2] ? new Uint8Array(fs.readFileSync(process.argv[2])) : synthImage(694768);
  check(F.checkImage(img) === null, 'image accepted: ' + F.checkImage(img));
  check(F.checkImage(synthImage(F.IMAGE_MAX + 4)) !== null, 'image reaching 0x080E0000 refused');
  const bad = synthImage(50000); bad[4] = 0; check(F.checkImage(bad) !== null, 'bad reset vector refused');
  const notus = synthImage(50000); notus.fill(0, 1000, 1017); check(F.checkImage(notus) !== null, 'image without "Cooee SDR" refused');

  for (const xfer of [1024, 2048]) {
    const dev = new SimDfu(xfer);
    const orig = dev.flash.slice();
    const d = new F.DfuSe(dev, 0, xfer);
    /* backup read equals flash */
    const all = await d.read(BASE, SIZE);
    check(Buffer.compare(Buffer.from(all), Buffer.from(orig)) === 0, xfer + ': full read equals flash');
    /* install */
    let last = -1, mono = true;
    await d.write(lay, BASE, img, (t, f) => { if (f < last) mono = false; last = f; });
    check(mono && last > 0.9, xfer + ': progress rises to the end');
    const nsec = Math.ceil(img.length / SEC);
    check(dev.erased.length === nsec && dev.erased.every((a, i) => a === BASE + i * SEC), xfer + ': erases exactly the image sectors ' + JSON.stringify(dev.erased));
    check(Buffer.compare(Buffer.from(dev.flash.subarray(0, img.length)), Buffer.from(img)) === 0, xfer + ': flash holds the image');
    check(dev.flash.subarray(img.length, nsec * SEC).every((x) => x === 0xff), xfer + ': rest of the last sector erased');
    check(Buffer.compare(Buffer.from(dev.flash.subarray(nsec * SEC)), Buffer.from(orig.subarray(nsec * SEC))) === 0, xfer + ': sectors after the image untouched (0x080E0000 kept)');
    const back = await d.read(BASE, img.length);
    check(Buffer.compare(Buffer.from(back), Buffer.from(img)) === 0, xfer + ': read back equals the image');
    await d.leave(BASE);
    check(dev.left === BASE && dev.gone, xfer + ': leave starts 0x08000000');
  }

  /* recovery from a bootloader left in dfuERROR, then writing over unerased flash is reported */
  {
    const dev = new SimDfu(1024); dev.state = 10; dev.status = 0x0a;
    const d = new F.DfuSe(dev, 0, 1024);
    await d.idle();
    check(dev.state === 2, 'idle() clears dfuERROR');
    let err = '';
    try { await d.setAddress(BASE); await d.out(F.DFU.DNLOAD, 2, new Uint8Array(32)); await d.settle('write'); } catch (e) { err = e.message; }
    check(/write failed/.test(err), 'program over unerased flash is reported: ' + err);
    check(dev.state === 2, 'error cleared after the failure');
  }

  /* writes over the radio's own sector are refused before anything is erased */
  {
    const dev = new SimDfu(1024);
    const d = new F.DfuSe(dev, 0, 1024);
    let err = '';
    try { await d.write(lay, 0x080D0000, new Uint8Array(0x20000), null); } catch (e) { err = e.message; }
    check(/own data/.test(err) && dev.erased.length === 0, 'write into 0x080E0000 refused, nothing erased');
  }

  console.log(fails ? fails + ' FAILED' : 'test_flash: ALL PASSED');
  process.exit(fails ? 1 : 0);
})().catch((e) => { console.log('FAIL: ' + e.stack); process.exit(1); });
