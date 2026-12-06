// Worker-side protocol handler (docs/08). Backends are registered by the worker entry, so the comparator
// backends (zxing-wasm) never become dependencies of the library worker (js/src/worker.ts).
import type { BackendFactory, EngineBackend } from './backend.js';
import { computeStats, copyYStrided, packY, rgbaToY } from './luma.js';
import {
  emptyStageMs, isMainToWorker, processedTransfer, TelemetryThrottle,
  type DecodeImageMsg, type EngineConfig, type FrameMsg, type InitMsg, type MainToWorker,
  type ProcessedMsg, type RawResult, type WireResult, type WorkerTelemetry, type WorkerToMain,
} from './protocol.js';
import { classifyTier, runTierBench, TIER_PROFILES } from './tier.js';
import type { BackendKind, Tier } from './types.js';

export interface WorkerScope {
  postMessage(msg: unknown, transfer?: Transferable[]): void;
  addEventListener(type: 'message', listener: (e: { data: unknown }) => void): void;
  close?(): void;
}

export const WORKER_VERSION = '0.1.0';

/**
 * Plane layouts for copying a whole I420/I420A/NV12 frame into one buffer with the Y plane at offset 0
 * and row stride `ys` (the engine's se_frame_stride). Chroma planes are packed after Y (we ignore them).
 */
export function planeLayout(format: string, w: number, h: number, ys = w): { layout: PlaneLayout[]; total: number } | null {
  const cw = Math.ceil(w / 2);
  const ch = Math.ceil(h / 2);
  const y = ys * h;
  switch (format) {
    case 'I420':
      return { layout: [{ offset: 0, stride: ys }, { offset: y, stride: cw }, { offset: y + cw * ch, stride: cw }], total: y + 2 * cw * ch };
    case 'I420A':
      return {
        layout: [{ offset: 0, stride: ys }, { offset: y, stride: cw }, { offset: y + cw * ch, stride: cw }, { offset: y + 2 * cw * ch, stride: w }],
        total: y + 2 * cw * ch + w * h,
      };
    case 'NV12':
      return { layout: [{ offset: 0, stride: ys }, { offset: y, stride: 2 * cw }], total: y + 2 * cw * ch };
    default:
      return null;
  }
}

/** Resolve tier-dependent fields (budgetMs <= 0 and maxCascadeLevel < -1 mean "use the tier default"). */
export function applyTier(cfg: EngineConfig, tier: Tier): EngineConfig {
  const p = TIER_PROFILES[tier];
  return {
    ...cfg,
    tier,
    budgetMs: cfg.budgetMs > 0 ? cfg.budgetMs : p.budgetMs,
    maxCascadeLevel: cfg.maxCascadeLevel >= -1 ? cfg.maxCascadeLevel : p.maxCascadeLevel,
  };
}

interface RuntimeDeps {
  now?: () => number;
  hardwareConcurrency?: number;
  /** A backend call that has not settled after this long is treated as a crash (default 5000 ms). */
  processTimeoutMs?: number;
  /** Override the tier bench (tests). */
  tierBench?: () => { benchMs: number; impl: string };
}

export interface WorkerRuntime {
  /** Resolves when all queued messages have been handled (tests). */
  idle(): Promise<void>;
  handle(msg: MainToWorker): Promise<void>;
}

export function runWorker(scope: WorkerScope, factories: Partial<Record<BackendKind, BackendFactory>>, deps: RuntimeDeps = {}): WorkerRuntime {
  const now = deps.now ?? (() => performance.now());
  let backend: EngineBackend | null = null;
  let cfg: EngineConfig | null = null;
  let tier: Tier = 'low';
  let kind: BackendKind = 'se';
  let paused = false;
  let destroyed = false;
  let processed = 0;
  let scratch = new Uint8Array(0);
  const throttle = new TelemetryThrottle(500);
  let chain: Promise<void> = Promise.resolve();

  const post = (m: WorkerToMain, t: Transferable[] = []) => scope.postMessage(m, t);
  const getScratch = (n: number) => {
    if (scratch.length < n) scratch = new Uint8Array(n);
    return scratch.subarray(0, n);
  };
  const watchdog = <T>(p: T | Promise<T>, what: string): Promise<T> => {
    const ms = deps.processTimeoutMs ?? 5000;
    let timer: ReturnType<typeof setTimeout> | undefined;
    return Promise.race([
      Promise.resolve(p),
      new Promise<T>((_, rej) => (timer = setTimeout(() => rej(new Error(`${what} did not finish within ${ms} ms`)), ms))),
    ]).finally(() => clearTimeout(timer));
  };
  const closeFrame = (f: unknown) => {
    try { (f as { close?: () => void }).close?.(); } catch { /* already closed */ }
  };

  /** Tightly packed RGBA → backend frame buffer, via the engine's SIMD converter when it has one. */
  function writeRgba(be: EngineBackend, rgba: Uint8Array | Uint8ClampedArray, w: number, h: number, bgr = false): 'rgba-engine' | 'rgba' {
    const inp = !bgr && be.rgbaInput ? be.rgbaInput(w, h) : null;
    if (inp && be.ingestRgba) {
      inp.set(rgba.subarray(0, w * h * 4));
      be.ingestRgba(w, h);
      return 'rgba-engine';
    }
    const fb = be.frameBuffer(w, h);
    rgbaToY(rgba, fb.y, w, h, w * 4, bgr, fb.stride);
    return 'rgba';
  }

  async function drawToRgba(src: CanvasImageSource, sx: number, sy: number, w: number, h: number): Promise<Uint8ClampedArray> {
    const C = (globalThis as { OffscreenCanvas?: typeof OffscreenCanvas }).OffscreenCanvas;
    if (!C) throw new Error('OffscreenCanvas unavailable');
    const canvas = new C(w, h);
    const ctx = canvas.getContext('2d', { willReadFrequently: true }) as OffscreenCanvasRenderingContext2D | null;
    if (!ctx) throw new Error('2d context unavailable');
    ctx.drawImage(src, sx, sy, w, h, 0, 0, w, h);
    return ctx.getImageData(0, 0, w, h).data;
  }

  /** Writes the frame's luma into the backend frame buffer. Never closes the frame (caller does). */
  type Ingested = { w: number; h: number; path: string };
  async function ingest(msg: FrameMsg, be: EngineBackend): Promise<Ingested> {
    const f = msg.frame;
    if (f instanceof ArrayBuffer) {
      const fb = be.frameBuffer(msg.w, msg.h);
      copyYStrided(new Uint8Array(f), msg.w, msg.h, fb.y, fb.stride);
      return { w: msg.w, h: msg.h, path: 'y8' };
    }
    const VF = (globalThis as { VideoFrame?: typeof VideoFrame }).VideoFrame;
    if (VF && f instanceof VF) {
      const vr = f.visibleRect ?? { x: 0, y: 0, width: f.codedWidth, height: f.codedHeight };
      // Even-aligned rect: required by copyTo for chroma-subsampled formats.
      const rect = { x: vr.x & ~1, y: vr.y & ~1, width: vr.width & ~1, height: vr.height & ~1 };
      const w = rect.width, h = rect.height;
      const fmt = f.format ?? '';
      const pl = planeLayout(fmt, w, h, be.frameBuffer(w, h).stride);
      if (pl) {
        const fb = be.frameBuffer(w, h);
        if (fb.capacity.length >= pl.total) {
          await f.copyTo(fb.capacity, { rect, layout: pl.layout });
          return { w, h, path: 'y-plane' };
        }
        const s = getScratch(pl.total);
        await f.copyTo(s, { rect, layout: pl.layout });
        be.frameBuffer(w, h).y.set(s.subarray(0, fb.stride * h)); // re-fetch: views may move across await
        return { w, h, path: 'y-plane-scratch' };
      }
      if (fmt === 'RGBA' || fmt === 'RGBX' || fmt === 'BGRA' || fmt === 'BGRX') {
        const bgr = fmt.startsWith('BGR');
        const direct = !bgr && be.rgbaInput ? be.rgbaInput(w, h) : null;
        if (direct && be.ingestRgba) {
          await f.copyTo(direct, { rect, layout: [{ offset: 0, stride: w * 4 }] });
          be.ingestRgba(w, h);
          return { w, h, path: 'rgba-engine' };
        }
        const s = getScratch(w * h * 4);
        await f.copyTo(s, { rect, layout: [{ offset: 0, stride: w * 4 }] });
        return { w, h, path: writeRgba(be, s, w, h, bgr) };
      }
      const px = await drawToRgba(f as unknown as CanvasImageSource, rect.x, rect.y, w, h);
      writeRgba(be, px, w, h);
      return { w, h, path: 'canvas' };
    }
    // ImageBitmap (rVFC fallback path)
    const bmp = f as ImageBitmap;
    const w = bmp.width, h = bmp.height;
    writeRgba(be, await drawToRgba(bmp, 0, 0, w, h), w, h);
    return { w, h, path: 'canvas' };
  }

  const toWire = (r: RawResult, frameId: number, ts: number): WireResult => ({ ...r, frameId, timestamp: ts });

  async function onInit(m: InitMsg): Promise<void> {
    kind = m.backend;
    const factory = factories[kind];
    if (!factory) {
      post({ type: 'error', code: 'wasm-load-failed', message: `backend '${kind}' is not registered in this worker`, fatal: true });
      return;
    }
    try {
      const provisional = applyTier(m.config, m.tier === 'auto' ? 'low' : m.tier);
      backend = await factory({ variant: m.variant, wasmUrl: m.wasmUrl, config: provisional });
      let benchMs = -1;
      let benchImpl = 'forced';
      if (m.tier === 'auto') {
        const native = backend.benchTier?.();
        if (native !== undefined) {
          benchMs = native;
          benchImpl = 'se_bench_tier';
        } else {
          const r = deps.tierBench ? deps.tierBench() : runTierBench();
          benchMs = r.benchMs;
          benchImpl = r.impl;
        }
        const cores = deps.hardwareConcurrency ?? (globalThis as { navigator?: { hardwareConcurrency?: number } }).navigator?.hardwareConcurrency;
        tier = classifyTier(benchMs, cores);
      } else {
        tier = m.tier;
      }
      cfg = applyTier(m.config, tier);
      backend.setConfig(cfg);
      post({ type: 'ready', version: `${WORKER_VERSION} (${backend.version})`, variant: backend.variant, tier, benchMs, benchImpl, backend: kind, engineConfirms: backend.engineConfirms === true });
    } catch (e) {
      backend = null;
      post({ type: 'error', code: 'wasm-load-failed', message: (e as Error).message ?? String(e), fatal: true });
    }
  }

  async function onFrame(m: FrameMsg): Promise<void> {
    const be = backend;
    if (!be || !cfg || paused || destroyed) {
      closeFrame(m.frame);
      post({ type: 'processed', id: m.id, skipped: true });
      return;
    }
    const t0 = now();
    let out: ProcessedMsg;
    try {
      const ing = await ingest(m, be);
      closeFrame(m.frame); // release the camera buffer as early as possible
      const tIngest = now() - t0;
      const res = cfg.debug.skipDecode ? { results: [] } : await watchdog(be.process(ing.w, ing.h, m.ts, cfg.budgetMs), `${kind} backend process()`);
      processed++;
      out = { type: 'processed', id: m.id };
      const results = res.results.slice(0, 1).map((r) => toWire(r, m.id, m.ts)); // v1: single code
      if (results.length) out.results = results;
      if (throttle.shouldSend(now(), cfg.debug.telemetryEveryFrame)) {
        const stageMs = emptyStageMs();
        const bt = 'telemetry' in res ? res.telemetry : undefined;
        if (bt?.stageMs) Object.assign(stageMs, bt.stageMs);
        stageMs.ingest = tIngest + (bt?.stageMs?.ingest ?? 0);
        let stats = { meanLuma: bt?.meanLuma ?? 0, noiseSigma: bt?.noiseSigma ?? 0, saturatedRatio: bt?.saturatedRatio ?? 0, sharpness: bt?.sharpness ?? 0 };
        if (!be.providesStats) {
          const ts0 = now();
          const fb = be.frameBuffer(ing.w, ing.h);
          stats = computeStats(fb.y, ing.w, ing.h, 4, undefined, fb.stride);
          stageMs.stats = now() - ts0;
        }
        stageMs.total = now() - t0;
        const tel: WorkerTelemetry = {
          backend: kind, tier, variant: be.variant, frameId: m.id, frameWidth: ing.w, frameHeight: ing.h,
          ingestPath: ing.path, stageMs, ...stats, processed,
        };
        if (bt?.candidates !== undefined) tel.candidates = bt.candidates;
        if (bt?.candidateCenter !== undefined) tel.candidateCenter = bt.candidateCenter;
        if (bt?.engine) tel.engine = bt.engine;
        out.telemetry = tel;
      }
      if (cfg.debug.echoFrames) {
        const fb = be.frameBuffer(ing.w, ing.h);
        const copy = packY(fb.y, ing.w, ing.h, fb.stride);
        out.echo = { y: copy.buffer, w: ing.w, h: ing.h, ts: m.ts };
      }
    } catch (e) {
      closeFrame(m.frame);
      post({ type: 'processed', id: m.id, skipped: true });
      post({ type: 'error', code: 'worker-crashed', message: (e as Error).message ?? String(e), fatal: true });
      return;
    }
    post(out, processedTransfer(out));
  }

  async function onDecodeImage(m: DecodeImageMsg): Promise<void> {
    const be = backend;
    if (!be) {
      post({ type: 'imageResult', reqId: m.reqId, results: [], error: 'not ready' });
      return;
    }
    try {
      const b = m.bitmap;
      let w: number, h: number;
      if ('y8' in b) {
        w = b.width; h = b.height;
        const fb = be.frameBuffer(w, h);
        copyYStrided(new Uint8Array(b.y8), w, h, fb.y, fb.stride);
      } else if ('rgba' in b) {
        w = b.width; h = b.height;
        writeRgba(be, new Uint8Array(b.rgba), w, h);
      } else {
        w = b.width; h = b.height;
        writeRgba(be, await drawToRgba(b, 0, 0, w, h), w, h);
        closeFrame(b);
      }
      const rs = await watchdog(be.decodeImage(w, h), `${kind} backend decodeImage()`);
      post({ type: 'imageResult', reqId: m.reqId, results: rs.map((r) => toWire(r, -1, now())) });
    } catch (e) {
      post({ type: 'imageResult', reqId: m.reqId, results: [], error: (e as Error).message ?? String(e) });
    }
  }

  async function handle(m: MainToWorker): Promise<void> {
    switch (m.type) {
      case 'init': return onInit(m);
      case 'frame': return onFrame(m);
      case 'config':
        if (cfg) {
          cfg = { ...cfg, ...m.config, debug: { ...cfg.debug, ...(m.config.debug ?? {}) } };
          cfg = applyTier(cfg, m.config.tier ?? tier);
          tier = cfg.tier;
          backend?.setConfig(cfg);
        }
        return;
      case 'roi':
        if (cfg) {
          cfg = { ...cfg, roi: m.rect };
          backend?.setConfig(cfg);
        }
        return;
      case 'pause': paused = true; return;
      case 'resume': paused = false; return;
      case 'decodeImage': return onDecodeImage(m);
      case 'destroy':
        destroyed = true;
        try { backend?.destroy(); } catch { /* ignore */ }
        backend = null;
        post({ type: 'destroyed' });
        scope.close?.();
        return;
    }
  }

  scope.addEventListener('message', (e) => {
    const m = e.data;
    if (!isMainToWorker(m)) return;
    // pause/resume take effect immediately; everything else is serialized (one frame buffer).
    if (m.type === 'pause') { paused = true; return; }
    if (m.type === 'resume') { paused = false; return; }
    chain = chain.then(() => handle(m)).catch((err: unknown) => {
      post({ type: 'error', code: 'worker-crashed', message: String(err), fatal: true });
    });
  });

  return {
    idle: () => chain,
    handle: (m) => (chain = chain.then(() => handle(m))),
  };
}
