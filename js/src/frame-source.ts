// P1.3 FrameSource (docs/03 "Frame ingest", "Frame pool and backpressure").
// Main thread: acquire frames, keep at most ONE in flight to the worker, drop (and close) the rest.
// Invariant: every VideoFrame read or created here is either transferred or closed exactly once.
// Pacing: the newest frame seen while the worker was busy is sent the moment the worker answers (MSTP keeps
// it as `pending`; the rVFC paths re-acquire the video's current frame), so the worker never idles waiting
// for the next camera frame when a newer one already exists.
// The 'worker-mstp' path has no main-thread source: the scanner hands the track to the worker instead.
import type { FramePath } from './types.js';

/** 'rvfc' = 'bitmap' (kept for compatibility). */
export type FrameSourceMode = FramePath | 'rvfc';
type MainMode = 'mstp' | 'videoframe' | 'webgl' | 'bitmap';

export interface OutgoingFrame {
  id: number;
  /** performance.now() at arrival on the main thread. */
  ts: number;
  w: number;
  h: number;
  frame: VideoFrame | ImageBitmap;
  /** Main-thread ms spent acquiring the frame (VideoFrame construction, createImageBitmap). */
  acquireMs: number;
  path: FramePath;
}

export interface FrameSourceOptions {
  track: MediaStreamTrack;
  video?: HTMLVideoElement;
  mode: FrameSourceMode;
  /** Must transfer `frame` (postMessage with transfer list). Throwing = not sent; the source closes it. */
  send(f: OutgoingFrame): void;
  /** 'bitmap' path: the size to resize to (processing size). Default: the video size. */
  targetSize?(w: number, h: number): { w: number; h: number };
  /** If the worker does not answer within this time, clear in-flight (lost message guard). Default 2000 ms. */
  inFlightTimeoutMs?: number;
  /** A frame acquisition failed (e.g. VideoFrame from this video unsupported): the scanner falls back. */
  onAcquireError?(e: unknown): void;
  now?: () => number;
}

interface ReaderLike { read(): Promise<{ done: boolean; value?: VideoFrame }>; cancel(): Promise<void>; releaseLock(): void }
interface MstpCtor { new (init: { track: MediaStreamTrack; maxBufferSize?: number }): { readable: { getReader(): ReaderLike } } }
interface RvfcMeta { presentedFrames?: number; mediaTime?: number; width?: number; height?: number }
type RvfcVideo = HTMLVideoElement & {
  requestVideoFrameCallback?(cb: (now: number, meta: RvfcMeta) => void): number;
  cancelVideoFrameCallback?(h: number): void;
};

export class FrameSource {
  readonly mode: MainMode;
  delivered = 0;
  dropped = 0;
  /** Frames skipped by the worker's rate cap / idle duty cycle (holdMs), not by congestion. */
  throttled = 0;
  /** Sum of main-thread acquisition ms over delivered frames (telemetry takes deltas). */
  acquireMsTotal = 0;
  private inFlight: { id: number; since: number } | null = null;
  /** MSTP: newest frame read while busy; sent as soon as the worker answers. */
  private pending: VideoFrame | null = null;
  /** rVFC paths: a frame was skipped while busy, so the video holds a newer frame than the last one sent. */
  private missed: 'dropped' | 'throttled' | false = false;
  /** Rate cap: no frame goes out before this time (worker's holdMs). */
  private blockedUntil = 0;
  private holdTimer: ReturnType<typeof setTimeout> | null = null;
  private nextId = 1;
  private running = false;
  private paused = false;
  private reader: ReaderLike | null = null;
  private rvfcHandle = 0;
  private rafHandle = 0;
  private lastPresented = -1;
  private readonly now: () => number;

  constructor(private readonly o: FrameSourceOptions) {
    if (o.mode === 'worker-mstp') throw new Error("'worker-mstp' has no main-thread FrameSource");
    this.mode = o.mode === 'rvfc' ? 'bitmap' : o.mode;
    this.now = o.now ?? (() => performance.now());
  }

  static supportsMstp(): boolean {
    return typeof (globalThis as { MediaStreamTrackProcessor?: unknown }).MediaStreamTrackProcessor === 'function';
  }

  get busy(): boolean { return this.inFlight !== null; }

  start(): void {
    if (this.running) return;
    this.running = true;
    if (this.mode === 'mstp') void this.mstpLoop();
    else this.scheduleRvfc();
  }

  pause(): void {
    this.paused = true;
    if (this.pending) { this.pending.close(); this.pending = null; }
  }
  resume(): void { this.paused = false; }

  /**
   * The worker answered for frame `id` (processed or skipped). With holdMs = 0 the newest waiting frame goes
   * out right away; otherwise (rate cap / idle duty cycle) it goes out when the hold expires.
   */
  onProcessed(id: number, holdMs = 0): void {
    if (!this.inFlight || this.inFlight.id !== id) return;
    this.inFlight = null;
    if (holdMs > 0) {
      this.blockedUntil = this.now() + holdMs;
      if (this.holdTimer) clearTimeout(this.holdTimer);
      this.holdTimer = setTimeout(() => { this.holdTimer = null; this.flush(); }, holdMs);
      return;
    }
    this.blockedUntil = 0;
    this.flush();
  }

  /** Send the newest frame that is waiting, if any and if allowed. */
  private flush(): void {
    if (!this.running || this.paused || !this.canSend()) return;
    const p = this.pending;
    if (p) {
      this.pending = null;
      this.sendVideoFrame(p, 0, this.now());
    } else if (this.missed && this.mode !== 'mstp') {
      // The skipped frame is the one we send now: it was not lost after all.
      if (this.missed === 'dropped') this.dropped = Math.max(0, this.dropped - 1);
      else this.throttled = Math.max(0, this.throttled - 1);
      this.missed = false;
      this.acquire();
    }
  }

  /** Worker restarted: forget the in-flight frame (it died with the worker). */
  reset(): void { this.inFlight = null; }

  stop(): void {
    this.running = false;
    if (this.holdTimer) { clearTimeout(this.holdTimer); this.holdTimer = null; }
    if (this.pending) { this.pending.close(); this.pending = null; }
    const r = this.reader;
    this.reader = null;
    if (r) {
      r.cancel().catch(() => {});
      try { r.releaseLock(); } catch { /* pending read */ }
    }
    const v = this.o.video as RvfcVideo | undefined;
    if (this.rvfcHandle && v?.cancelVideoFrameCallback) v.cancelVideoFrameCallback(this.rvfcHandle);
    if (this.rafHandle) cancelAnimationFrame(this.rafHandle);
    this.rvfcHandle = 0;
    this.rafHandle = 0;
  }

  /** Can a new frame go out now? Also expires a stuck in-flight frame. */
  private canSend(): boolean {
    if (!this.inFlight) return this.now() >= this.blockedUntil;
    if (this.now() - this.inFlight.since > (this.o.inFlightTimeoutMs ?? 2000)) {
      this.inFlight = null;
      return true;
    }
    return false;
  }

  /** Returns true if the frame was handed to send() (ownership transferred). */
  private dispatch(frame: VideoFrame | ImageBitmap, w: number, h: number, ts: number, acquireMs: number): boolean {
    const id = this.nextId++;
    this.inFlight = { id, since: this.now() };
    try {
      this.o.send({ id, ts, w, h, frame, acquireMs, path: this.mode });
      this.delivered++;
      this.acquireMsTotal += acquireMs;
      return true;
    } catch {
      this.inFlight = null;
      return false;
    }
  }

  private async mstpLoop(): Promise<void> {
    const Ctor = (globalThis as { MediaStreamTrackProcessor?: MstpCtor }).MediaStreamTrackProcessor;
    if (!Ctor) throw new Error('MediaStreamTrackProcessor unavailable');
    const proc = new Ctor({ track: this.o.track, maxBufferSize: 1 });
    const reader = proc.readable.getReader();
    this.reader = reader;
    while (this.running) {
      let r: { done: boolean; value?: VideoFrame };
      try { r = await reader.read(); } catch { break; }
      const f = r.value;
      if (r.done || !f) break;
      if (!this.running) { f.close(); break; }
      if (this.paused) { f.close(); continue; }
      if (!this.canSend()) {
        // Keep only the newest frame; it goes out the moment the worker answers (or the hold expires).
        if (this.pending) {
          this.pending.close();
          if (this.inFlight) this.dropped++; else this.throttled++;
        }
        this.pending = f;
        continue;
      }
      if (this.pending) { this.pending.close(); this.pending = null; this.dropped++; } // stale (in-flight expired)
      this.sendVideoFrame(f, 0, this.now());
    }
    if (this.reader === reader) {
      this.reader = null;
      try { reader.releaseLock(); } catch { /* ignore */ }
    }
  }

  private sendVideoFrame(f: VideoFrame, acquireMs: number, ts: number): void {
    const vr = f.visibleRect;
    if (!this.dispatch(f, vr?.width ?? f.displayWidth, vr?.height ?? f.displayHeight, ts, acquireMs)) f.close();
  }

  private scheduleRvfc(): void {
    if (!this.running) return;
    const v = this.o.video as RvfcVideo | undefined;
    if (!v) throw new Error('rvfc mode needs a video element');
    if (v.requestVideoFrameCallback) {
      this.rvfcHandle = v.requestVideoFrameCallback((_now, meta) => this.onVideoFrame(meta));
    } else {
      // No rVFC: poll on rAF and use currentTime changes as new-frame signal.
      let lastT = -1;
      const tick = () => {
        if (!this.running) return;
        if (v.currentTime !== lastT) {
          lastT = v.currentTime;
          this.onVideoFrame({});
          return;
        }
        this.rafHandle = requestAnimationFrame(tick);
      };
      this.rafHandle = requestAnimationFrame(tick);
    }
  }

  private onVideoFrame(meta: RvfcMeta): void {
    const v = this.o.video!;
    if (meta.presentedFrames !== undefined) {
      if (this.lastPresented >= 0 && meta.presentedFrames > this.lastPresented + 1 && !this.paused) {
        this.dropped += meta.presentedFrames - this.lastPresented - 1; // frames we never saw
      }
      this.lastPresented = meta.presentedFrames;
    }
    if (this.paused || v.videoWidth === 0) return this.scheduleRvfc();
    if (!this.canSend()) {
      if (this.inFlight) { this.dropped++; this.missed = 'dropped'; } else { this.throttled++; this.missed = 'throttled'; }
      return this.scheduleRvfc();
    }
    this.missed = false;
    this.acquire();
    this.scheduleRvfc();
  }

  /** Grab the video's current frame on the configured path and send it (1 in flight). */
  private acquire(): void {
    const v = this.o.video!;
    const ts = this.now();
    if (this.mode === 'videoframe') {
      let f: VideoFrame;
      try {
        f = new VideoFrame(v, { timestamp: Math.round(ts * 1000) });
      } catch (e) {
        this.o.onAcquireError?.(e);
        return;
      }
      this.sendVideoFrame(f, this.now() - ts, ts);
      return;
    }
    const id = this.nextId; // reserve the slot before the async bitmap so a second callback sees busy
    this.inFlight = { id, since: ts };
    const vw = v.videoWidth, vh = v.videoHeight;
    // 'bitmap': resize on the GPU to the processing size so the worker never reads back full-res RGBA.
    // 'webgl': full size; the worker's luma shader downscales.
    const t = this.mode === 'bitmap' && this.o.targetSize ? this.o.targetSize(vw, vh) : { w: vw, h: vh };
    const p = t.w !== vw || t.h !== vh
      ? createImageBitmap(v, { resizeWidth: t.w, resizeHeight: t.h, resizeQuality: 'low' })
      : createImageBitmap(v);
    p.then((bmp) => {
      this.inFlight = null;
      if (!this.running) { bmp.close(); return; }
      if (!this.dispatch(bmp, bmp.width, bmp.height, ts, this.now() - ts)) bmp.close();
    }).catch((e: unknown) => {
      this.inFlight = null;
      this.o.onAcquireError?.(e);
    });
  }
}
