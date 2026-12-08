import { describe, expect, it } from 'vitest';
import type { EngineBackend } from '../src/backend';
import { JsFrameBuffer } from '../src/backend';
import { frameTransfer, isMainToWorker, isWorkerToMain, TelemetryThrottle, type EngineConfig, type WorkerToMain } from '../src/protocol';
import { applyTier, planeLayout, runWorker, type WorkerScope } from '../src/worker-runtime';

const cfg = (over: Partial<EngineConfig> = {}): EngineConfig => ({
  symbologies: ['qr'], tier: 'low', budgetMs: 0, maxCascadeLevel: -2, roi: null, minLength: {}, duplicateCooldownMs: 0, debug: {}, ...over,
});

function fakeScope() {
  const sent: { msg: WorkerToMain; transfer: Transferable[] }[] = [];
  let listener: ((e: { data: unknown }) => void) | null = null;
  const scope: WorkerScope = {
    postMessage: (msg, transfer = []) => void sent.push({ msg: msg as WorkerToMain, transfer }),
    addEventListener: (_t, l) => void (listener = l),
    close: () => {},
  };
  return { scope, sent, deliver: (data: unknown) => listener!({ data }) };
}

function fakeBackend(opts: { throwOnProcess?: boolean; bench?: number } = {}): EngineBackend & { lastFrame: Uint8Array | null; configs: EngineConfig[] } {
  const fb = new JsFrameBuffer();
  const be = {
    kind: 'se' as const, version: 'fake', variant: 'simd-st', providesStats: false, lastFrame: null as Uint8Array | null, configs: [] as EngineConfig[],
    frameBuffer: (w: number, h: number) => fb.get(w, h),
    process(w: number, h: number) {
      if (opts.throwOnProcess) throw new Error('trap');
      be.lastFrame = fb.get(w, h).y.slice();
      return { results: be.lastFrame[0] === 200 ? [{ symbology: 'qr' as const, text: 'X', bytes: new Uint8Array([88]), quad: [0, 0, 1, 0, 1, 1, 0, 1], confidence: 1, trackId: 3 }] : [] };
    },
    decodeImage: () => [],
    setConfig: (c: EngineConfig) => void be.configs.push(c),
    benchTier: () => opts.bench,
    destroy() {},
  };
  return be;
}

const init = { type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'http://x/', config: cfg(), tier: 'auto' } as const;

describe('protocol', () => {
  it('type guards', () => {
    expect(isMainToWorker({ type: 'frame' })).toBe(true);
    expect(isMainToWorker({ type: 'ready' })).toBe(false);
    expect(isWorkerToMain({ type: 'processed' })).toBe(true);
    expect(isWorkerToMain(null)).toBe(false);
    const ab = new ArrayBuffer(4);
    expect(frameTransfer(ab)).toEqual([ab]);
  });
  it('telemetry throttle is 2 Hz unless every-frame', () => {
    const t = new TelemetryThrottle(500);
    expect(t.shouldSend(0)).toBe(true);
    expect(t.shouldSend(100)).toBe(false);
    expect(t.shouldSend(100, true)).toBe(true);
    expect(t.shouldSend(700)).toBe(true);
  });
  it('plane layouts put Y at offset 0 with stride w', () => {
    expect(planeLayout('I420', 4, 2)).toEqual({ layout: [{ offset: 0, stride: 4 }, { offset: 8, stride: 2 }, { offset: 10, stride: 2 }], total: 12 });
    expect(planeLayout('NV12', 4, 2)!.total).toBe(12);
    expect(planeLayout('I420A', 4, 2)!.total).toBe(20);
    expect(planeLayout('RGBA', 4, 2)).toBeNull();
  });
  it('applyTier fills defaults but keeps explicit values', () => {
    expect(applyTier(cfg(), 'mid')).toMatchObject({ tier: 'mid', budgetMs: 33, maxCascadeLevel: 6 });
    expect(applyTier(cfg({ budgetMs: 10, maxCascadeLevel: 2 }), 'high')).toMatchObject({ budgetMs: 10, maxCascadeLevel: 2 });
  });
});

describe('worker runtime', () => {
  it('init → ready (engine bench) → frame → processed with results + telemetry', async () => {
    const { scope, sent, deliver } = fakeScope();
    const be = fakeBackend({ bench: 8 });
    const rt = runWorker(scope, { se: async () => be }, { hardwareConcurrency: 8 });
    deliver(init);
    await rt.idle();
    expect(sent[0]!.msg).toMatchObject({ type: 'ready', tier: 'high', benchMs: 8, benchImpl: 'se_bench_tier', backend: 'se' });
    expect(be.configs.at(-1)).toMatchObject({ tier: 'high', budgetMs: 33 });

    const y = new Uint8Array(16).fill(200);
    deliver({ type: 'frame', id: 7, ts: 123, w: 4, h: 4, frame: y.buffer });
    await rt.idle();
    const p = sent[1]!.msg;
    expect(p.type).toBe('processed');
    if (p.type !== 'processed') return;
    expect(p.id).toBe(7);
    expect(p.results).toHaveLength(1);
    expect(p.results![0]).toMatchObject({ text: 'X', frameId: 7, timestamp: 123, trackId: 3 });
    expect(p.telemetry).toMatchObject({ frameId: 7, frameWidth: 4, ingestPath: 'y8', meanLuma: 200, backend: 'se' });
    // second frame within 500 ms: no telemetry, empty results omitted
    deliver({ type: 'frame', id: 8, ts: 124, w: 4, h: 4, frame: new Uint8Array(16).buffer });
    await rt.idle();
    const p2 = sent[2]!.msg;
    expect(p2).toEqual({ type: 'processed', id: 8, ts: 124 });
  });

  it('JS tier bench when the engine has none; forced tier skips bench', async () => {
    const a = fakeScope();
    const rt = runWorker(a.scope, { se: async () => fakeBackend() }, { tierBench: () => ({ benchMs: 60, impl: 'js' }), hardwareConcurrency: 8 });
    a.deliver(init);
    await rt.idle();
    expect(a.sent[0]!.msg).toMatchObject({ type: 'ready', tier: 'low', benchImpl: 'js' });
    const b = fakeScope();
    const rt2 = runWorker(b.scope, { se: async () => fakeBackend() });
    b.deliver({ ...init, tier: 'mid' });
    await rt2.idle();
    expect(b.sent[0]!.msg).toMatchObject({ type: 'ready', tier: 'mid', benchMs: -1 });
  });

  it('paused / uninitialized frames are skipped and closed', async () => {
    const { scope, sent, deliver } = fakeScope();
    const rt = runWorker(scope, { se: async () => fakeBackend() });
    let closed = 0;
    const frame = Object.assign(new ArrayBuffer(16), {});
    deliver({ type: 'frame', id: 1, ts: 0, w: 4, h: 4, frame });
    await rt.idle();
    expect(sent[0]!.msg).toEqual({ type: 'processed', id: 1, ts: 0, skipped: true });
    deliver({ ...init, tier: 'low' });
    await rt.idle();
    deliver({ type: 'pause' });
    const bmp = { width: 4, height: 4, close: () => closed++ };
    deliver({ type: 'frame', id: 2, ts: 0, w: 4, h: 4, frame: bmp });
    await rt.idle();
    expect(sent.at(-1)!.msg).toMatchObject({ id: 2, skipped: true });
    expect(closed).toBe(1);
  });

  it('echoFrames transfers a copy of the Y plane; skipDecode skips the backend', async () => {
    const { scope, sent, deliver } = fakeScope();
    const be = fakeBackend();
    const rt = runWorker(scope, { se: async () => be });
    deliver({ ...init, tier: 'low', config: cfg({ debug: { echoFrames: true, skipDecode: true, telemetryEveryFrame: true } }) });
    await rt.idle();
    deliver({ type: 'frame', id: 1, ts: 5, w: 4, h: 4, frame: new Uint8Array(16).fill(200).buffer });
    await rt.idle();
    const last = sent.at(-1)!;
    expect(last.msg).toMatchObject({ type: 'processed', id: 1 });
    if (last.msg.type !== 'processed') return;
    expect(last.msg.results).toBeUndefined();
    expect(be.lastFrame).toBeNull();
    expect(new Uint8Array(last.msg.echo!.y)[0]).toBe(200);
    expect(last.transfer).toEqual([last.msg.echo!.y]);
    expect(last.msg.telemetry).toBeDefined();
  });

  it('backend failure → fatal worker-crashed error; unknown backend → wasm-load-failed', async () => {
    const a = fakeScope();
    const rt = runWorker(a.scope, { se: async () => fakeBackend({ throwOnProcess: true }) });
    a.deliver({ ...init, tier: 'low' });
    await rt.idle();
    a.deliver({ type: 'frame', id: 1, ts: 0, w: 4, h: 4, frame: new ArrayBuffer(16) });
    await rt.idle();
    expect(a.sent.map((s) => s.msg.type)).toEqual(['ready', 'processed', 'error']);
    expect(a.sent[2]!.msg).toMatchObject({ code: 'worker-crashed', fatal: true });
    const b = fakeScope();
    const rt2 = runWorker(b.scope, {});
    b.deliver({ ...init, backend: 'zxing' });
    await rt2.idle();
    expect(b.sent[0]!.msg).toMatchObject({ type: 'error', code: 'wasm-load-failed' });
  });

  it('roi/config messages reach the backend; decodeImage replies; destroy acks', async () => {
    const { scope, sent, deliver } = fakeScope();
    const be = fakeBackend();
    const rt = runWorker(scope, { se: async () => be });
    deliver({ ...init, tier: 'low' });
    deliver({ type: 'roi', rect: { x: 0.1, y: 0.1, width: 0.5, height: 0.5 } });
    deliver({ type: 'config', config: { symbologies: ['qr', 'code128'] } });
    deliver({ type: 'decodeImage', reqId: 9, bitmap: { y8: new ArrayBuffer(4), width: 2, height: 2 } });
    deliver({ type: 'destroy' });
    await rt.idle();
    expect(be.configs.at(-1)).toMatchObject({ roi: { x: 0.1 }, symbologies: ['qr', 'code128'] });
    expect(sent.map((s) => s.msg.type)).toEqual(['ready', 'imageResult', 'destroyed']);
  });
});

describe('worker watchdog', () => {
  it('a backend that never settles becomes a fatal error', async () => {
    const { scope, sent, deliver } = fakeScope();
    const be = { ...fakeBackend(), process: () => new Promise<never>(() => {}) };
    const rt = runWorker(scope, { se: async () => be }, { processTimeoutMs: 20 });
    deliver({ ...init, tier: 'low' });
    deliver({ type: 'frame', id: 1, ts: 0, w: 4, h: 4, frame: new ArrayBuffer(16) });
    await rt.idle();
    expect(sent.map((s) => s.msg.type)).toEqual(['ready', 'processed', 'error']);
    expect(sent[2]!.msg).toMatchObject({ code: 'worker-crashed', message: expect.stringContaining('did not finish') });
  });
});
