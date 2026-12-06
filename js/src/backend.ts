// EngineBackend: the decoder that runs inside the worker. Implementations:
//   SeWasmBackend   (backends/se-wasm.ts)  our engine via the C ABI (docs/08)
//   ZxingWasmBackend(backends/zxing.ts)    vanilla zxing-cpp via zxing-wasm (comparator, injected module)
//   NativeBackend   (backends/native.ts)   BarcodeDetector (comparator)
import type { EngineConfig, RawResult } from './protocol.js';
import type { BackendKind, StageName, Variant } from './types.js';

export interface BackendTelemetry {
  stageMs?: Partial<Record<StageName, number>>;
  meanLuma?: number;
  noiseSigma?: number;
  saturatedRatio?: number;
  sharpness?: number;
  candidates?: number;
  candidateCenter?: { x: number; y: number } | null;
  /** SE engine ABI 2+ extras (tracks, cascade steps, raw sharpness, SE_PIPE_* flags). */
  engine?: EngineTelemetryExtras;
}

export interface EngineTelemetryExtras {
  abi: number;
  tracks: number;
  cascadeSteps: number;
  adaptiveSteps: number;
  sharpnessRaw: number;
  pipelineFlags: number;
}

export interface BackendOutput {
  results: RawResult[];
  /** Backends that measure frame stats themselves fill this; otherwise the worker computes JS stats. */
  telemetry?: BackendTelemetry;
}

/** Writable Y8 frame: row r starts at y[r * stride]. */
export interface FrameBufferView {
  /** stride*h bytes. */
  y: Uint8Array;
  /** Row stride in bytes (>= w; the SE engine rounds w up to 16). */
  stride: number;
  /** Bytes that may be written starting at y[0] (>= stride*h). If >= the whole I420/NV12 frame at this
   * stride, the worker VideoFrame.copyTo()s all planes straight into it (zero intermediate copy). */
  capacity: Uint8Array;
}

export interface EngineBackend {
  readonly kind: BackendKind;
  readonly version: string;
  readonly variant: string;
  /** True when telemetry includes meanLuma/noiseSigma/saturatedRatio/sharpness. */
  readonly providesStats: boolean;
  /** For SE this is a view into HEAPU8 at se_frame_buffer(w,h): re-fetch it every frame. */
  frameBuffer(w: number, h: number): FrameBufferView;
  /** Optional engine-side RGBA→Y (se_rgba_buffer + se_ingest_rgba): tightly packed w*4 RGBA input. */
  rgbaInput?(w: number, h: number): Uint8Array | null;
  ingestRgba?(w: number, h: number): void;
  /** Process the frame currently in frameBuffer(w,h). */
  process(w: number, h: number, ts: number, budgetMs: number): BackendOutput | Promise<BackendOutput>;
  /** Still-image decode of the frame buffer: full cascade, no deadline. */
  decodeImage(w: number, h: number): RawResult[] | Promise<RawResult[]>;
  setConfig(cfg: EngineConfig): void;
  /** True when the backend applies min length + duplicate cooldown itself (SE ABI 2+). Default false. */
  readonly engineConfirms?: boolean;
  /** Engine-native tier benchmark (se_bench_tier) in ms, if available. */
  benchTier?(): number | undefined;
  destroy(): void;
}

export interface BackendInitOptions {
  variant: Variant;
  /** Absolute base URL (trailing slash) of engine-*.js/.wasm. */
  wasmUrl: string;
  config: EngineConfig;
}

export type BackendFactory = (opts: BackendInitOptions) => Promise<EngineBackend>;

/** Simple growable JS frame buffer for comparator backends. */
export class JsFrameBuffer {
  private buf = new Uint8Array(0);
  get(w: number, h: number): FrameBufferView {
    const need = w * h;
    const cap = 2 * need + 2 * Math.ceil(w / 2) * Math.ceil(h / 2); // fits I420A
    if (this.buf.length < cap) this.buf = new Uint8Array(cap);
    return { y: this.buf.subarray(0, need), stride: w, capacity: this.buf.subarray(0, cap) };
  }
}
