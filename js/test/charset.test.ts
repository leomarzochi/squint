// The WASM engine has no zxing charset tables: non-UTF-8 QR text comes back as raw ECI blocks and is
// decoded by TextDecoder. data/charset/expected.json = the text the table-ful engine (before the diet) returned.
import { existsSync, readFileSync, readdirSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import { decodeEngineText } from '../src/backends/raw-text';
import { SeWasmBackend, type SeModuleFactory } from '../src/backends/se-wasm';

const DIR = fileURLToPath(new URL('./data/charset/', import.meta.url));
const ENGINE = fileURLToPath(new URL('../../dist/engine/engine-simd-st.js', import.meta.url));
const expected = JSON.parse(readFileSync(DIR + 'expected.json', 'utf8')) as Record<string, string>;

const blk = (eci: number, b: number[]) => [eci & 255, eci >> 8, b.length & 255, b.length >> 8, ...b];

describe('decodeEngineText', () => {
  it('plain UTF-8 passes through', () => expect(decodeEngineText(new TextEncoder().encode('héllo ✓'))).toBe('héllo ✓'));
  it('mixed blocks: UTF-8 + Shift_JIS + cp437 + binary + UTF-32LE', () => {
    const raw = Uint8Array.from([0xff, ...blk(26, [0x68, 0xc3, 0xa9]), ...blk(20, [0x93, 0xfa]), ...blk(2, [0x80, 0xe1]),
      ...blk(899, [0x80, 0xe9]), ...blk(35, [0x41, 0, 0, 0, 0x13, 0x27, 0, 0])]);
    expect(decodeEngineText(raw)).toBe('hé日Çß\u0080é' + 'A✓');
  });
});

describe.skipIf(!existsSync(ENGINE))('real engine: text equals the pre-diet engine', () => {
  const read = async (name: string, minLength: { qr?: number } = {}) => {
    const factory = ((await import(/* @vite-ignore */ pathToFileURL(ENGINE).href)) as { default: SeModuleFactory }).default;
    const be = new SeWasmBackend(await factory({}), 'simd-st', { symbologies: ['qr'], tier: 'mid', budgetMs: 33, maxCascadeLevel: 6, roi: null, minLength, duplicateCooldownMs: 0, debug: {} });
    const b = readFileSync(DIR + name + '.pgm');
    const m = /^P5\s+(\d+)\s+(\d+)\s+255\s/.exec(b.subarray(0, 30).toString('latin1'))!;
    const w = +m[1]!, h = +m[2]!, px = b.subarray(b.length - w * h);
    const fb = be.frameBuffer(w, h);
    for (let y = 0; y < h; y++) fb.y.set(px.subarray(y * w, (y + 1) * w), y * fb.stride);
    const out = be.decodeImage(w, h);
    be.destroy();
    return out;
  };
  for (const name of Object.keys(expected)) {
    it(name, async () => {
      const r = (await read(name))[0]!;
      expect(r.text).toBe(expected[name]);
      expect(r.bytes).toEqual(new TextEncoder().encode(expected[name])); // `bytes` stays the UTF-8 of `text`
    });
  }
  it('minLength counts text bytes, not the raw block headers', async () => {
    const n = expected['sjis-eci-ascii']!.length;
    expect(await read('sjis-eci-ascii', { qr: n })).toHaveLength(1);
    expect(await read('sjis-eci-ascii', { qr: n + 1 })).toHaveLength(0);
  });
});
