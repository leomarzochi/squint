// P1.5 Scanner API (docs/08). The main thread does camera control, frame hand-off and events only.
import { CameraController, FocusKicker, LowLightController } from './camera.js';
import { Beeper } from './beep.js';
import { chooseVariant, detectCapabilities } from './caps.js';
import { currentFramePathEnv, processingSize, selectFramePaths } from './frame-path.js';
import { FrameSource, type FrameSourceMode } from './frame-source.js';
import {
  isWorkerToMain, PROTOCOL_VERSION, type EngineConfig, type MainToWorker, type ReadyMsg,
  type WireResult, type WorkerCaps, type WorkerTelemetry, type WorkerToMain,
} from './protocol.js';
import { DEFAULT_IDLE_AFTER_MS, DEFAULT_IDLE_FPS, defaultMaxFps } from './scheduler.js';
import { readCachedTier, safeLocalStorage, writeCachedTier } from './tier.js';
import {
  ScanError, V1_SYMBOLOGIES,
  type Capabilities, type EchoFrame, type FramePath, type Point, type PowerReason, type PowerState, type Rect, type ScannerConfig, type ScanResult,
  type Telemetry, type Tier, type TorchState, type V1Symbology, type Variant,
} from './types.js';

export interface ScannerEvents {
  result: ScanResult;
  telemetry: Telemetry;
  error: ScanError;
  torch: TorchState;
  /** debug.echoFrames: a copy of each processed Y plane (record mode). */
  echo: EchoFrame;
  /** Processing paused / camera suspended (page hidden, idle timeout, app pause) and back. */
  power: PowerState;
}

export interface AttachOptions {
  deviceId?: string;
  /** Use this stream instead of opening the camera (harness / custom sources). */
  stream?: MediaStream;
  /** Force the frame path ('auto' or undefined = best available; see FramePath). Falls back if it fails. */
  frameSource?: FrameSourceMode | 'auto';
}

export interface Scanner {
  attach(target: HTMLVideoElement | HTMLElement, opts?: AttachOptions): Promise<void>;
  on<K extends keyof ScannerEvents>(ev: K, cb: (p: ScannerEvents[K]) => void): () => void;
  pause(): void;
  resume(): void;
  setConfig(partial: Partial<ScannerConfig>): void;
  setRegionOfInterest(rect: Rect | null): void;
  setTorch(on: boolean): Promise<boolean>;
  decodeImage(img: ImageBitmap | ImageData | Blob): Promise<ScanResult[]>;
  destroy(): Promise<void>;
  // ---- extras ----
  readonly info: Readonly<{ variant: string; variantReason: string; tier: Tier; benchMs: number; version: string; backend: string; caps: Capabilities; frameSource: FrameSourceMode | null }>;
  readonly camera: CameraController;
  readonly video: HTMLVideoElement | null;
}

export function validateConfig(c: ScannerConfig): void {
  if (!c || !Array.isArray(c.symbologies) || c.symbologies.length === 0) {
    throw new ScanError('invalid-config', 'config.symbologies must list at least one symbology');
  }
  for (const s of c.symbologies) {
    if (!V1_SYMBOLOGIES.includes(s as V1Symbology)) throw new ScanError('invalid-config', `symbology '${s}' is not supported in v1 (qr, code128)`);
  }
  const r = c.regionOfInterest;
  if (r && (r.width <= 0 || r.height <= 0 || r.x < 0 || r.y < 0 || r.x + r.width > 1.0001 || r.y + r.height > 1.0001)) {
    throw new ScanError('invalid-config', 'regionOfInterest must be normalized (0..1)');
  }
}

/** ScannerConfig → EngineConfig (tier-dependent fields resolved in the worker). */
export function resolveEngineConfig(c: ScannerConfig, tier: Tier = 'low'): EngineConfig {
  return {
    symbologies: [...new Set(c.symbologies)] as V1Symbology[],
    tier,
    budgetMs: 0,
    maxCascadeLevel: -2,
    roi: c.regionOfInterest ?? null,
    minLength: { ...(c.minLength ?? {}) },
    duplicateCooldownMs: c.duplicateCooldownMs ?? 1500,
    debug: { ...(c.debug ?? {}) },
    rate: {
      maxFps: c.power?.maxFps ?? defaultMaxFps(),
      idleFps: c.power?.idleFps ?? DEFAULT_IDLE_FPS,
      idleAfterMs: c.power?.idleAfterMs ?? DEFAULT_IDLE_AFTER_MS,
    },
    resolution: c.resolution ?? 720,
  };
}

/** Frame pixel point -> 0..1 in the video/sensor orientation (iOS: landscape frame under a portrait video = 90 deg cw, as in toScanResult). */
export function framePointToVideoNorm(c: { x: number; y: number }, fw: number, fh: number, vw = 0, vh = 0): { x: number; y: number } {
  return vw && vh && fw > fh !== vw > vh ? { x: 1 - c.y / fh, y: c.x / fw } : { x: c.x / fw, y: c.y / fh };
}

export function toScanResult(r: WireResult, timestamp: number, vw = 0, vh = 0): ScanResult {
  const q = r.quad, fw = r.fw ?? 0, fh = r.fh ?? 0;
  // iOS frames carry no rotation: a landscape frame under a portrait <video> is turned 90 deg cw, then scaled to video pixels
  const k = fw && vw ? (fw > fh !== vw > vh ? 1 : 0) : -1;
  const p = (i: number): Point => {
    const x = q[2 * i] ?? 0, y = q[2 * i + 1] ?? 0;
    return k < 0 ? { x, y } : k ? { x: (fh - y) * vw / fh, y: x * vh / fw } : { x: x * vw / fw, y: y * vh / fh };
  };
  return {
    symbology: r.symbology, text: r.text, bytes: r.bytes, quad: [p(0), p(1), p(2), p(3)],
    confidence: r.confidence, frameId: r.frameId, timestamp, trackId: r.trackId,
    ...(r.level !== undefined ? { level: r.level } : {}),
    ...(r.source !== undefined ? { source: r.source } : {}),
    ...(r.inverted !== undefined ? { inverted: r.inverted } : {}),
    ...(r.mirrored !== undefined ? { mirrored: r.mirrored } : {}),
    ...(r.gs1 !== undefined ? { gs1: r.gs1 } : {}),
  };
}

/** Main-side duplicate suppression (same symbology + text within cooldown). 0 = emit every read. */
export class DuplicateFilter {
  private seen = new Map<string, number>();
  constructor(public cooldownMs: number) {}
  accept(r: { symbology: string; text: string }, now: number): boolean {
    if (this.cooldownMs <= 0) return true;
    const k = `${r.symbology}\u0000${r.text}`;
    const last = this.seen.get(k);
    this.seen.set(k, now);
    if (this.seen.size > 64) this.seen.delete(this.seen.keys().next().value as string);
    return last === undefined || now - last > this.cooldownMs;
  }
}

function defaultBaseUrl(): string {
  const here = '.'; // non-literal: keeps bundlers from treating this as an asset import
  return new URL(here + '/', import.meta.url).href;
}
function withSlash(u: string): string { return u.endsWith('/') ? u : u + '/'; }

class ScannerImpl implements Scanner {
  readonly camera: CameraController;
  video: HTMLVideoElement | null = null;
  info: Scanner['info'];
  private worker: Worker | null = null;
  private listeners = new Map<keyof ScannerEvents, Set<(p: never) => void>>();
  private source: FrameSource | null = null;
  private cfg: ScannerConfig;
  private engineCfg: EngineConfig;
  private wasmUrl: string;
  private variant: Variant;
  private restarts = 0;
  private dead = false;
  private destroyed = false;
  private ready: { resolve: (m: ReadyMsg) => void; reject: (e: ScanError) => void } | null = null;
  private imageReqs = new Map<number, (r: WireResult[], err?: string) => void>();
  private nextReq = 1;
  private frameTs = new Map<number, number>();
  private processedTimes: number[] = [];
  private lastTickAt = 0;
  private lastTickDropped = 0;
  private lastTel: { t: Telemetry; at: number } | null = null;
  private dup: DuplicateFilter;
  private beeper = new Beeper();
  /** Set from 'ready': the backend dedupes / applies min lengths itself. */
  private engineConfirms = false;
  private lowLight: LowLightController | null = null;
  private kicker = new FocusKicker();
  private loopTimer: ReturnType<typeof setInterval> | null = null;
  private ownsVideo = false;
  private torchOn = false;
  private torchSuggested = false;
  private workerCaps: WorkerCaps | undefined;
  private paths: FramePath[] = [];
  private pathIdx = -1;
  private framePath: FramePath | null = null;
  private trackWait: ((ok: boolean, err?: string) => void) | null = null;
  private attachStartedAt = NaN;
  private ttfrMs: number | null = null;
  private latency = { sum: 0, n: 0 };
  private workerDropped = 0;
  private switching = false;
  /** Bumped on every detach: async path negotiation from an older attach() gives up. */
  private attachGen = 0;
  private workerThrottled = 0;
  // ---- power (docs/03 "Power") ----
  private attachOpts: AttachOptions = {};
  private userPaused = false;
  private hidden = false;
  private pausedNow = false;
  private suspended: PowerReason | null = null;
  private restoring: Promise<void> | null = null;
  private hiddenTimer: ReturnType<typeof setTimeout> | null = null;
  private lastInteraction = 0;
  private unlisten: (() => void) | null = null;

  constructor(cfg: ScannerConfig, caps: Capabilities, variant: Variant, variantReason: string, wasmUrl: string) {
    this.cfg = cfg;
    this.variant = variant;
    this.wasmUrl = wasmUrl;
    this.engineCfg = resolveEngineConfig(cfg);
    this.dup = new DuplicateFilter(cfg.duplicateCooldownMs ?? 1500);
    this.beeper.on = cfg.beep === true;
    this.beeper.vibrate = cfg.vibrate === true;
    this.camera = new CameraController({ log: (...a) => console.info('[web-scan-engine]', ...a) });
    this.camera.onLost = (e, fatal) => {
      this.emit('error', e);
      if (fatal) this.suspend('camera-lost'); // resume() reopens the camera
    };
    this.info = { variant, variantReason, tier: 'low', benchMs: -1, version: '', backend: cfg.backend ?? 'se', caps, frameSource: null };
  }

  on<K extends keyof ScannerEvents>(ev: K, cb: (p: ScannerEvents[K]) => void): () => void {
    let set = this.listeners.get(ev);
    if (!set) this.listeners.set(ev, (set = new Set()));
    set.add(cb as (p: never) => void);
    return () => set!.delete(cb as (p: never) => void);
  }
  private emit<K extends keyof ScannerEvents>(ev: K, p: ScannerEvents[K]): void {
    const set = this.listeners.get(ev);
    if (!set || set.size === 0) {
      if (ev === 'error') console.error('[web-scan-engine]', p);
      return;
    }
    for (const cb of set) {
      try { (cb as (p: ScannerEvents[K]) => void)(p); } catch (e) { console.error(e); }
    }
  }

  private post(m: MainToWorker, transfer: Transferable[] = []): void {
    this.worker?.postMessage(m, transfer);
  }

  private makeWorker(): Worker {
    if (this.cfg.createWorker) return this.cfg.createWorker();
    const file = 'worker.js'; // non-literal so bundlers do not rewrite it
    const url = this.cfg.workerUrl ?? new URL(file, import.meta.url);
    return new Worker(url, { type: 'module' });
  }

  /** Spawn the worker, send init, resolve on ready. */
  async boot(): Promise<void> {
    const ua = globalThis.navigator?.userAgent ?? '';
    const forced = this.cfg.tier && this.cfg.tier !== 'auto' ? this.cfg.tier : null;
    const cached = forced ? null : readCachedTier(safeLocalStorage(), ua);
    const w = this.makeWorker();
    this.worker = w;
    w.onmessage = (e: MessageEvent) => this.onMessage(e.data);
    w.onerror = (e: ErrorEvent) => {
      e.preventDefault?.();
      this.onCrash(e.message || 'worker error');
    };
    w.onmessageerror = () => this.onCrash('messageerror');
    const readyP = new Promise<ReadyMsg>((resolve, reject) => (this.ready = { resolve, reject }));
    const timeout = setTimeout(() => this.ready?.reject(new ScanError('wasm-load-failed', 'worker did not become ready within 20 s')), 20000);
    this.post({
      type: 'init', protocol: PROTOCOL_VERSION, backend: this.cfg.backend ?? 'se', variant: this.variant,
      wasmUrl: this.wasmUrl, config: this.engineCfg, tier: forced ?? cached?.tier ?? 'auto',
    });
    try {
      const r = await readyP;
      this.info = { ...this.info, tier: r.tier, benchMs: cached && !forced ? cached.benchMs : r.benchMs, version: r.version, backend: r.backend, variant: r.variant };
      if (!forced && !cached && r.benchMs >= 0) writeCachedTier(safeLocalStorage(), { tier: r.tier, benchMs: r.benchMs, ua, at: Date.now() });
      this.engineCfg = { ...this.engineCfg, tier: r.tier };
      this.engineConfirms = r.engineConfirms === true;
      this.workerCaps = r.workerCaps;
      this.kicker.lowSharpness = r.backend === 'se' && r.engineConfirms ? FocusKicker.ENGINE_LOW_SHARPNESS : FocusKicker.JS_LOW_SHARPNESS;
    } finally {
      clearTimeout(timeout);
      this.ready = null;
    }
  }

  private onMessage(data: unknown): void {
    if (!isWorkerToMain(data)) return;
    const m = data as WorkerToMain;
    switch (m.type) {
      case 'ready':
        this.ready?.resolve(m);
        return;
      case 'processed': {
        this.source?.onProcessed(m.id, m.holdMs ?? 0);
        const ts = this.frameTs.get(m.id) ?? m.ts ?? performance.now();
        this.frameTs.delete(m.id);
        if (!m.skipped) {
          const now = performance.now();
          this.processedTimes.push(now);
          while (this.processedTimes.length && now - this.processedTimes[0]! > 1000) this.processedTimes.shift();
          this.latency.sum += now - ts;
          this.latency.n++;
        }
        if (m.results?.length && this.ttfrMs === null && Number.isFinite(this.attachStartedAt)) {
          this.ttfrMs = performance.now() - this.attachStartedAt;
        }
        if (m.results) {
          for (const r of m.results) {
            const sr = toScanResult(r, ts, this.video?.videoWidth, this.video?.videoHeight);
            this.kicker.notifyDecode(performance.now());
            // SE ABI 2+ does confirmation + cooldown in the engine; the JS filter is the comparator fallback.
            if (this.engineConfirms || this.dup.accept(sr, performance.now())) {
              this.beeper.play(performance.now());
              this.emit('result', sr);
            }
          }
        }
        if (m.telemetry) this.onTelemetry(m.telemetry);
        if (m.echo) this.emit('echo', { y: new Uint8Array(m.echo.y), width: m.echo.w, height: m.echo.h, timestamp: ts, frameId: m.id });
        return;
      }
      case 'imageResult': {
        const cb = this.imageReqs.get(m.reqId);
        this.imageReqs.delete(m.reqId);
        cb?.(m.results, m.error);
        return;
      }
      case 'error':
        if (this.ready) {
          this.ready.reject(new ScanError(m.code, m.message));
          return;
        }
        if (m.fatal) this.onCrash(m.message);
        else this.emit('error', new ScanError(m.code, m.message, true));
        return;
      case 'destroyed':
        return;
      case 'trackState':
        this.trackWait?.(m.ok, m.error);
        return;
    }
  }

  private onTelemetry(w: WorkerTelemetry): void {
    this.workerDropped = w.workerDropped ?? this.workerDropped;
    this.workerThrottled = w.workerThrottled ?? this.workerThrottled;
    const t: Telemetry = {
      fps: this.processedTimes.length,
      droppedFrames: this.droppedTotal(),
      tier: w.tier,
      variant: w.variant,
      stageMs: w.stageMs,
      meanLuma: w.meanLuma,
      noiseSigma: w.noiseSigma,
      saturatedRatio: w.saturatedRatio,
      sharpness: w.sharpness,
      backend: w.backend,
      frameId: w.frameId,
      frameWidth: w.frameWidth,
      frameHeight: w.frameHeight,
      ingestPath: w.ingestPath,
    };
    if (w.candidates !== undefined) t.candidates = w.candidates;
    if (w.candidateCenter !== undefined) t.candidateCenter = w.candidateCenter;
    if (w.engine) t.engine = w.engine;
    if (this.framePath) t.framePath = this.framePath;
    if (w.timing) {
      t.acquireMs = { main: w.timing.acquireMainMs, worker: w.timing.acquireWorkerMs };
      t.engineMs = w.timing.engineMs;
    }
    if (w.processSize) t.processSize = w.processSize;
    if (this.latency.n) t.latencyMs = this.latency.sum / this.latency.n;
    this.latency = { sum: 0, n: 0 };
    t.ttfrMs = this.ttfrMs;
    if (w.duty) t.duty = w.duty;
    if (w.rateFps !== undefined) t.rateFps = w.rateFps;
    t.throttledFrames = (this.source?.throttled ?? 0) + this.workerThrottled;
    t.paused = this.pausedNow;
    this.lastTel = { t, at: performance.now() };
    this.emit('telemetry', t);
  }

  private droppedTotal(): number { return (this.source?.dropped ?? 0) + this.workerDropped; }

  private onCrash(message: string): void {
    if (this.destroyed || this.dead) return;
    if (this.ready) {
      this.ready.reject(new ScanError('wasm-load-failed', message));
      return;
    }
    this.worker?.terminate();
    this.worker = null;
    this.trackWait?.(false, 'worker crashed');
    this.source?.reset();
    this.frameTs.clear();
    for (const cb of this.imageReqs.values()) cb([], 'worker crashed');
    this.imageReqs.clear();
    if (this.restarts >= 1) {
      this.dead = true;
      this.source?.stop();
      this.emit('error', new ScanError('worker-crashed', `worker crashed again, giving up: ${message}`, false));
      return;
    }
    this.restarts++;
    this.emit('error', new ScanError('worker-crashed', `worker crashed, restarting: ${message}`, true));
    this.workerDropped = 0;
    this.boot().then(() => {
      // The transferred track died with the worker: hand a new clone to the new worker.
      if (this.framePath === 'worker-mstp') void this.startPaths(this.pathIdx, this.attachGen);
    }).catch((e: unknown) => {
      this.dead = true;
      this.source?.stop();
      this.emit('error', e instanceof ScanError ? e : new ScanError('worker-crashed', String(e)));
    });
  }

  async attach(target: HTMLVideoElement | HTMLElement, opts: AttachOptions = {}): Promise<void> {
    if (this.destroyed) throw new ScanError('invalid-config', 'scanner destroyed');
    this.beeper.unlock();
    this.detachSource();
    this.attachStartedAt = performance.now();
    let video: HTMLVideoElement;
    if (target instanceof HTMLVideoElement) {
      video = target;
    } else {
      video = document.createElement('video');
      video.style.cssText = 'width:100%;height:100%;object-fit:cover;display:block';
      target.appendChild(video);
      this.ownsVideo = true;
    }
    video.muted = true;
    video.playsInline = true;
    video.setAttribute('playsinline', '');
    video.autoplay = true;
    this.video = video;

    if (opts.stream) await this.camera.useStream(opts.stream);
    else await this.startCamera(opts.deviceId);
    this.attachOpts = opts;
    this.suspended = null;
    await this.playVideo();
    this.listenPower();

    this.ttfrMs = null;
    this.paths = selectFramePaths(currentFramePathEnv(this.workerCaps), opts.frameSource);
    await this.startPaths(0, this.attachGen);

    this.lowLight = new LowLightController({
      torchMode: this.cfg.torch ?? 'manual',
      exposure: this.camera.exposureRange,
      torchSupported: this.camera.torchSupported,
    });
    this.torchOn = false;
    this.emitTorch();
    this.loopTimer = setInterval(() => void this.controlTick(), 500);
  }

  private async startCamera(deviceId?: string): Promise<void> {
    await this.camera.start({ tier: this.info.tier, resolution: this.cfg.resolution ?? 720, ...(deviceId ? { deviceId } : {}) });
  }

  private async playVideo(): Promise<void> {
    const video = this.video!;
    video.srcObject = this.camera.stream!;
    // play() can hang until the first frame (or reject under autoplay policies); frames still flow for MSTP.
    await Promise.race([video.play().catch(() => {}), new Promise((r) => setTimeout(r, 3000))]);
  }

  // ---- power: page visibility, idle auto-stop, pause state ----
  private listenPower(): void {
    if (this.unlisten || typeof document === 'undefined') return;
    const onVis = () => this.setHidden(document.visibilityState === 'hidden');
    const onHide = () => this.setHidden(true);
    const onShow = () => this.setHidden(document.visibilityState === 'hidden');
    const onInput = () => {
      this.lastInteraction = performance.now();
      if (this.suspended === 'idle-timeout' && !this.userPaused) void this.restore();
    };
    document.addEventListener('visibilitychange', onVis);
    globalThis.addEventListener?.('pagehide', onHide);
    globalThis.addEventListener?.('pageshow', onShow);
    const inputs = ['pointerdown', 'keydown', 'touchstart'] as const;
    for (const ev of inputs) document.addEventListener(ev, onInput, { passive: true });
    this.lastInteraction = performance.now();
    this.unlisten = () => {
      document.removeEventListener('visibilitychange', onVis);
      globalThis.removeEventListener?.('pagehide', onHide);
      globalThis.removeEventListener?.('pageshow', onShow);
      for (const ev of inputs) document.removeEventListener(ev, onInput);
    };
    if (document.visibilityState === 'hidden') this.setHidden(true);
  }

  private setHidden(h: boolean): void {
    if (h === this.hidden) return;
    this.hidden = h;
    if (this.hiddenTimer) { clearTimeout(this.hiddenTimer); this.hiddenTimer = null; }
    if (h) {
      this.applyPause();
      this.hiddenTimer = setTimeout(() => { this.hiddenTimer = null; if (this.hidden) this.suspend('hidden'); }, this.cfg.power?.hiddenGraceMs ?? 2000);
    } else {
      if (this.suspended === 'hidden') void this.restore();
      this.applyPause();
    }
  }

  /** Processing pauses while the app paused it or the page is hidden. */
  private applyPause(): void {
    const want = this.userPaused || this.hidden;
    if (want !== this.pausedNow) {
      this.pausedNow = want;
      if (want) { this.source?.pause(); this.post({ type: 'pause' }); } else { this.source?.resume(); this.post({ type: 'resume' }); }
    }
    this.emitPower();
  }

  private emitPower(): void {
    const reason: PowerReason | null = this.suspended ?? (this.userPaused ? 'user' : this.hidden ? 'hidden' : null);
    this.emit('power', { state: this.suspended ? 'suspended' : this.pausedNow ? 'paused' : 'running', reason });
  }

  /** Stop frames and the camera (an app-provided stream is only paused, never stopped). */
  private suspend(reason: PowerReason): void {
    if (this.suspended || this.destroyed || !this.video) return;
    this.suspended = reason;
    this.stopFrames();
    if (!this.attachOpts.stream) this.camera.stop();
    this.emitPower();
  }

  /** Reopen the camera and the frame path after suspend(). */
  private restore(): Promise<void> {
    if (!this.suspended || this.destroyed) return Promise.resolve();
    if (this.restoring) return this.restoring;
    this.restoring = (async () => {
      try {
        if (!this.attachOpts.stream) {
          await this.startCamera(this.attachOpts.deviceId);
          await this.playVideo();
        }
        this.suspended = null;
        this.lastInteraction = performance.now();
        this.paths = selectFramePaths(currentFramePathEnv(this.workerCaps), this.attachOpts.frameSource);
        await this.startPaths(0, this.attachGen);
      } catch (e) {
        this.emit('error', e instanceof ScanError ? e : new ScanError('camera-in-use', String(e), true));
      } finally {
        this.restoring = null;
        this.emitPower();
      }
    })();
    return this.restoring;
  }

  /** Tries this.paths from index `from` until one starts. 'bitmap' (last) always starts. */
  private async startPaths(from: number, gen: number): Promise<void> {
    for (let i = from; i < this.paths.length; i++) {
      if (gen !== this.attachGen || this.destroyed) return;
      const p = this.paths[i]!;
      if (await this.startPath(p, gen)) {
        this.pathIdx = i;
        this.framePath = p;
        this.info = { ...this.info, frameSource: p };
        if (this.pausedNow) this.source?.pause();
        return;
      }
      console.info('[web-scan-engine]', `frame path '${p}' unavailable, falling back`);
    }
  }

  private async startPath(p: FramePath, gen: number): Promise<boolean> {
    const track = this.camera.track;
    const video = this.video;
    if (!track || !video) return false;
    if (p === 'worker-mstp') {
      if (!this.worker) return false;
      // Transfer a clone: the original keeps feeding the <video> preview and camera controls.
      const clone = track.clone();
      const okP = new Promise<{ ok: boolean; err?: string }>((resolve) => {
        const t = setTimeout(() => resolve({ ok: false, err: 'no frame within 2.5 s' }), 2500);
        this.trackWait = (ok, err) => { clearTimeout(t); resolve(err === undefined ? { ok } : { ok, err }); };
      });
      try {
        this.worker.postMessage({ type: 'track', track: clone, timeOrigin: performance.timeOrigin } satisfies MainToWorker, [clone as unknown as Transferable]);
      } catch {
        this.trackWait = null;
        clone.stop(); // DataCloneError: tracks are not transferable here (Chrome)
        return false;
      }
      const r = await okP;
      this.trackWait = null;
      if (!r.ok || gen !== this.attachGen) {
        this.post({ type: 'trackStop' });
        return false;
      }
      return true;
    }
    const src = new FrameSource({
      track, video, mode: p,
      targetSize: (w, h) => processingSize(w, h, this.cfg.resolution ?? 720),
      send: (f) => {
        if (!this.worker) throw new Error('no worker');
        this.frameTs.set(f.id, f.ts);
        if (this.frameTs.size > 32) this.frameTs.delete(this.frameTs.keys().next().value as number);
        // w/h = source (video) size: the worker maps results back from the processing size.
        const vw = video.videoWidth || f.w, vh = video.videoHeight || f.h;
        const isBmp = !(typeof VideoFrame !== 'undefined' && f.frame instanceof VideoFrame);
        this.post({ type: 'frame', id: f.id, ts: f.ts, w: isBmp ? vw : f.w, h: isBmp ? vh : f.h, frame: f.frame, acquireMs: f.acquireMs, path: f.path }, [f.frame as Transferable]);
      },
      onAcquireError: (e) => {
        // VideoFrame(video) unsupported for this source: move to the next path (bitmap errors are transient).
        if (p === 'videoframe' && this.source === src && !this.switching) {
          console.info('[web-scan-engine]', 'VideoFrame(video) failed, falling back', e);
          this.switching = true;
          src.stop();
          this.source = null;
          void this.startPaths(this.pathIdx + 1, this.attachGen).finally(() => { this.switching = false; });
        }
      },
    });
    this.source = src;
    src.start();
    return true;
  }

  private emitTorch(): void {
    this.emit('torch', { on: this.torchOn, supported: this.camera.torchSupported, suggested: this.torchSuggested });
  }

  /** ~2 Hz camera control loop (docs/03 low-light loop + focus kick). */
  private async controlTick(): Promise<void> {
    const lt = this.lastTel;
    const now = performance.now();
    const autoStop = this.cfg.power?.autoStopMs ?? 0;
    if (autoStop > 0 && !this.suspended && now - this.lastInteraction > autoStop) {
      this.suspend('idle-timeout');
      return;
    }
    if (this.suspended) return;
    if (!lt || now - lt.at > 1500 || !this.lowLight) return;
    // Camera delivery rate = processed frames (last 1 s) + frames dropped since the last tick.
    const dropped = this.droppedTotal() + (this.source?.throttled ?? 0) + this.workerThrottled;
    const dt = now - this.lastTickAt;
    const dropRate = this.lastTickAt > 0 && dt > 0 ? Math.max(0, dropped - this.lastTickDropped) * 1000 / dt : 0;
    this.lastTickAt = now;
    this.lastTickDropped = dropped;
    const cameraFps = lt.t.fps > 0 ? lt.t.fps + dropRate : undefined;
    const llIn: { meanLuma: number; saturatedRatio: number; noiseSigma?: number; cameraFps?: number } = {
      meanLuma: lt.t.meanLuma, saturatedRatio: lt.t.saturatedRatio, noiseSigma: lt.t.noiseSigma,
    };
    if (cameraFps !== undefined) llIn.cameraFps = cameraFps;
    for (const a of this.lowLight.update(llIn, now)) {
      if (a.type === 'exposure') await this.camera.setExposureCompensation(a.value);
      else if (a.type === 'torch') {
        if (await this.camera.setTorch(a.on)) { this.torchOn = a.on; this.emitTorch(); }
      } else {
        this.torchSuggested = a.show;
        this.emitTorch();
      }
    }
    const cc = lt.t.candidateCenter;
    const fw = lt.t.frameWidth ?? 0, fh = lt.t.frameHeight ?? 0;
    const cand = cc && fw && fh ? framePointToVideoNorm(cc, fw, fh, this.video?.videoWidth ?? 0, this.video?.videoHeight ?? 0) : null;
    const kick = this.kicker.update({ candidate: cand, sharpness: lt.t.sharpness }, now);
    if (kick) await this.camera.focusKick(kick);
  }

  pause(): void {
    this.userPaused = true;
    this.applyPause();
  }
  /** Also reopens the camera after a suspend (page hidden, idle auto-stop). */
  resume(): void {
    this.userPaused = false;
    this.lastInteraction = performance.now();
    if (this.suspended && !this.hidden) void this.restore();
    this.applyPause();
  }

  setConfig(partial: Partial<ScannerConfig>): void {
    const next = { ...this.cfg, ...partial };
    validateConfig(next);
    this.cfg = next;
    if (partial.duplicateCooldownMs !== undefined) this.dup.cooldownMs = partial.duplicateCooldownMs;
    if (partial.beep !== undefined) { this.beeper.on = partial.beep; this.beeper.unlock(); }
    if (partial.vibrate !== undefined) this.beeper.vibrate = partial.vibrate;
    if (partial.torch && this.lowLight) this.lowLight.setTorchMode(partial.torch);
    const e = resolveEngineConfig(next, this.info.tier);
    this.engineCfg = e;
    const cfgPartial: Partial<EngineConfig> = { symbologies: e.symbologies, roi: e.roi, minLength: e.minLength, duplicateCooldownMs: e.duplicateCooldownMs, debug: e.debug };
    if (partial.power) cfgPartial.rate = e.rate!;
    if (partial.tier && partial.tier !== 'auto') {
      cfgPartial.tier = partial.tier;
      cfgPartial.budgetMs = 0;
      cfgPartial.maxCascadeLevel = -2;
      this.info = { ...this.info, tier: partial.tier };
    }
    this.post({ type: 'config', config: cfgPartial });
  }

  setRegionOfInterest(rect: Rect | null): void {
    if (rect) validateConfig({ ...this.cfg, regionOfInterest: rect });
    this.cfg = { ...this.cfg, ...(rect ? { regionOfInterest: rect } : {}) };
    if (!rect) delete this.cfg.regionOfInterest;
    this.post({ type: 'roi', rect });
    if (rect) void this.camera.setPointOfInterest({ x: rect.x + rect.width / 2, y: rect.y + rect.height / 2 });
  }

  async setTorch(on: boolean): Promise<boolean> {
    const ok = await this.camera.setTorch(on);
    if (ok) {
      this.torchOn = on;
      this.lowLight?.notifyTorch(on, performance.now());
      this.torchSuggested = false;
      this.emitTorch();
    }
    return ok;
  }

  async decodeImage(img: ImageBitmap | ImageData | Blob): Promise<ScanResult[]> {
    if (!this.worker) throw new ScanError('worker-crashed', 'no worker');
    const reqId = this.nextReq++;
    let msg: MainToWorker;
    let transfer: Transferable[] = [];
    if (typeof Blob !== 'undefined' && img instanceof Blob) {
      const bmp = await createImageBitmap(img);
      msg = { type: 'decodeImage', reqId, bitmap: bmp };
      transfer = [bmp];
    } else if (typeof ImageData !== 'undefined' && img instanceof ImageData) {
      const copy = new Uint8ClampedArray(img.data);
      msg = { type: 'decodeImage', reqId, bitmap: { rgba: copy.buffer, width: img.width, height: img.height } };
      transfer = [copy.buffer];
    } else {
      msg = { type: 'decodeImage', reqId, bitmap: img as ImageBitmap };
      transfer = [img as ImageBitmap];
    }
    const p = new Promise<ScanResult[]>((resolve, reject) => {
      this.imageReqs.set(reqId, (rs, err) => (err ? reject(new Error(err)) : resolve(rs.map((r) => toScanResult(r, performance.now())))));
    });
    this.post(msg, transfer);
    return p;
  }

  private detachSource(): void {
    this.stopFrames();
    if (this.loopTimer) clearInterval(this.loopTimer);
    this.loopTimer = null;
  }

  /** Stop the frame path (source or worker track), keep the control loop. */
  private stopFrames(): void {
    this.attachGen++;
    this.source?.stop();
    this.source = null;
    this.trackWait?.(false, 'detached');
    if (this.framePath === 'worker-mstp') this.post({ type: 'trackStop' });
    this.framePath = null;
  }

  async destroy(): Promise<void> {
    if (this.destroyed) return;
    this.destroyed = true;
    this.detachSource();
    this.unlisten?.();
    this.unlisten = null;
    this.beeper.close();
    if (this.hiddenTimer) clearTimeout(this.hiddenTimer);
    this.camera.stop();
    if (this.video) {
      this.video.srcObject = null;
      if (this.ownsVideo) this.video.remove();
    }
    const w = this.worker;
    if (w) {
      await new Promise<void>((resolve) => {
        const t = setTimeout(resolve, 500);
        w.addEventListener('message', (e: MessageEvent) => {
          if ((e.data as { type?: string })?.type === 'destroyed') { clearTimeout(t); resolve(); }
        });
        try { w.postMessage({ type: 'destroy' }); } catch { resolve(); }
      });
      w.terminate();
    }
    this.worker = null;
    this.listeners.clear();
  }
}

export async function createScanner(config: ScannerConfig): Promise<Scanner> {
  validateConfig(config);
  const caps = await detectCapabilities();
  const { variant, reason } = chooseVariant(caps, globalThis.navigator?.hardwareConcurrency, config.variant ?? 'auto');
  const base = withSlash(config.wasmBaseUrl ? new URL(config.wasmBaseUrl, globalThis.location?.href).href : defaultBaseUrl());
  const s = new ScannerImpl(config, caps, variant, reason, base);
  await s.boot();
  return s;
}
