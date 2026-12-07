import { existsSync, readFileSync } from 'node:fs';
import { fileURLToPath, pathToFileURL } from 'node:url';
import { describe, expect, it } from 'vitest';
import { decodePipelineFlags, decodeResultFlags, SE_PIPE, SE_ABI_V1 as SE_ABI, SE_ABI_V2, SE_MAX_DIM, SeWasmBackend, selectAbiLayout, type SeModule, type SeModuleFactory } from '../src/backends/se-wasm';
import { decodeSeclip } from '../src/clip';
import type { EngineConfig } from '../src/protocol';
import { runWorker, type WorkerScope } from '../src/worker-runtime';

const cfg = (over: Partial<EngineConfig> = {}): EngineConfig => ({
  symbologies: ['qr', 'code128'], tier: 'mid', budgetMs: 33, maxCascadeLevel: 6, roi: { x: 0.25, y: 0, width: 0.5, height: 1 },
  minLength: { code128: 4 }, duplicateCooldownMs: 1500, debug: {}, ...over,
});

/** Fake engine laid out per SE_ABI (= core/api/api.h), to pin the binding to the struct layout. */
function fakeModule(abi = 1) {
  const mem = new Uint8Array(1 << 16);
  const dv = new DataView(mem.buffer);
  let brk = 1024;
  const malloc = (n: number) => { const p = brk; brk += (n + 15) & ~15; return p; };
  const fbPtr = malloc(64 * 64 * 2);
  const resPtr = malloc(SE_ABI.result.size);
  const telPtr = malloc(SE_ABI.telemetry.size);
  const seen: { cfg?: DataView; processed?: number[] } = {};
  const M: SeModule = {
    HEAPU8: mem,
    _malloc: malloc, _free: () => {},
    _se_abi_version: () => abi, _se_sizeof_config: () => 64, _se_sizeof_result: () => 4160, _se_sizeof_telemetry: () => 128,
    _se_create: (p) => { seen.cfg = new DataView(mem.slice(p, p + 64).buffer); return 42; },
    _se_frame_buffer: () => fbPtr,
    _se_frame_stride: () => 48,
    _se_process_frame: (_e, w, h, ts, b) => {
      seen.processed = [w, h, ts, b];
      const R = SE_ABI.result;
      dv.setInt32(resPtr + R.symbology, 2, true);
      for (let k = 0; k < 8; k++) dv.setFloat32(resPtr + R.quad + 4 * k, k * 1.5, true);
      dv.setFloat32(resPtr + R.confidence, 0.75, true);
      dv.setInt32(resPtr + R.trackId, -1, true);
      const txt = new TextEncoder().encode('ABC-1234');
      mem.set(txt, resPtr + R.text);
      dv.setInt32(resPtr + R.textLen, txt.length, true);
      const T = SE_ABI.telemetry;
      for (let i = 0; i < 6; i++) dv.setFloat32(telPtr + T.stageMs + 4 * i, i + 1, true);
      dv.setFloat32(telPtr + T.meanLuma, 42, true);
      return 1;
    },
    _se_results: (_e, countPtr) => { dv.setInt32(countPtr, 1, true); return resPtr; },
    _se_telemetry: () => telPtr,
    _se_decode_image: () => 1,
    _se_set_config: () => {},
    _se_destroy: () => {},
    _se_version: () => { mem.set(new TextEncoder().encode('0.1.0+fake\0'), 512); return 512; },
  };
  return { M, mem, seen, fbPtr };
}

describe('SeWasmBackend (C ABI binding, fake module)', () => {
  it('writes se_config per api.h', () => {
    const { M, seen } = fakeModule();
    const be = new SeWasmBackend(M, 'simd-st', cfg());
    expect(be.version).toBe('0.1.0+fake');
    const c = seen.cfg!;
    expect(c.getInt32(0, true)).toBe(0x3); // SE_SYM_QR | SE_SYM_CODE128
    expect(c.getInt32(4, true)).toBe(SE_MAX_DIM);
    expect(c.getInt32(8, true)).toBe(SE_MAX_DIM);
    expect(c.getInt32(12, true)).toBe(1); // single code
    expect(c.getInt32(16, true)).toBe(2); // mid
    expect(c.getInt32(20, true)).toBe(4); // min len code128
    expect([24, 28, 32, 36].map((o) => c.getFloat32(o, true))).toEqual([0.25, 0, 0.5, 1]);
  });
  it('frame buffer view uses se_frame_stride', () => {
    const { M, mem, fbPtr } = fakeModule();
    const fb = new SeWasmBackend(M, 'simd-st', cfg()).frameBuffer(40, 32);
    expect(fb.y.buffer).toBe(mem.buffer);
    expect(fb.y.byteOffset).toBe(fbPtr);
    expect(fb.stride).toBe(48);
    expect(fb.y.length).toBe(48 * 32);
  });
  it('reads inline-text results and telemetry; applies QR minLength JS-side', () => {
    const { M, seen } = fakeModule();
    const be = new SeWasmBackend(M, 'simd-st', cfg());
    const out = be.process(640, 480, 1234.5, 30);
    expect(seen.processed).toEqual([640, 480, 1234.5, 30]);
    expect(out.results[0]).toMatchObject({ symbology: 'code128', text: 'ABC-1234', trackId: -1 });
    expect(out.results[0]!.quad).toEqual([0, 1.5, 3, 4.5, 6, 7.5, 9, 10.5]);
    expect(out.telemetry.stageMs).toEqual({ ingest: 1, stats: 2, track: 3, localize: 4, decode: 5, total: 6 });
    expect(out.telemetry.meanLuma).toBe(42);
    be.setConfig(cfg({ minLength: { code128: 20 } }));
    expect(be.process(1, 1, 0, 1).results).toHaveLength(0);
  });
  it('rejects ABI/size mismatches and negative status', () => {
    const { M } = fakeModule();
    expect(() => new SeWasmBackend({ ...M, _se_abi_version: () => 99 }, 'simd-st', cfg())).toThrow(/ABI 99 is not supported/);
    expect(() => new SeWasmBackend(M, 'simd-st', cfg(), SE_ABI_V2)).toThrow(/ABI mismatch/);
    expect(() => new SeWasmBackend({ ...M, _se_sizeof_result: () => 64 }, 'simd-st', cfg())).toThrow(/sizeof_result/);
    const be = new SeWasmBackend({ ...M, _se_process_frame: () => -3 }, 'simd-st', cfg());
    expect(() => be.process(1, 1, 0, 1)).toThrow(/status 3/);
  });
});

describe('SeWasmBackend ABI 2 (wave-2 engine, core/api/api.h SE_ABI_VERSION 2)', () => {
  /** v2 fake: fills level/source and the telemetry words 96..127 on top of the v1 fake. */
  function fakeV2(opts: { candX?: number; candY?: number } = {}) {
    const f = fakeModule(2);
    const base = f.M._se_process_frame;
    const dv = new DataView(f.mem.buffer);
    let resPtr = 0, telPtr = 0;
    f.M._se_results = ((orig) => (e: number, c: number) => (resPtr = orig(e, c)))(f.M._se_results);
    f.M._se_telemetry = ((orig) => (e: number) => (telPtr = orig(e)))(f.M._se_telemetry);
    f.M._se_process_frame = (e, w, h, ts, b) => {
      const rc = base(e, w, h, ts, b);
      resPtr = f.M._se_results(e, 0 + 900);
      telPtr = f.M._se_telemetry(e);
      const R = SE_ABI_V2.result, T = SE_ABI_V2.telemetry;
      dv.setInt32(resPtr + R.level!, 3, true);
      dv.setInt32(resPtr + R.source!, 2, true); // fusion
      dv.setInt32(resPtr + R.trackId, 7, true);
      dv.setInt32(telPtr + T.width, w, true);
      dv.setInt32(telPtr + T.height, h, true);
      dv.setFloat32(telPtr + T.sharpness, 0.08, true);
      dv.setInt32(telPtr + T.candidates!, 5, true);
      dv.setFloat32(telPtr + T.candidateX!, opts.candX ?? 0.25, true);
      dv.setFloat32(telPtr + T.candidateY!, opts.candY ?? 0.5, true);
      dv.setInt32(telPtr + T.tracks!, 2, true);
      dv.setInt32(telPtr + T.cascadeSteps!, 4, true);
      dv.setInt32(telPtr + T.adaptiveSteps!, 1, true);
      dv.setFloat32(telPtr + T.sharpnessRaw!, 26, true);
      dv.setInt32(telPtr + T.pipelineFlags!, 0x2 | 0x10, true);
      return rc;
    };
    return f;
  }
  it('selects the layout from se_abi_version()', () => {
    expect(selectAbiLayout({ _se_abi_version: () => 2 })).toBe(SE_ABI_V2);
    expect(selectAbiLayout({}).abiVersion).toBe(1);
    const be = new SeWasmBackend(fakeModule(2).M, 'simd-st', cfg());
    expect(be.engineConfirms).toBe(true);
    expect(new SeWasmBackend(fakeModule(1).M, 'simd-st', cfg()).engineConfirms).toBe(false);
  });
  it('writes min_len_qr, duplicate_cooldown_ms (0 → continuous = -1) and engine_flags', () => {
    const { M, seen } = fakeModule(2);
    new SeWasmBackend(M, 'simd-st', cfg({ minLength: { qr: 6, code128: 4 } }));
    expect(seen.cfg!.getInt32(44, true)).toBe(6);
    expect(seen.cfg!.getInt32(48, true)).toBe(1500);
    expect(seen.cfg!.getInt32(52, true)).toBe(0);
    const f2 = fakeModule(2);
    new SeWasmBackend(f2.M, 'simd-st', cfg({ duplicateCooldownMs: 0 }));
    expect(f2.seen.cfg!.getInt32(48, true)).toBe(-1);
  });
  it('reads level/source/trackId and leaves min length to the engine', () => {
    const { M } = fakeV2();
    const be = new SeWasmBackend(M, 'simd-st', cfg({ minLength: { code128: 20 } }));
    const out = be.process(640, 360, 0, 30);
    // ABI 2: the 8-char text is NOT dropped JS-side even though minLength.code128 = 20 (the engine filters).
    expect(out.results[0]).toMatchObject({ text: 'ABC-1234', level: 3, source: 'fusion', trackId: 7 });
  });
  it('decodes se_result.flags (bit0 inverted for QR and Code128, bit1 mirrored, bit2 GS1)', () => {
    expect(decodeResultFlags(0)).toEqual({ inverted: false, mirrored: false, gs1: false });
    expect(decodeResultFlags(1)).toEqual({ inverted: true, mirrored: false, gs1: false });
    expect(decodeResultFlags(6)).toEqual({ inverted: false, mirrored: true, gs1: true });
    const { M, mem } = fakeV2();
    const base = M._se_process_frame;
    M._se_process_frame = (e, w, h, ts, b) => {
      const rc = base(e, w, h, ts, b);
      new DataView(mem.buffer).setInt32(M._se_results!(e, 0) + SE_ABI_V2.result.flags, 1, true);
      return rc;
    };
    const r = new SeWasmBackend(M, 'simd-st', cfg()).process(640, 360, 0, 30).results[0]!;
    expect(r).toMatchObject({ inverted: true, mirrored: false, gs1: false });
  });
  it('decodes SE_PIPE flags incl. fallbackLoc 0x40 and budgetCapped 0x80', () => {
    expect(SE_PIPE.fallbackLoc).toBe(0x40);
    expect(SE_PIPE.budgetCapped).toBe(0x80);
    const d = decodePipelineFlags(0x40 | 0x80 | 0x1);
    expect(d).toMatchObject({ fallbackLoc: true, budgetCapped: true, deadlineHit: true, mlRan: false, still: false });
    expect(Object.values(decodePipelineFlags(0)).some(Boolean)).toBe(false);
  });
  it('decodes SE_PIPE c1Chunked 0x100', () => {
    expect(SE_PIPE.c1Chunked).toBe(0x100);
    expect(decodePipelineFlags(0x100)).toMatchObject({ c1Chunked: true, budgetCapped: false, deadlineHit: false });
    expect(decodePipelineFlags(0x80).c1Chunked).toBe(false);
  });
  it('maps the normalized candidate center to frame px and exposes the new telemetry', () => {
    const { M } = fakeV2();
    const t = new SeWasmBackend(M, 'simd-st', cfg()).process(640, 360, 0, 30).telemetry!;
    expect(t.candidates).toBe(5);
    expect(t.candidateCenter).toEqual({ x: 160, y: 180 });
    expect(t.sharpness).toBeCloseTo(0.08);
    expect(t.engine).toEqual({ abi: 2, tracks: 2, cascadeSteps: 4, adaptiveSteps: 1, sharpnessRaw: 26, pipelineFlags: 0x12 });
    const none = new SeWasmBackend(fakeV2({ candX: -1, candY: -1 }).M, 'simd-st', cfg()).process(640, 360, 0, 30).telemetry!;
    expect(none.candidateCenter).toBeNull();
  });
  it('ready carries engineConfirms and processed telemetry carries engine extras', async () => {
    const { M } = fakeV2();
    const sent: { type: string; engineConfirms?: boolean; telemetry?: { engine?: unknown; candidateCenter?: unknown } }[] = [];
    let listener: ((e: { data: unknown }) => void) | null = null;
    const scope: WorkerScope = { postMessage: (m) => void sent.push(m as never), addEventListener: (_t, l) => void (listener = l) };
    runWorker(scope, { se: async ({ config }) => new SeWasmBackend(M, 'simd-st', config) });
    listener!({ data: { type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'file:///', config: cfg({ debug: { telemetryEveryFrame: true } }), tier: 'mid' } });
    for (let i = 0; i < 50 && !sent.some((m) => m.type === 'ready'); i++) await new Promise((r) => setTimeout(r, 5));
    expect(sent.find((m) => m.type === 'ready')?.engineConfirms).toBe(true);
    listener!({ data: { type: 'frame', id: 1, ts: 0, w: 32, h: 16, frame: new Uint8Array(32 * 16).buffer } });
    for (let i = 0; i < 50 && !sent.some((m) => m.type === 'processed'); i++) await new Promise((r) => setTimeout(r, 5));
    const p = sent.find((m) => m.type === 'processed')!;
    expect(p.telemetry?.engine).toMatchObject({ abi: 2, tracks: 2 });
    expect(p.telemetry?.candidateCenter).toEqual({ x: 8, y: 8 });
  });
});

// ---- integration with agent A's real build (skipped until dist/engine and the synthetic clips exist) ----
const ENGINE = fileURLToPath(new URL('../../dist/engine/engine-simd-st.js', import.meta.url));
const CLIP = fileURLToPath(new URL('../../bench/web/clips/synthetic/qr-clean-drift.seclip', import.meta.url));
const C128 = fileURLToPath(new URL('../../bench/web/clips/synthetic/code128-clean-drift.seclip', import.meta.url));
const haveEngine = existsSync(ENGINE) && existsSync(CLIP) && existsSync(C128);

async function realModule(): Promise<SeModule> {
  const factory = ((await import(/* @vite-ignore */ pathToFileURL(ENGINE).href)) as { default: SeModuleFactory }).default;
  return factory({});
}

describe.skipIf(!haveEngine)('SeWasmBackend against dist/engine/engine-simd-st', () => {
  it('ABI 2 engines export se_bench_tier (positive ms) and fill the candidate telemetry', async () => {
    const M = await realModule();
    if ((M._se_abi_version?.() ?? 1) < 2) return; // wave-1 dist: nothing to check
    const be = new SeWasmBackend(M, 'simd-st', cfg({ roi: null, minLength: {} }));
    const ms = be.benchTier();
    expect(ms).toBeGreaterThan(0);
    expect(ms).toBeLessThan(2000);
    const clip = decodeSeclip(readFileSync(CLIP));
    const { width: W, height: H } = clip.header;
    const fb = be.frameBuffer(W, H);
    const src = clip.frame(3);
    for (let r = 0; r < H; r++) fb.y.set(src.subarray(r * W, (r + 1) * W), r * fb.stride);
    const t = be.process(W, H, 0, 1000).telemetry!;
    expect(t.sharpness).toBeGreaterThanOrEqual(0);
    expect(t.sharpness).toBeLessThanOrEqual(1);
    expect(t.candidates).toBeGreaterThanOrEqual(0);
    expect(t.engine?.abi).toBe(2);
    be.destroy();
  });
  it('ABI checks pass and a synthetic QR frame decodes (odd width → strided buffer)', async () => {
    const be = new SeWasmBackend(await realModule(), 'simd-st', cfg({ roi: null, minLength: {} }));
    expect(be.version).toMatch(/simd-st/);
    const clip = decodeSeclip(readFileSync(CLIP));
    const { width: W, height: H } = clip.header;
    const w = W - 10; // 630: stride rounds up to 640
    const fb = be.frameBuffer(w, H);
    expect(fb.stride % 16).toBe(0);
    expect(fb.stride).toBeGreaterThanOrEqual(w);
    const src = clip.frame(10);
    for (let r = 0; r < H; r++) fb.y.set(src.subarray(r * W, r * W + w), r * fb.stride);
    const out = be.process(w, H, 0, 1000);
    expect(out.results.map((r) => r.text)).toEqual(['WSE-QR-0001 hello']);
    expect(out.telemetry.meanLuma).toBeGreaterThan(50);
    be.destroy();
  });

  it('full worker path: Y8 frames and RGBA via se_ingest_rgba both decode', async () => {
    const M = await realModule();
    const sent: { type: string; results?: { text: string }[] }[] = [];
    let listener: ((e: { data: unknown }) => void) | null = null;
    const scope: WorkerScope = { postMessage: (m) => void sent.push(m as never), addEventListener: (_t, l) => void (listener = l) };
    const rt = runWorker(scope, { se: async ({ config }) => new SeWasmBackend(M, 'simd-st', config) });
    listener!({ data: { type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'file:///', config: cfg({ roi: null, minLength: {}, budgetMs: 1000 }), tier: 'mid' } }); // ABI 2 is deadline-bound: no deadline under CI load
    const c128 = decodeSeclip(readFileSync(C128));
    const { width: W, height: H } = c128.header;
    listener!({ data: { type: 'frame', id: 1, ts: 0, w: W, h: H, frame: c128.frame(20).slice().buffer } });
    const y = decodeSeclip(readFileSync(CLIP)).frame(5);
    const rgba = new Uint8Array(W * H * 4);
    for (let i = 0; i < W * H; i++) { rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = y[i]!; rgba[4 * i + 3] = 255; }
    listener!({ data: { type: 'decodeImage', reqId: 2, bitmap: { rgba: rgba.buffer, width: W, height: H } } });
    await rt.idle();
    expect(sent[0]).toMatchObject({ type: 'ready', backend: 'se' });
    expect(sent[1]).toMatchObject({ type: 'processed', id: 1 });
    expect(sent[1]!.results?.[0]?.text).toBe('WSE128-ABC-123456');
    expect(sent[2]).toMatchObject({ type: 'imageResult', reqId: 2 });
    expect(sent[2]!.results?.[0]?.text).toBe('WSE-QR-0001 hello');
  });
});
