// Public types (docs/08-public-api.md). v1 scope (docs/00): only 'qr' and 'code128' are implemented.

/** Full symbology list from docs/08. Kept for forward compatibility; v1 accepts only V1_SYMBOLOGIES. */
export type Symbology =
  | 'qr' | 'microqr' | 'rmqr' | 'datamatrix' | 'aztec' | 'pdf417'
  | 'ean13' | 'ean8' | 'upca' | 'upce' | 'code128' | 'code39' | 'code93'
  | 'itf' | 'codabar' | 'gs1databar';

export type V1Symbology = 'qr' | 'code128';
export const V1_SYMBOLOGIES: readonly V1Symbology[] = ['qr', 'code128'];

export type Variant = 'simd-mt' | 'simd-st' | 'scalar-st';
export type Tier = 'low' | 'mid' | 'high';
/** Which decoder runs inside the worker. 'se' = our engine; the others are comparators. */
export type BackendKind = 'se' | 'zxing' | 'native';

export interface Point { x: number; y: number }
/** Normalized (0..1) rectangle. */
export interface Rect { x: number; y: number; width: number; height: number }

/** Debug / harness options. Not part of the stable API. */
export interface DebugOptions {
  /** Post telemetry with every processed frame instead of at 2 Hz (bench harness). */
  telemetryEveryFrame?: boolean;
  /** Send a copy of each processed Y plane back to the main thread ('echo' event; demo record mode). */
  echoFrames?: boolean;
  /** Skip decoding (record-only mode). */
  skipDecode?: boolean;
}

export interface ScannerConfig {
  symbologies: V1Symbology[];
  /** Where engine-*.js/.wasm live. Default: the directory of this module. */
  wasmBaseUrl?: string;
  variant?: 'auto' | Variant;
  tier?: 'auto' | Tier;
  torch?: 'off' | 'manual' | 'auto';
  /** Default 1500. 0 = continuous (every frame's result is emitted). */
  duplicateCooldownMs?: number;
  regionOfInterest?: Rect;
  minLength?: Partial<Record<V1Symbology, number>>;
  debugOverlay?: boolean;
  /** Play a short beep on each emitted result. Default false. The audio unlocks at attach() or setConfig({ beep: true }), so call those from a user gesture (iOS). */
  beep?: boolean;
  /** Vibrate 50 ms on each emitted result where navigator.vibrate exists (not iOS). Default false. */
  vibrate?: boolean;
  // ---- additions beyond docs/08 (harness / integration) ----
  /** Decoder backend in the worker. Default 'se'. 'zxing' needs a worker built with zxing-wasm (see demo/). */
  backend?: BackendKind;
  /** URL of the worker script. Default: ./worker.js next to this module. */
  workerUrl?: string | URL;
  /** Custom worker factory (wins over workerUrl). Used by demo/ and bench/ to register comparator backends. */
  createWorker?: () => Worker;
  debug?: DebugOptions;
  /** Battery / heat controls (docs/03 "Power"). */
  power?: PowerOptions;
  /**
   * Camera and processing resolution as the short side: 720 (default, 1280x720) or 1080 (1920x1080, more
   * pixels per module for small codes at roughly twice the engine cost).
   */
  resolution?: 720 | 1080;
}

export interface PowerOptions {
  /** Processing cap in frames per second while a code is in view. Default 20 on phones/tablets, 30 elsewhere; 0 = uncapped. */
  maxFps?: number;
  /** Rate when nothing (no candidate, track or read) was seen for idleAfterMs. Default 8; 0 = no idle duty cycling. */
  idleFps?: number;
  /** Default 1000 ms. */
  idleAfterMs?: number;
  /** Page hidden (visibilitychange / pagehide): processing pauses at once, the camera stops after this. Default 2000 ms. */
  hiddenGraceMs?: number;
  /** Stop the camera after this long without user interaction (pointer, key, touch). Default 0 = off. */
  autoStopMs?: number;
}

export type PowerReason = 'user' | 'hidden' | 'idle-timeout' | 'camera-lost';
export interface PowerState {
  /** running: processing; paused: camera on, no processing; suspended: camera stopped. */
  state: 'running' | 'paused' | 'suspended';
  reason: PowerReason | null;
}

export interface ScanResult {
  symbology: V1Symbology;
  text: string;
  bytes: Uint8Array;
  /** TL, TR, BR, BL in video pixel coordinates. */
  quad: [Point, Point, Point, Point];
  confidence: number;
  frameId: number;
  /** performance.now() on the main thread when the source frame arrived. */
  timestamp: number;
  trackId: number;
  /** SE engine (ABI 2+): docs/04 §7 cascade level of the decoding step. */
  level?: number;
  /** SE engine (ABI 2+): 'frame' | 'crop' | 'fusion' | 'denoise' | 'zxing-roi' | 'zxing-full'. */
  source?: string;
  /** SE engine: light-on-dark symbol. Set for inverted QR and, since engine ABI 2 rev. J, inverted Code 128. */
  inverted?: boolean;
  /** SE engine: mirrored symbol. */
  mirrored?: boolean;
  /** SE engine: GS1 payload. */
  gs1?: boolean;
}

/**
 * How camera frames reach the worker, best first (docs/03 "Frame ingest"):
 * - 'worker-mstp': the camera track is transferred to the worker, read there with MediaStreamTrackProcessor
 *   (Safari 18+, where MSTP exists only in workers); Y plane copied with VideoFrame.copyTo.
 * - 'mstp': MediaStreamTrackProcessor on the main thread, VideoFrames transferred (Chrome).
 * - 'videoframe': new VideoFrame(video) per rVFC callback, transferred, copyTo in the worker.
 * - 'webgl': createImageBitmap(video) transferred; the worker draws it into a luma render target with
 *   WebGL2 at the processing size and reads back 1 byte per pixel.
 * - 'bitmap': createImageBitmap(video) resized to the processing size; 2D canvas readback + RGBA→Y.
 */
export type FramePath = 'worker-mstp' | 'mstp' | 'videoframe' | 'webgl' | 'bitmap';

export type StageName = 'ingest' | 'stats' | 'track' | 'localize' | 'decode' | 'total';
export const STAGES: readonly StageName[] = ['ingest', 'stats', 'track', 'localize', 'decode', 'total'];

export interface Telemetry {
  fps: number;
  droppedFrames: number;
  tier: string;
  variant: string;
  stageMs: Record<StageName, number>;
  meanLuma: number;
  noiseSigma: number;
  saturatedRatio: number;
  sharpness: number;
  // ---- additions ----
  backend?: BackendKind;
  frameId?: number;
  frameWidth?: number;
  frameHeight?: number;
  /** Ingest path used for the frame: 'y-plane' | 'y-plane-scratch' | 'rgba' | 'canvas' | 'y8'. */
  ingestPath?: string;
  /** Number of candidates after localization + merge (engine-provided; undefined for comparators). */
  candidates?: number;
  /** Center of the best undecoded candidate in frame px, if any (drives the focus kick). */
  candidateCenter?: Point | null;
  /** SE engine (ABI 2+) extras: live tracks, cascade steps, adaptive steps, raw sharpness, SE_PIPE_* flags. */
  engine?: { abi: number; tracks: number; cascadeSteps: number; adaptiveSteps: number; sharpnessRaw: number; pipelineFlags: number };
  /** Active frame path (see FramePath). */
  framePath?: FramePath;
  /** Mean per-frame acquisition cost since the previous telemetry event: main thread and worker. */
  acquireMs?: { main: number; worker: number };
  /** Mean backend process() time since the previous telemetry event (the engine itself). */
  engineMs?: number;
  /** Mean frame arrival → processed answer on the main thread (acquire + queue + ingest + engine). */
  latencyMs?: number;
  /** Size the engine processed when it differs from frameWidth x frameHeight (downscaled or rotated frame). */
  processSize?: { w: number; h: number };
  /** Scheduler (docs/03 "Power"): 'active' = full rate (a candidate was seen recently), 'idle' = idleFps. */
  duty?: 'active' | 'idle';
  /** Current target processing rate (0 = uncapped). `fps` is the measured processed rate. */
  rateFps?: number;
  /** Frames skipped by the rate cap / idle duty cycle (not counted in droppedFrames). */
  throttledFrames?: number;
  /** Processing is paused (by the app or because the page is hidden). */
  paused?: boolean;
  /** Time from attach() to the first result, or null until there is one. */
  ttfrMs?: number | null;
}

export type ScanErrorCode =
  | 'camera-denied' | 'camera-not-found' | 'camera-in-use'
  | 'wasm-load-failed' | 'unsupported-browser' | 'worker-crashed'
  | 'invalid-config' | 'camera-lost';

export class ScanError extends Error {
  readonly code: ScanErrorCode;
  readonly recoverable: boolean;
  constructor(code: ScanErrorCode, message: string, recoverable = false, cause?: unknown) {
    super(message);
    this.name = 'ScanError';
    this.code = code;
    this.recoverable = recoverable;
    if (cause !== undefined) (this as { cause?: unknown }).cause = cause;
  }
}

export interface TorchState { on: boolean; supported: boolean; /** Low-light loop suggests the torch. */ suggested: boolean }

export interface EchoFrame { y: Uint8Array; width: number; height: number; timestamp: number; frameId: number }

export interface Capabilities {
  simd: boolean;
  threads: boolean;
  mstp: boolean;
  barcodeDetector: boolean;
}
