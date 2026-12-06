// P1.4 worker protocol (docs/08 "Worker protocol").
import type { EngineTelemetryExtras } from './backend.js';
import type { BackendKind, DebugOptions, Rect, ScanErrorCode, StageName, Tier, V1Symbology, Variant } from './types.js';

export const PROTOCOL_VERSION = 1;

/** Engine-facing config: what the worker needs, resolved from ScannerConfig on the main thread. */
export interface EngineConfig {
  symbologies: V1Symbology[];
  tier: Tier;
  budgetMs: number;
  maxCascadeLevel: number;
  roi: Rect | null;
  minLength: Partial<Record<V1Symbology, number>>;
  duplicateCooldownMs: number;
  debug: DebugOptions;
}

/** A result as produced by a backend (frame-pixel quad, no frame metadata yet). */
export interface RawResult {
  symbology: V1Symbology;
  text: string;
  bytes: Uint8Array;
  /** x0,y0,x1,y1,x2,y2,x3,y3: TL, TR, BR, BL in frame pixels. */
  quad: number[];
  confidence: number;
  trackId: number;
  /** SE ABI 2: cascade level (docs/04 §7) of the step that decoded it. */
  level?: number;
  /** SE ABI 2: 'frame' | 'crop' | 'fusion' | 'denoise' | 'zxing-roi' | 'zxing-full'. */
  source?: string;
  /** SE engine: se_result.flags decoded (see decodeResultFlags). */
  inverted?: boolean;
  mirrored?: boolean;
  gs1?: boolean;
}

export interface WireResult extends RawResult {
  frameId: number;
  timestamp: number;
}

export interface WorkerTelemetry {
  backend: BackendKind;
  tier: Tier;
  variant: string;
  frameId: number;
  frameWidth: number;
  frameHeight: number;
  ingestPath: string;
  stageMs: Record<StageName, number>;
  meanLuma: number;
  noiseSigma: number;
  saturatedRatio: number;
  sharpness: number;
  candidates?: number;
  candidateCenter?: { x: number; y: number } | null;
  /** SE engine ABI 2+ extras. */
  engine?: EngineTelemetryExtras;
  /** Frames processed by the worker since init. */
  processed: number;
}

// ---- main → worker ----
export interface InitMsg {
  type: 'init';
  protocol: number;
  backend: BackendKind;
  variant: Variant;
  /** Absolute base URL of engine-*.js / .wasm (trailing slash). */
  wasmUrl: string;
  config: EngineConfig;
  /** 'auto' = run the tier micro-benchmark in the worker. */
  tier: 'auto' | Tier;
}
export type FramePayload = VideoFrame | ImageBitmap | ArrayBuffer;
export interface FrameMsg {
  type: 'frame';
  id: number;
  ts: number;
  w: number;
  h: number;
  /** ArrayBuffer = raw Y8, w*h bytes, stride w. */
  frame: FramePayload;
}
export interface ConfigMsg { type: 'config'; config: Partial<EngineConfig> }
export interface RoiMsg { type: 'roi'; rect: Rect | null }
export interface PauseMsg { type: 'pause' }
export interface ResumeMsg { type: 'resume' }
export interface DecodeImageMsg {
  type: 'decodeImage';
  reqId: number;
  /** ImageBitmap, or RGBA pixels {data,width,height}, or raw Y8. */
  bitmap: ImageBitmap | { rgba: ArrayBuffer; width: number; height: number } | { y8: ArrayBuffer; width: number; height: number };
}
export interface DestroyMsg { type: 'destroy' }

export type MainToWorker = InitMsg | FrameMsg | ConfigMsg | RoiMsg | PauseMsg | ResumeMsg | DecodeImageMsg | DestroyMsg;

// ---- worker → main ----
export interface ReadyMsg {
  type: 'ready';
  version: string;
  variant: string;
  tier: Tier;
  benchMs: number;
  benchImpl: string;
  backend: BackendKind;
  /** The backend applies min length + duplicate cooldown itself (SE ABI 2+): main skips its DuplicateFilter. */
  engineConfirms?: boolean;
}
export interface ProcessedMsg {
  type: 'processed';
  id: number;
  /** Omitted when empty (docs/08). */
  results?: WireResult[];
  /** Throttled to 2 Hz unless debug.telemetryEveryFrame. */
  telemetry?: WorkerTelemetry;
  /** The frame was dropped in the worker (paused / not ready). */
  skipped?: boolean;
  /** debug.echoFrames: copy of the Y plane (transferred). */
  echo?: { y: ArrayBuffer; w: number; h: number; ts: number };
}
export interface ImageResultMsg { type: 'imageResult'; reqId: number; results: WireResult[]; error?: string }
export interface ErrorMsg { type: 'error'; code: ScanErrorCode; message: string; fatal: boolean }
export interface DestroyedMsg { type: 'destroyed' }

export type WorkerToMain = ReadyMsg | ProcessedMsg | ImageResultMsg | ErrorMsg | DestroyedMsg;

const MAIN_TYPES = new Set(['init', 'frame', 'config', 'roi', 'pause', 'resume', 'decodeImage', 'destroy']);
const WORKER_TYPES = new Set(['ready', 'processed', 'imageResult', 'error', 'destroyed']);

export function isMainToWorker(m: unknown): m is MainToWorker {
  return typeof m === 'object' && m !== null && MAIN_TYPES.has((m as { type?: unknown }).type as string);
}
export function isWorkerToMain(m: unknown): m is WorkerToMain {
  return typeof m === 'object' && m !== null && WORKER_TYPES.has((m as { type?: unknown }).type as string);
}

/** Transfer list for a frame message: VideoFrame, ImageBitmap and ArrayBuffer are all transferable. */
export function frameTransfer(frame: FramePayload): Transferable[] {
  return [frame as Transferable];
}

export function processedTransfer(msg: ProcessedMsg): Transferable[] {
  const t: Transferable[] = [];
  if (msg.echo) t.push(msg.echo.y);
  return t;
}

export function emptyStageMs(): Record<StageName, number> {
  return { ingest: 0, stats: 0, track: 0, localize: 0, decode: 0, total: 0 };
}

/** Telemetry throttle: returns true when telemetry should be attached to this processed message. */
export class TelemetryThrottle {
  private last = -Infinity;
  constructor(private intervalMs = 500) {}
  shouldSend(now: number, everyFrame = false): boolean {
    if (everyFrame || now - this.last >= this.intervalMs) {
      this.last = now;
      return true;
    }
    return false;
  }
}
