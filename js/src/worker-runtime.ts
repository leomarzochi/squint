// Worker-side protocol handler (docs/08). Backends are registered by the worker entry, so the comparator
// backends (zxing-wasm) never become dependencies of the library worker (js/src/worker.ts).
import type { BackendFactory, EngineBackend } from './backend.js';
import { detectWorkerCaps, processingSize } from './frame-path.js';
import { ProcessScheduler } from './scheduler.js';
import { computeStats, copyYStrided, packY, resizeY, rgbaToY } from './luma.js';
import {
  emptyStageMs, isMainToWorker, processedTransfer, TelemetryThrottle,
  type DecodeImageMsg, type EngineConfig, type FrameMsg, type InitMsg, type MainToWorker,
  type ProcessedMsg, type RawResult, type TrackMsg, type WireResult, type WorkerCaps, type WorkerTelemetry, type WorkerToMain,
} from './protocol.js';
import { classifyTier, runTierBench, TIER_PROFILES } from './tier.js';
import type { BackendKind, Tier } from './types.js';

export interface WorkerScope {
  postMessage(msg: unknown, transfer?: Transferable[]): void;
  addEventListener(type: 'message', listener: (e: { data: unknown }) => void): void;
  close?(): void;
}

export const WORKER_VERSION = '0.1.0';
/** Frames up to this size are copied at full resolution (the SE engine's buffers hold 1920x1920). */
const MAX_COPY_DIM = 1920;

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

/**
 * Maps a quad (x0,y0,..x3,y3) from processed-frame pixels (pw x ph) to source pixels (sw x sh, the coded
 * frame), then applies the VideoFrame's display rotation (clockwise degrees) and horizontal flip, so results
 * line up with the <video> element. Returns the display size too.
 */
export function mapQuad(quad: number[], pw: number, ph: number, sw: number, sh: number, rotation = 0, flip = false): { quad: number[]; w: number; h: number } {
  const kx = sw / pw, ky = sh / ph;
  const rot = ((rotation % 360) + 360) % 360;
  const dw = rot === 90 || rot === 270 ? sh : sw;
  const dh = rot === 90 || rot === 270 ? sw : sh;
  const out = new Array<number>(quad.length);
  for (let i = 0; i + 1 < quad.length; i += 2) {
    const x = quad[i]! * kx, y = quad[i + 1]! * ky;
    let X = x, Y = y;
    if (rot === 90) { X = sh - y; Y = x; } else if (rot === 180) { X = sw - x; Y = sh - y; } else if (rot === 270) { X = y; Y = sw - x; }
    out[i] = flip ? dw - X : X;
    out[i + 1] = Y;
  }
  return { quad: out, w: dw, h: dh };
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
  /**
   * Optional WebGL2 luma readback for the 'webgl' frame path and as a fallback when VideoFrame.copyTo fails.
   * Not bundled with the library (it measured slower than the other paths, docs/03); the demo and bench
   * workers inject bench/web/src/gl-luma.ts.
   */
  glLuma?: () => LumaReadback | null;
}

/** Draws `src` scaled to w x h luma pixels into dst (row r at dst[r * stride]); w is a multiple of 4. */
export interface LumaReadback { read(src: TexImageSource, w: number, h: number, dst: Uint8Array, stride: number): void }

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
  let caps: WorkerCaps | null = null;
  // WebGL luma: undefined = not tried yet, null = unavailable. Sticky failure flags avoid retrying per frame.
  let gl: LumaReadback | null | undefined;
  let glDirectFails = false;
  let copyToFails = false;
  let rgbaFormatCopyFails = false;
  // Means for telemetry, reset whenever telemetry is sent.
  const acc = { main: 0, worker: 0, engine: 0, n: 0 };
  // worker-mstp state.
  let trackRun: { reader: ReadableStreamDefaultReader<VideoFrame>; track: MediaStreamTrack; running: boolean } | null = null;
  let pendingVF: { f: VideoFrame; ts: number } | null = null;
  let vfBusy = false;
  let workerDropped = 0;
  let workerThrottled = 0;
  let trackTimer: ReturnType<typeof setTimeout> | null = null;
  const UNCAPPED = { maxFps: 0, idleFps: 0, idleAfterMs: 1000 };
  const sched = new ProcessScheduler(UNCAPPED, now());
  let nextWorkerFrameId = 1 << 30; // disjoint from the main thread's ids
  let clockDelta = 0; // worker performance.now() + clockDelta = main-thread performance.now()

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

  function getGl(): LumaReadback | null {
    if (gl === undefined) gl = deps.glLuma?.() ?? null;
    return gl;
  }

  /** WebGL luma readback at w x h (w multiple of 4) into the backend frame buffer. */
  function glIngest(be: EngineBackend, src: TexImageSource, w: number, h: number): void {
    const g = getGl();
    if (!g) throw new Error('WebGL2 unavailable');
    const fb = be.frameBuffer(w, h);
    if (!glDirectFails) {
      try {
        g.read(src, w, h, fb.y, fb.stride);
        return;
      } catch (e) {
        if (!(e instanceof TypeError)) throw e;
        glDirectFails = true; // e.g. readPixels into a shared (simd-mt) heap view
      }
    }
    const s = getScratch(w * h);
    g.read(src, w, h, s, w);
    copyYStrided(s, w, h, be.frameBuffer(w, h).y, fb.stride);
  }

  /** Processing size for a source frame, width a multiple of 4 (WebGL packing). */
  function procSize(w: number, h: number): { w: number; h: number } {
    const p = processingSize(w, h, cfg?.resolution ?? tier);
    return { w: p.w & ~3, h: p.h };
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
  type Ingested = { w: number; h: number; path: string; srcW: number; srcH: number; rotation: number; flip: boolean };
  async function ingest(msg: FrameMsg, be: EngineBackend): Promise<Ingested> {
    const f = msg.frame;
    if (f instanceof ArrayBuffer) {
      const fb = be.frameBuffer(msg.w, msg.h);
      copyYStrided(new Uint8Array(f), msg.w, msg.h, fb.y, fb.stride);
      return { w: msg.w, h: msg.h, path: 'y8', srcW: msg.w, srcH: msg.h, rotation: 0, flip: false };
    }
    const VF = (globalThis as { VideoFrame?: typeof VideoFrame }).VideoFrame;
    if (VF && f instanceof VF) {
      const vr = f.visibleRect ?? { x: 0, y: 0, width: f.codedWidth, height: f.codedHeight };
      const o = f as VideoFrame & { rotation?: number; flip?: boolean };
      const meta = { srcW: vr.width, srcH: vr.height, rotation: o.rotation ?? 0, flip: o.flip ?? false };
      // Even-aligned rect: required by copyTo for chroma-subsampled formats.
      const rect = { x: vr.x & ~1, y: vr.y & ~1, width: vr.width & ~1, height: vr.height & ~1 };
      const w = rect.width, h = rect.height;
      const fmt = f.format ?? '';
      const ps = procSize(w, h);
      // Larger than the engine's 1920x1920 buffers (camera ignored the constraints): downscale on the GPU.
      // Otherwise the Y plane is copied as is: a plane copy is far cheaper than any GPU readback.
      const tooBig = Math.max(w, h) > MAX_COPY_DIM;
      // More pixels than the processing resolution (camera ignored the constraints): copy the Y plane and
      // resize it in JS (cheaper than any GPU readback).
      const over = ps.w * ps.h * 1.2 < w * h;
      if (over && !copyToFails && planeLayout(fmt, w, h)) {
        try {
          const pl0 = planeLayout(fmt, w, h)!;
          const s = getScratch(pl0.total);
          await f.copyTo(s, { rect, layout: pl0.layout });
          const fb = be.frameBuffer(ps.w, ps.h);
          resizeY(s, w, h, w, fb.y, ps.w, ps.h, fb.stride);
          return { ...ps, path: 'y-plane-resized', ...meta };
        } catch (e) {
          copyToFails = true;
          if (!getGl()) throw e;
        }
      }
      const pl = planeLayout(fmt, w, h, be.frameBuffer(w, h).stride);
      if (pl && !copyToFails && !(tooBig && getGl())) {
        try {
          const fb = be.frameBuffer(w, h);
          if (fb.capacity.length >= pl.total) {
            await f.copyTo(fb.capacity, { rect, layout: pl.layout });
            return { w, h, path: 'y-plane', ...meta };
          }
          const s = getScratch(pl.total);
          await f.copyTo(s, { rect, layout: pl.layout });
          be.frameBuffer(w, h).y.set(s.subarray(0, fb.stride * h)); // re-fetch: views may move across await
          return { w, h, path: 'y-plane-scratch', ...meta };
        } catch (e) {
          copyToFails = true; // e.g. a GPU-backed frame copyTo cannot read: use WebGL / canvas from now on
          if (!getGl()) throw e;
        }
      }
      const rgb = fmt === 'RGBA' || fmt === 'RGBX' || fmt === 'BGRA' || fmt === 'BGRX';
      if (rgb && !copyToFails && !tooBig) {
        const bgr = fmt.startsWith('BGR');
        const direct = be.rgbaInput ? be.rgbaInput(w, h) : null;
        if (direct && be.ingestRgba && (!bgr || !rgbaFormatCopyFails)) {
          try {
            // BGRA: copyTo converts to RGBA when the browser supports the format option, then WASM SIMD RGBA→Y.
            const opts = bgr ? { rect, layout: [{ offset: 0, stride: w * 4 }], format: 'RGBA' } : { rect, layout: [{ offset: 0, stride: w * 4 }] };
            await f.copyTo(direct, opts as VideoFrameCopyToOptions);
            be.ingestRgba(w, h);
            return { w, h, path: 'rgba-engine', ...meta };
          } catch {
            if (!bgr) throw new Error('VideoFrame.copyTo(RGBA) failed');
            rgbaFormatCopyFails = true;
          }
        }
        const s = getScratch(w * h * 4);
        await f.copyTo(s, { rect, layout: [{ offset: 0, stride: w * 4 }] });
        return { w, h, path: writeRgba(be, s, w, h, bgr), ...meta };
      }
      if (getGl()) {
        glIngest(be, f as unknown as TexImageSource, ps.w, ps.h);
        return { ...ps, path: 'webgl', ...meta };
      }
      const px = await drawToRgba(f as unknown as CanvasImageSource, rect.x, rect.y, w, h);
      writeRgba(be, px, w, h);
      return { w, h, path: 'canvas', ...meta };
    }
    // ImageBitmap: 'bitmap' path (already resized on the main thread) or 'webgl' (full size, GPU downscale).
    const bmp = f as ImageBitmap;
    const src = { srcW: msg.w || bmp.width, srcH: msg.h || bmp.height, rotation: 0, flip: false };
    if (msg.path === 'webgl' && getGl()) {
      const ps = procSize(bmp.width, bmp.height);
      glIngest(be, bmp, ps.w, ps.h);
      return { ...ps, path: 'webgl', ...src };
    }
    const w = bmp.width, h = bmp.height;
    writeRgba(be, await drawToRgba(bmp, 0, 0, w, h), w, h);
    return { w, h, path: 'canvas', ...src };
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
      sched.setOptions(cfg.rate ?? UNCAPPED);
      sched.wake(now());
      caps ??= { ...detectWorkerCaps(), ...(deps.glLuma ? {} : { webgl2: false }) };
      post({ type: 'ready', version: `${WORKER_VERSION} (${backend.version})`, variant: backend.variant, tier, benchMs, benchImpl, backend: kind, engineConfirms: backend.engineConfirms === true, workerCaps: caps });
    } catch (e) {
      backend = null;
      post({ type: 'error', code: 'wasm-load-failed', message: (e as Error).message ?? String(e), fatal: true });
    }
  }

  async function onFrame(m: FrameMsg): Promise<void> {
    const be = backend;
    if (!be || !cfg || paused || destroyed) {
      closeFrame(m.frame);
      post({ type: 'processed', id: m.id, ts: m.ts, skipped: true });
      return;
    }
    const t0 = now();
    sched.onStart(t0);
    let out: ProcessedMsg;
    try {
      const ing = await ingest(m, be);
      closeFrame(m.frame); // release the camera buffer as early as possible
      const tIngest = now() - t0;
      const tp = now();
      const res = cfg.debug.skipDecode ? { results: [] } : await watchdog(be.process(ing.w, ing.h, m.ts, cfg.budgetMs), `${kind} backend process()`);
      const tEngine = now() - tp;
      processed++;
      acc.main += m.acquireMs ?? 0;
      acc.worker += tIngest;
      acc.engine += tEngine;
      acc.n++;
      out = { type: 'processed', id: m.id, ts: m.ts };
      {
        const bt0 = 'telemetry' in res ? res.telemetry : undefined;
        sched.onResult(now(), { candidates: bt0?.candidates, tracks: bt0?.engine?.tracks, results: res.results.length });
        const hold = sched.holdMs(now());
        if (hold > 0) out.holdMs = hold;
      }
      // Results in source (display) pixels: undo the processing downscale and the frame rotation.
      const mapped = (q: number[]) => mapQuad(q, ing.w, ing.h, ing.srcW, ing.srcH, ing.rotation, ing.flip);
      const results = res.results.slice(0, 1).map((r) => { const mq = mapped(r.quad); return { ...toWire({ ...r, quad: mq.quad }, m.id, m.ts), fw: mq.w, fh: mq.h }; }); // v1: single code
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
        const disp = mapped([]);
        const tel: WorkerTelemetry = {
          backend: kind, tier, variant: be.variant, frameId: m.id, frameWidth: disp.w, frameHeight: disp.h,
          ingestPath: ing.path, stageMs, ...stats, processed,
          timing: { acquireMainMs: acc.main / acc.n, acquireWorkerMs: acc.worker / acc.n, engineMs: acc.engine / acc.n, frames: acc.n },
          workerDropped, workerThrottled, duty: sched.state(now()), rateFps: sched.rate(now()),
        };
        if (disp.w !== ing.w || disp.h !== ing.h) tel.processSize = { w: ing.w, h: ing.h };
        acc.main = acc.worker = acc.engine = acc.n = 0;
        if (bt?.candidates !== undefined) tel.candidates = bt.candidates;
        if (bt?.candidateCenter !== undefined) {
          const c = bt.candidateCenter;
          tel.candidateCenter = c ? (([x, y]) => ({ x: x!, y: y! }))(mapped([c.x, c.y]).quad) : null;
        }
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
      post({ type: 'processed', id: m.id, ts: m.ts, skipped: true });
      post({ type: 'error', code: 'worker-crashed', message: (e as Error).message ?? String(e), fatal: true });
      return;
    }
    post(out, processedTransfer(out));
  }

  // ---- worker-mstp: read the transferred track here; always process the newest frame ----
  function stopTrack(): void {
    const t = trackRun;
    trackRun = null;
    if (trackTimer) { clearTimeout(trackTimer); trackTimer = null; }
    if (pendingVF) { pendingVF.f.close(); pendingVF = null; }
    if (!t) return;
    t.running = false;
    t.reader.cancel().catch(() => {});
    try { t.track.stop(); } catch { /* ignore */ }
  }

  function kickTrack(): void {
    if (vfBusy || !pendingVF || !trackRun || trackTimer) return;
    const hold = sched.holdMs(now());
    if (hold > 0) {
      trackTimer = setTimeout(() => { trackTimer = null; kickTrack(); }, hold);
      return;
    }
    vfBusy = true;
    const { f, ts } = pendingVF;
    pendingVF = null;
    const vr = f.visibleRect;
    const m: FrameMsg = { type: 'frame', id: nextWorkerFrameId++, ts, w: vr?.width ?? f.displayWidth, h: vr?.height ?? f.displayHeight, frame: f, acquireMs: 0, path: 'worker-mstp' };
    // Same queue as every other message (one frame buffer); the next frame starts as soon as this one ends.
    chain = chain.then(() => onFrame(m)).catch((err: unknown) => {
      post({ type: 'error', code: 'worker-crashed', message: String(err), fatal: true });
    }).finally(() => {
      vfBusy = false;
      kickTrack();
    });
  }

  function onTrack(m: TrackMsg): void {
    stopTrack();
    const Ctor = (globalThis as { MediaStreamTrackProcessor?: new (i: { track: MediaStreamTrack; maxBufferSize?: number }) => { readable: ReadableStream<VideoFrame> } }).MediaStreamTrackProcessor;
    let reader: ReadableStreamDefaultReader<VideoFrame>;
    try {
      if (!Ctor) throw new Error('MediaStreamTrackProcessor unavailable in the worker');
      reader = new Ctor({ track: m.track, maxBufferSize: 1 }).readable.getReader();
    } catch (e) {
      try { m.track.stop(); } catch { /* ignore */ }
      post({ type: 'trackState', ok: false, error: (e as Error).message ?? String(e) });
      return;
    }
    const origin = (globalThis as { performance?: { timeOrigin?: number } }).performance?.timeOrigin;
    clockDelta = origin !== undefined && m.timeOrigin ? origin - m.timeOrigin : 0;
    const run = { reader, track: m.track, running: true };
    trackRun = run;
    void (async () => {
      let first = true;
      while (run.running) {
        let r: ReadableStreamReadResult<VideoFrame>;
        try { r = await reader.read(); } catch (e) {
          if (first && run.running) post({ type: 'trackState', ok: false, error: String(e) });
          break;
        }
        if (r.done || !r.value) {
          if (first && run.running) post({ type: 'trackState', ok: false, error: 'track ended before the first frame' });
          break;
        }
        const f = r.value;
        if (!run.running || destroyed) { f.close(); break; }
        if (first) { first = false; post({ type: 'trackState', ok: true }); }
        if (paused) { f.close(); continue; }
        if (pendingVF) {
          pendingVF.f.close();
          if (vfBusy) workerDropped++; else workerThrottled++; // busy = congestion, else the rate cap held it
        }
        pendingVF = { f, ts: now() + clockDelta };
        kickTrack();
      }
      if (trackRun === run) stopTrack();
    })();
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
      case 'track': return onTrack(m);
      case 'trackStop': return stopTrack();
      case 'config':
        if (cfg) {
          cfg = { ...cfg, ...m.config, debug: { ...cfg.debug, ...(m.config.debug ?? {}) } };
          cfg = applyTier(cfg, m.config.tier ?? tier);
          tier = cfg.tier;
          backend?.setConfig(cfg);
          if (m.config.rate) { sched.setOptions(m.config.rate); sched.wake(now()); }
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
        stopTrack();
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
    if (m.type === 'resume') { paused = false; sched.wake(now()); return; }
    if (m.type === 'track') { onTrack(m); return; }
    if (m.type === 'trackStop') { stopTrack(); return; }
    chain = chain.then(() => handle(m)).catch((err: unknown) => {
      post({ type: 'error', code: 'worker-crashed', message: String(err), fatal: true });
    });
  });

  return {
    idle: () => chain,
    handle: (m) => (chain = chain.then(() => handle(m))),
  };
}
