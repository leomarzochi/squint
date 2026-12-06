// P1.3 FrameSource (docs/03 "Frame ingest", "Frame pool and backpressure").
// Main thread: read frames, keep at most ONE in flight to the worker, drop (and close) the rest.
// Invariant: every VideoFrame read from the processor is either transferred or closed exactly once.

export type FrameSourceMode = 'mstp' | 'rvfc';

export interface OutgoingFrame {
  id: number;
  /** performance.now() at arrival on the main thread. */
  ts: number;
  w: number;
  h: number;
  frame: VideoFrame | ImageBitmap;
}

export interface FrameSourceOptions {
  track: MediaStreamTrack;
  video?: HTMLVideoElement;
  mode: FrameSourceMode;
  /** Must transfer `frame` (postMessage with transfer list). Throwing = not sent; the source closes it. */
  send(f: OutgoingFrame): void;
  /** If the worker does not answer within this time, clear in-flight (lost message guard). Default 2000 ms. */
  inFlightTimeoutMs?: number;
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
  readonly mode: FrameSourceMode;
  delivered = 0;
  dropped = 0;
  private inFlight: { id: number; since: number } | null = null;
  private nextId = 1;
  private running = false;
  private paused = false;
  private reader: ReaderLike | null = null;
  private rvfcHandle = 0;
  private rafHandle = 0;
  private lastPresented = -1;
  private readonly now: () => number;

  constructor(private readonly o: FrameSourceOptions) {
    this.mode = o.mode;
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

  pause(): void { this.paused = true; }
  resume(): void { this.paused = false; }

  /** The worker answered for frame `id` (processed or skipped). */
  onProcessed(id: number): void {
    if (this.inFlight && this.inFlight.id === id) this.inFlight = null;
  }
  /** Worker restarted: forget the in-flight frame (it died with the worker). */
  reset(): void { this.inFlight = null; }

  stop(): void {
    this.running = false;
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
    if (!this.inFlight) return true;
    if (this.now() - this.inFlight.since > (this.o.inFlightTimeoutMs ?? 2000)) {
      this.inFlight = null;
      return true;
    }
    return false;
  }

  /** Returns true if the frame was handed to send() (ownership transferred). */
  private dispatch(frame: VideoFrame | ImageBitmap, w: number, h: number, ts: number): boolean {
    const id = this.nextId++;
    this.inFlight = { id, since: this.now() };
    try {
      this.o.send({ id, ts, w, h, frame });
      this.delivered++;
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
        f.close();
        this.dropped++;
        continue;
      }
      const vr = f.visibleRect;
      const ok = this.dispatch(f, vr?.width ?? f.displayWidth, vr?.height ?? f.displayHeight, this.now());
      if (!ok) f.close();
    }
    if (this.reader === reader) {
      this.reader = null;
      try { reader.releaseLock(); } catch { /* ignore */ }
    }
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
      this.dropped++;
      return this.scheduleRvfc();
    }
    const ts = this.now();
    const id = this.nextId; // reserve slot before the async bitmap so a second callback sees busy
    this.inFlight = { id, since: ts };
    createImageBitmap(v)
      .then((bmp) => {
        this.inFlight = null;
        if (!this.running) { bmp.close(); return; }
        if (!this.dispatch(bmp, bmp.width, bmp.height, ts)) bmp.close();
      })
      .catch(() => { this.inFlight = null; })
      .finally(() => this.scheduleRvfc());
  }
}
