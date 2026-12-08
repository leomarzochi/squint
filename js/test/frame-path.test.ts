import { afterEach, describe, expect, it, vi } from 'vitest';
import { JsFrameBuffer, type EngineBackend } from '../src/backend';
import { processingSize, selectFramePaths, type FramePathEnv } from '../src/frame-path';
import type { EngineConfig, ProcessedMsg, WorkerToMain } from '../src/protocol';
import { mapQuad, runWorker, type WorkerScope } from '../src/worker-runtime';

const webkit: FramePathEnv = { mainMstp: false, mainVideoFrame: true, createImageBitmap: true, worker: { mstp: true, videoFrame: true, webgl2: true } };
const chrome: FramePathEnv = { mainMstp: true, mainVideoFrame: true, createImageBitmap: true, worker: { mstp: false, videoFrame: true, webgl2: true } };
const firefox: FramePathEnv = { mainMstp: false, mainVideoFrame: true, createImageBitmap: true, worker: { mstp: false, videoFrame: true, webgl2: true } };
const old: FramePathEnv = { mainMstp: false, mainVideoFrame: false, createImageBitmap: true, worker: undefined };

describe('frame path selection', () => {
  it('WebKit (Safari 18+, iOS Chrome): worker MSTP first, then VideoFrame, WebGL, bitmap', () => {
    expect(selectFramePaths(webkit)).toEqual(['worker-mstp', 'videoframe', 'bitmap']);
  });
  it('Chrome: main-thread MSTP first; worker-mstp is tried first only if the worker has MSTP', () => {
    expect(selectFramePaths(chrome)).toEqual(['mstp', 'videoframe', 'bitmap']);
    expect(selectFramePaths({ ...chrome, worker: { mstp: true, videoFrame: true, webgl2: true } })[0]).toBe('worker-mstp');
  });
  it('Firefox / old browsers', () => {
    expect(selectFramePaths(firefox)).toEqual(['videoframe', 'bitmap']);
    expect(selectFramePaths(old)).toEqual(['bitmap']);
    expect(selectFramePaths({ ...firefox, mainVideoFrame: false })).toEqual(['bitmap']);
  });
  it('a forced path goes first and keeps the fallbacks; unsupported or rvfc forced paths map sanely', () => {
    expect(selectFramePaths(webkit, 'bitmap')).toEqual(['bitmap', 'worker-mstp', 'videoframe']);
    // WebGL is opt-in only (measured slower than bitmap)
    expect(selectFramePaths(webkit, 'webgl')).toEqual(['webgl', 'worker-mstp', 'videoframe', 'bitmap']);
    expect(selectFramePaths(old, 'webgl')).toEqual(['bitmap']);
    expect(selectFramePaths(webkit, 'rvfc')[0]).toBe('bitmap');
    expect(selectFramePaths(webkit, 'mstp')).toEqual(selectFramePaths(webkit));
    expect(selectFramePaths(chrome, 'auto')).toEqual(selectFramePaths(chrome));
  });
  it('processing size fits the tier box in the frame orientation, never upscales', () => {
    expect(processingSize(1920, 1080, 'high')).toEqual({ w: 1920, h: 1080 });
    expect(processingSize(1920, 1080, 'mid')).toEqual({ w: 1280, h: 720 });
    expect(processingSize(1080, 1920, 'low')).toEqual({ w: 720, h: 1280 });
    expect(processingSize(4032, 3024, 'high')).toEqual({ w: 1440, h: 1080 });
    expect(processingSize(640, 360, 'high')).toEqual({ w: 640, h: 360 });
  });
  it('mapQuad: processing scale, then display rotation and flip', () => {
    expect(mapQuad([10, 20], 960, 540, 1920, 1080).quad).toEqual([20, 40]);
    const r90 = mapQuad([10, 20], 1920, 1080, 1920, 1080, 90);
    expect(r90).toEqual({ quad: [1060, 10], w: 1080, h: 1920 });
    expect(mapQuad([10, 20], 100, 50, 100, 50, 180).quad).toEqual([90, 30]);
    expect(mapQuad([10, 20], 100, 50, 100, 50, 270)).toEqual({ quad: [20, 90], w: 50, h: 100 });
    expect(mapQuad([10, 20], 100, 50, 100, 50, 0, true).quad).toEqual([90, 20]);
  });
});

// ---- worker-mstp in the worker runtime (fake MSTP + VideoFrame) ----

class FakeVF {
  static open = 0;
  closed = false;
  format = 'I420';
  codedWidth = 8; codedHeight = 4; displayWidth = 8; displayHeight = 4;
  visibleRect = { x: 0, y: 0, width: 8, height: 4 };
  constructor(public luma: number) { FakeVF.open++; }
  async copyTo(dst: Uint8Array, o: { layout: { offset: number; stride: number }[] }) {
    const { offset, stride } = o.layout[0]!;
    for (let r = 0; r < 4; r++) dst.fill(this.luma, offset + r * stride, offset + r * stride + 8);
    return [];
  }
  close() { if (!this.closed) { this.closed = true; FakeVF.open--; } }
}

function installWorkerMstp(frames: number[], opts: { throwCtor?: boolean } = {}) {
  let i = 0;
  let release: (() => void) | null = null;
  const reader = {
    read: () => new Promise<{ done: boolean; value?: FakeVF }>((res) => {
      if (i >= frames.length) { release = () => res({ done: true }); return; }
      setTimeout(() => res({ done: false, value: new FakeVF(frames[i++]!) }), 1);
    }),
    cancel: async () => { release?.(); },
    releaseLock() {},
  };
  vi.stubGlobal('VideoFrame', FakeVF);
  vi.stubGlobal('MediaStreamTrackProcessor', function () {
    if (opts.throwCtor) throw new Error('nope');
    return { readable: { getReader: () => reader } };
  });
}

const cfg: EngineConfig = { symbologies: ['qr'], tier: 'high', budgetMs: 0, maxCascadeLevel: -2, roi: null, minLength: {}, duplicateCooldownMs: 0, debug: { telemetryEveryFrame: true } };

function setup(c: EngineConfig = cfg) {
  const sent: WorkerToMain[] = [];
  let listener: ((e: { data: unknown }) => void) | null = null;
  const scope: WorkerScope = { postMessage: (m) => void sent.push(m as WorkerToMain), addEventListener: (_t, l) => void (listener = l) };
  const fb = new JsFrameBuffer();
  const seen: number[] = [];
  const be: EngineBackend = {
    kind: 'se', version: 'fake', variant: 'simd-st', providesStats: false,
    frameBuffer: (w, h) => fb.get(w, h),
    process: async (w, h) => {
      seen.push(fb.get(w, h).y[0]!);
      await new Promise((r) => setTimeout(r, 15)); // slow engine: frames pile up meanwhile
      return { results: [] };
    },
    decodeImage: () => [], setConfig() {}, destroy() {},
  };
  const rt = runWorker(scope, { se: async () => be }, { hardwareConcurrency: 8, tierBench: () => ({ benchMs: 10, impl: 'js' }) });
  return { sent, seen, rt, c, deliver: (d: unknown) => listener!({ data: d }) };
}

afterEach(() => { vi.unstubAllGlobals(); FakeVF.open = 0; });

describe('worker-mstp in the worker', () => {
  it('reports ok after the first frame, processes the newest frame back to back, drops + closes stale ones', async () => {
    installWorkerMstp([1, 2, 3, 4, 5, 6, 7, 8]);
    const { sent, seen, rt, deliver } = setup();
    deliver({ type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'x/', config: cfg, tier: 'auto' });
    await rt.idle();
    expect(sent[0]).toMatchObject({ type: 'ready', workerCaps: { mstp: true, videoFrame: true } });
    const track = { stop: vi.fn() };
    deliver({ type: 'track', track, timeOrigin: 0 });
    await vi.waitFor(() => expect(sent.some((m) => m.type === 'trackState')).toBe(true));
    expect(sent.find((m) => m.type === 'trackState')).toEqual({ type: 'trackState', ok: true });
    await vi.waitFor(() => expect(seen.at(-1)).toBe(8), { timeout: 2000 });
    await rt.idle();
    const processed = sent.filter((m): m is ProcessedMsg => m.type === 'processed' && !m.skipped);
    // fewer frames processed than read (engine is slower than the camera), and the last one is the newest
    expect(processed.length).toBeLessThan(8);
    expect(processed.length).toBe(seen.length);
    const tel = processed.at(-1)!.telemetry!;
    expect(tel.workerDropped).toBe(8 - seen.length);
    expect(tel.timing).toMatchObject({ acquireMainMs: 0 });
    expect(tel.timing!.engineMs).toBeGreaterThan(5);
    expect(processed.every((p) => typeof p.ts === 'number' && p.id >= 1 << 30)).toBe(true);
    expect(FakeVF.open).toBe(0);
    deliver({ type: 'trackStop' });
    expect(track.stop).toHaveBeenCalled();
  });

  it('rate cap: frames beyond maxFps are throttled (not dropped) and telemetry reports duty + rate', async () => {
    installWorkerMstp(Array.from({ length: 40 }, (_, i) => i + 1));
    const { sent, deliver, rt } = setup({ ...cfg, rate: { maxFps: 10, idleFps: 0, idleAfterMs: 1000 } });
    deliver({ type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'x/', config: { ...cfg, rate: { maxFps: 10, idleFps: 0, idleAfterMs: 1000 } }, tier: 'auto' });
    await rt.idle();
    deliver({ type: 'track', track: { stop() {} }, timeOrigin: 0 });
    await new Promise((r) => setTimeout(r, 160));
    const processed = sent.filter((m): m is ProcessedMsg => m.type === 'processed' && !m.skipped);
    expect(processed.length).toBeGreaterThanOrEqual(1);
    expect(processed.length).toBeLessThanOrEqual(3); // 100 ms spacing
    const tel = processed.at(-1)!.telemetry!;
    expect(tel).toMatchObject({ duty: 'active', rateFps: 10 });
    deliver({ type: 'trackStop' });
    await vi.waitFor(() => expect(FakeVF.open).toBe(0));
    const last = sent.filter((m): m is ProcessedMsg => m.type === 'processed').at(-1)!;
    expect(last.holdMs ?? 0).toBeGreaterThanOrEqual(0);
  });

  it('reports failure when MSTP cannot be created (main falls back)', async () => {
    installWorkerMstp([1], { throwCtor: true });
    const { sent, rt, deliver } = setup();
    deliver({ type: 'init', protocol: 1, backend: 'se', variant: 'simd-st', wasmUrl: 'x/', config: cfg, tier: 'auto' });
    await rt.idle();
    const track = { stop: vi.fn() };
    deliver({ type: 'track', track, timeOrigin: 0 });
    expect(sent.at(-1)).toMatchObject({ type: 'trackState', ok: false });
    expect(track.stop).toHaveBeenCalled();
  });
});
