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
  // ---- additions beyond docs/08 (harness / integration) ----
  /** Decoder backend in the worker. Default 'se'. 'zxing' needs a worker built with zxing-wasm (see demo/). */
  backend?: BackendKind;
  /** URL of the worker script. Default: ./worker.js next to this module. */
  workerUrl?: string | URL;
  /** Custom worker factory (wins over workerUrl). Used by demo/ and bench/ to register comparator backends. */
  createWorker?: () => Worker;
  debug?: DebugOptions;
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
}

export type ScanErrorCode =
  | 'camera-denied' | 'camera-not-found' | 'camera-in-use'
  | 'wasm-load-failed' | 'unsupported-browser' | 'worker-crashed'
  | 'invalid-config';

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
