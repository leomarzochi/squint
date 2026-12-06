// Node smoke test: load engine-<variant>.js, decode golden images through the C ABI only
// (no FS in the module: the PGM is read by node and copied into HEAPU8).
// usage: node smoke_test.mjs <engine-*.js> <data dir with manifest.txt>
import { readFileSync } from 'node:fs';
import { pathToFileURL } from 'node:url';
import path from 'node:path';

const [enginePath, dataDir] = process.argv.slice(2);
const { default: createEngine } = await import(pathToFileURL(path.resolve(enginePath)).href);
const M = await createEngine();

function loadPgm(file) {
  const buf = readFileSync(file);
  // header: P5 <ws> w <ws> h <ws> 255 <single ws>
  let pos = 0;
  const tok = () => {
    while (/\s/.test(String.fromCharCode(buf[pos]))) pos++;
    let s = '';
    while (!/\s/.test(String.fromCharCode(buf[pos]))) s += String.fromCharCode(buf[pos++]);
    return s;
  };
  if (tok() !== 'P5') throw new Error('not P5');
  const w = +tok(), h = +tok();
  tok();
  pos++;
  return { w, h, px: buf.subarray(pos, pos + w * h) };
}

const SIZEOF_RESULT = M._se_sizeof_result();
if (SIZEOF_RESULT !== 4160 || M._se_sizeof_telemetry() !== 128) throw new Error('ABI layout mismatch');

// se_config: 64 bytes, max_width @4, max_height @8
const cfg = M._malloc(64);
M.HEAPU8.fill(0, cfg, cfg + 64);
M.HEAP32[(cfg + 4) >> 2] = 2048;
M.HEAP32[(cfg + 8) >> 2] = 2048;
const e = M._se_create(cfg);
M._free(cfg);
if (!e) throw new Error('se_create failed');

const manifest = readFileSync(path.join(dataDir, 'manifest.txt'), 'utf8').trim().split('\n').map((l) => l.split(' '));
let ok = 0, total = 0, ms = 0;
for (const [file, sym] of manifest) {
  const { w, h, px } = loadPgm(path.join(dataDir, file));
  const ptr = M._se_frame_buffer(e, w, h);
  if (!ptr) continue;
  const stride = M._se_frame_stride(e);
  for (let y = 0; y < h; y++) M.HEAPU8.set(px.subarray(y * w, (y + 1) * w), ptr + y * stride);
  const t0 = performance.now();
  const n = M._se_decode_image(e, w, h);
  ms += performance.now() - t0;
  total++;
  const expect = readFileSync(path.join(dataDir, file.replace(/\.pgm$/, '.txt')));
  const cntPtr = M._malloc(4);
  const res = M._se_results(e, cntPtr);
  const cnt = M.HEAP32[cntPtr >> 2];
  M._free(cntPtr);
  let hit = false;
  for (let i = 0; i < cnt && n > 0; i++) {
    const r = res + i * SIZEOF_RESULT;
    const symbology = M.HEAP32[r >> 2], len = M.HEAP32[(r + 4) >> 2];
    const text = M.HEAPU8.slice(r + 64, r + 64 + len);
    hit ||= symbology === (sym === 'QR' ? 1 : 2) && Buffer.from(text).equals(expect);
  }
  ok += hit;
  if (!hit) console.log('not decoded:', file);
}
const tel = M._se_telemetry(e);
const totalMs = M.HEAPF32[(tel + 16 + 5 * 4) >> 2];
console.log(`${M.UTF8ToString(M._se_version())}: ${ok}/${total} decoded, avg ${(ms / total).toFixed(1)} ms/image, last total stage ${totalMs.toFixed(1)} ms, frames=${M.HEAP32[tel >> 2]}`);
M._se_destroy(e);
if (M._se_abi_version() !== 2) throw new Error('ABI version mismatch');
console.log(`se_bench_tier: ${M._se_bench_tier().toFixed(2)} ms`);
if (total === 0 || ok < 0.95 * total) {
  console.error('FAIL: below 95%');
  process.exit(1);
}
process.exit(0);
