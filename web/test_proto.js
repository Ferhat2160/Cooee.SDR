/* test_proto.js — the browser decoder (the <script id="proto"> block of
 * web/index.html) on the stream the firmware's
 * mirror produced in host/test_mirror: fed in awkward chunk sizes, plus a copy
 * joined mid-stream, the decoded screen must equal the C decoder's.
 *   node web/test_proto.js host/mirror_stream.bin host/mirror_expect.rgb565 */
'use strict';
const fs = require('fs');
const path = require('path');
const vm = require('vm');

/* the decoder lives inside the page: run that script block on its own */
const html = fs.readFileSync(path.join(__dirname, 'index.html'), 'utf8');
const m = html.match(/<script id="proto">([\s\S]*?)<\/script>/);
if (!m) { console.log('FAIL: no <script id="proto"> in index.html'); process.exit(1); }
const sandbox = { module: { exports: {} } };
vm.runInNewContext(m[1], sandbox, { filename: 'index.html#proto' });
const P = sandbox.module.exports;

const [stream, expect] = process.argv.slice(2).map((f) => new Uint8Array(fs.readFileSync(f)));
const want = new Uint16Array(expect.buffer, expect.byteOffset, expect.byteLength / 2);
let fails = 0;
const check = (ok, msg) => { if (!ok) { console.log('FAIL: ' + msg); fails++; } };

function run(bytes, chunks) {
  const d = new P.Decoder();
  let hellos = 0; d.onhello = () => hellos++;
  for (let i = 0, c = 0; i < bytes.length; c++) {
    const n = chunks[c % chunks.length];
    d.push(bytes.subarray(i, i + n)); i += n;
  }
  return { d, hellos };
}
function diff(d) {
  let bad = 0;
  for (let i = 0; i < want.length; ++i) if (d.fb[i] !== want[i]) bad++;
  return bad;
}

for (const chunks of [[64], [1], [7, 512, 3, 4096], [1 << 20]]) {
  const { d, hellos } = run(stream, chunks);
  check(hellos >= 2, `chunks ${chunks}: hellos ${hellos}`);
  check(d.errors === 0, `chunks ${chunks}: ${d.errors} frame errors`);
  const bad = diff(d);
  check(bad === 0, `chunks ${chunks}: ${bad} pixels differ`);
}
/* joined mid-stream (as when the page opens a port that was already sending):
 * frames before the first hello are skipped, the result is the same */
{
  const { d } = run(stream.subarray(12345), [300]);
  check(diff(d) === 0, 'joined mid-stream: pixels differ');
}
/* input frames */
{
  const t = P.touch(300, 200, true);
  check(t.length === 10 && t[0] === 0xC5 && t[1] === 0x5D && t[2] === 0x54 && t[3] === 5 &&
        (t[5] | t[6] << 8) === 300 && (t[7] | t[8] << 8) === 200 && t[9] === 1, 'touch frame');
  const k = P.knobs(-3, 200);
  check(k[5] === 253 && k[6] === 127, 'knob frame clamps');
  check(P.hello().length === 5, 'hello frame');
}
/* RGBA conversion: white and pure red */
{
  const d = new P.Decoder(); d.fb[0] = 0xffff; d.fb[1] = 0xf800;
  const out = new Uint32Array(d.fb.length); d.paint(out);
  check(out[0] === 0xffffffff && out[1] === 0xff0000ff, 'RGB565 -> RGBA');
}
console.log(fails ? 'page decoder: FAILED' : 'page decoder: OK');
process.exit(fails ? 1 : 0);
