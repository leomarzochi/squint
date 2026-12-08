// Frame path selection (docs/03 "Frame ingest"). Pure functions, unit-tested in test/frame-path.test.ts.
import type { WorkerCaps } from './protocol.js';
import { TIER_PROFILES } from './tier.js';
import type { FramePath, Tier } from './types.js';

/** What the main thread and the worker expose. Track transfer is only known by trying it (DataCloneError). */
export interface FramePathEnv {
  /** MediaStreamTrackProcessor on the main thread (Chrome). */
  mainMstp: boolean;
  /** VideoFrame constructor on the main thread. */
  mainVideoFrame: boolean;
  /** createImageBitmap on the main thread. */
  createImageBitmap: boolean;
  /** Worker globals, from the ready message (undefined = old worker: assume none). */
  worker?: WorkerCaps | undefined;
}

/**
 * Best-first order used by 'auto'. 'bitmap' is always last and always present. 'webgl' is not in it: the
 * WebGL luma readback measured slower than the resized-bitmap path in WebKit and Chromium (status/S.md),
 * so it runs only when forced (attach({ frameSource: 'webgl' })).
 */
export const FRAME_PATH_ORDER: readonly FramePath[] = ['worker-mstp', 'mstp', 'videoframe', 'bitmap'];

export function pathSupported(p: FramePath, env: FramePathEnv): boolean {
  const w = env.worker;
  switch (p) {
    case 'worker-mstp': return !!w?.mstp && !!w.videoFrame;
    case 'mstp': return env.mainMstp;
    case 'videoframe': return env.mainVideoFrame && !!w?.videoFrame;
    case 'webgl': return env.createImageBitmap && !!w?.webgl2;
    case 'bitmap': return true;
  }
}

/**
 * Candidate paths, best first. A forced path comes first (if supported), followed by the normal order so a
 * failure (track not transferable, no frames) still falls back.
 * - WebKit (Safari 18+ / iOS Chrome): worker-mstp, videoframe, bitmap.
 * - Chrome: mstp, videoframe, bitmap (if a worker exposes MSTP, worker-mstp is tried first; Chrome's tracks
 *   are not transferable, so the transfer throws and is skipped).
 * - Firefox 130+: videoframe, bitmap.
 */
export function selectFramePaths(env: FramePathEnv, forced?: FramePath | 'rvfc' | 'auto'): FramePath[] {
  const f: FramePath | undefined = forced === 'rvfc' ? 'bitmap' : forced === 'auto' ? undefined : forced;
  const order = FRAME_PATH_ORDER.filter((p) => pathSupported(p, env));
  if (f === 'webgl' && pathSupported(f, env)) return ['webgl', ...order];
  if (f && pathSupported(f, env)) return [f, ...order.filter((p) => p !== f)];
  return order;
}

export function currentFramePathEnv(worker?: WorkerCaps): FramePathEnv {
  const g = globalThis as Record<string, unknown>;
  return {
    mainMstp: typeof g.MediaStreamTrackProcessor === 'function',
    mainVideoFrame: typeof g.VideoFrame === 'function',
    createImageBitmap: typeof g.createImageBitmap === 'function',
    worker,
  };
}

/** Worker side: what this global exposes. */
export function detectWorkerCaps(): WorkerCaps {
  const g = globalThis as Record<string, unknown>;
  let webgl2 = false;
  try {
    const C = g.OffscreenCanvas as (new (w: number, h: number) => OffscreenCanvas) | undefined;
    webgl2 = !!C && !!new C(1, 1).getContext('webgl2');
  } catch { /* no GL */ }
  return { mstp: typeof g.MediaStreamTrackProcessor === 'function', videoFrame: typeof g.VideoFrame === 'function', webgl2 };
}

/**
 * Processing size for a w x h frame: fit inside the box in the frame's own orientation, never upscale, even
 * dimensions. `box` is a tier (its TIER_PROFILES size) or a short side in pixels (720 → 1280x720,
 * 1080 → 1920x1080). The engine's buffers hold up to 1920x1920.
 */
export function processingSize(w: number, h: number, box: Tier | number): { w: number; h: number } {
  let boxL: number, boxS: number;
  if (typeof box === 'number') {
    boxS = box;
    boxL = Math.round((box * 16) / 9);
  } else {
    const p = TIER_PROFILES[box];
    boxL = Math.max(p.width, p.height);
    boxS = Math.min(p.width, p.height);
  }
  const s = Math.min(1, boxL / Math.max(w, h), boxS / Math.min(w, h));
  return { w: Math.max(2, Math.round((w * s) / 2) * 2), h: Math.max(2, Math.round((h * s) / 2) * 2) };
}
