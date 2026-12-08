// Processing-rate scheduler (docs/03 "Power"). Pure: the worker feeds it frame starts and what the engine
// saw, and asks when the next frame may start. Two rates:
// - active: up to maxFps (default 20 on phones, 30 on desktops) while a candidate, track or read was seen
//   in the last idleAfterMs;
// - idle: idleFps (default 8) once nothing has been seen for idleAfterMs. The first frame that shows a
//   candidate wakes it back to the active rate at once.
// A rate of 0 means uncapped (the next frame starts as soon as the previous one ends).

export type DutyState = 'active' | 'idle';

export interface SchedulerOptions {
  /** Cap while active. 0 = uncapped. */
  maxFps: number;
  /** Rate while idle. 0 = no idle duty cycling (stay at maxFps). */
  idleFps: number;
  /** No candidate / track / result for this long → idle. */
  idleAfterMs: number;
}

export const DEFAULT_IDLE_FPS = 8;
export const DEFAULT_IDLE_AFTER_MS = 1000;

/** Default processing cap: 20 fps on phones and tablets, 30 elsewhere. */
export function defaultMaxFps(nav: { userAgent?: string; maxTouchPoints?: number } | undefined = globalThis.navigator): number {
  const ua = nav?.userAgent ?? '';
  const mobile = /Mobi|Android|iPhone|iPad|iPod/i.test(ua) || (/Macintosh/.test(ua) && (nav?.maxTouchPoints ?? 0) > 1); // iPadOS
  return mobile ? 20 : 30;
}

export class ProcessScheduler {
  private lastStart = -Infinity;
  private lastActivity: number;
  opts: SchedulerOptions;

  /** Starts active, so the first second after attach runs at full rate. */
  constructor(opts: SchedulerOptions, now = 0) {
    this.opts = { ...opts };
    this.lastActivity = now;
  }

  setOptions(o: Partial<SchedulerOptions>): void { this.opts = { ...this.opts, ...o }; }

  state(now: number): DutyState {
    if (this.opts.idleFps <= 0) return 'active';
    return now - this.lastActivity >= this.opts.idleAfterMs ? 'idle' : 'active';
  }

  /** Current target rate (0 = uncapped). */
  rate(now: number): number {
    const s = this.state(now);
    if (s === 'idle') return this.opts.maxFps > 0 ? Math.min(this.opts.idleFps, this.opts.maxFps) : this.opts.idleFps;
    return this.opts.maxFps;
  }

  /** A frame starts processing now. */
  onStart(now: number): void { this.lastStart = now; }

  /** The engine finished a frame: any candidate, live track or result counts as activity. */
  onResult(now: number, seen: { candidates?: number; tracks?: number; results?: number }): void {
    if ((seen.candidates ?? 0) > 0 || (seen.tracks ?? 0) > 0 || (seen.results ?? 0) > 0) this.lastActivity = now;
  }

  /** Force the active rate (e.g. after resume or a config change). */
  wake(now: number): void { this.lastActivity = now; }

  /** Earliest time the next frame may start (start-to-start spacing). <= now means "go". */
  nextStartAt(now: number): number {
    const r = this.rate(now);
    if (r <= 0) return now;
    return Math.max(now, this.lastStart + 1000 / r);
  }

  /** Milliseconds to wait from `now` before the next frame (0 = go now). */
  holdMs(now: number): number { return Math.max(0, this.nextStartAt(now) - now); }
}
