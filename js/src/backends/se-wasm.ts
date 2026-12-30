// SeWasmBackend: our engine through the C ABI in core/api/api.h.
// Supports SE_ABI_VERSION 1 (wave-1 vanilla zxing path) and 2 (wave-2 pipeline: engine-side min length +
// duplicate cooldown, result level/source, candidate/track telemetry, normalized sharpness, se_bench_tier).
// The layout is picked from se_abi_version() at startup; sizes are checked against se_sizeof_*.
import type { BackendFactory, BackendInitOptions, BackendTelemetry, EngineBackend, FrameBufferView } from '../backend.js';
import { decodeEngineText } from './raw-text.js';
import type { EngineConfig, RawResult } from '../protocol.js';
import type { StageName, Tier, V1Symbology } from '../types.js';

export interface SeAbiLayout {
  abiVersion: number;
  config: {
    size: number;
    symbologies: number; maxWidth: number; maxHeight: number; maxResults: number; tier: number;
    minLenCode128: number; roiX: number; roiY: number; roiW: number; roiH: number; tryHarder: number;
    /** ABI 2+ */
    minLenQr?: number; duplicateCooldownMs?: number; engineFlags?: number;
  };
  result: {
    size: number; symbology: number; textLen: number; quad: number; confidence: number; trackId: number; status: number; flags: number; text: number;
    /** ABI 2+: cascade level (0..6) and source (RESULT_SOURCES index). */
    level?: number; source?: number;
  };
  telemetry: {
    size: number; frameCount: number; resultCount: number; width: number; height: number;
    stageMs: number; meanLuma: number; noiseSigma: number; saturatedRatio: number; sharpness: number; lastStatus: number;
    /** ABI 2+ */
    candidates?: number; candidateX?: number; candidateY?: number; tracks?: number; cascadeSteps?: number;
    adaptiveSteps?: number; sharpnessRaw?: number; pipelineFlags?: number;
  };
  /** ABI 2+: the engine applies min lengths (QR + Code128) and the duplicate cooldown itself (docs/04 §8). */
  engineConfirms: boolean;
  /** SE_SYM_* bitmask values for se_config.symbologies. */
  symMask: Record<V1Symbology, number>;
  /** se_result.symbology values (se::Symbology). */
  symId: Record<V1Symbology, number>;
  /** se_config.tier: 0 auto, 1 low, 2 mid, 3 high. */
  tier: Record<Tier, number>;
}

/** Stage order of se_telemetry.stage_ms (SE_STAGE_*; 8 slots, 6 used). */
export const STAGE_ORDER: readonly StageName[] = ['ingest', 'stats', 'track', 'localize', 'decode', 'total'];

/** Wave-1 layout (SE_ABI_VERSION 1). */
export const SE_ABI_V1: SeAbiLayout = {
  abiVersion: 1,
  engineConfirms: false,
  config: {
    size: 64,
    symbologies: 0, maxWidth: 4, maxHeight: 8, maxResults: 12, tier: 16, minLenCode128: 20,
    roiX: 24, roiY: 28, roiW: 32, roiH: 36, tryHarder: 40,
  },
  result: { size: 4160, symbology: 0, textLen: 4, quad: 8, confidence: 40, trackId: 44, status: 48, flags: 52, text: 64 },
  telemetry: {
    size: 128, frameCount: 0, resultCount: 4, width: 8, height: 12,
    stageMs: 16, meanLuma: 48, noiseSigma: 52, saturatedRatio: 56, sharpness: 60, lastStatus: 76,
  },
  symMask: { qr: 0x1, code128: 0x2 },
  symId: { qr: 1, code128: 2 },
  tier: { low: 1, mid: 2, high: 3 },
};

/** Wave-2 layout (SE_ABI_VERSION 2, core/api/api.h): same struct sizes, reserved words now used. */
export const SE_ABI_V2: SeAbiLayout = {
  ...SE_ABI_V1,
  abiVersion: 2,
  engineConfirms: true,
  config: { ...SE_ABI_V1.config, minLenQr: 44, duplicateCooldownMs: 48, engineFlags: 52 },
  result: { ...SE_ABI_V1.result, level: 56, source: 60 },
  telemetry: {
    ...SE_ABI_V1.telemetry,
    candidates: 96, candidateX: 100, candidateY: 104, tracks: 108, cascadeSteps: 112, adaptiveSteps: 116,
    sharpnessRaw: 120, pipelineFlags: 124,
  },
};

/** Current engine layout. */
export const SE_ABI: SeAbiLayout = SE_ABI_V2;
export const SE_ABI_LAYOUTS: Record<number, SeAbiLayout> = { 1: SE_ABI_V1, 2: SE_ABI_V2 };

/** se_result.source (ABI 2). */
export const RESULT_SOURCES = ['frame', 'crop', 'fusion', 'denoise', 'zxing-roi', 'zxing-full'] as const;

/** se_telemetry.pipeline_flags (ABI 2). */
export const SE_PIPE = {
  deadlineHit: 0x1, mlRan: 0x2, zxingRoi: 0x4, zxingFull: 0x8, fusion: 0x10, still: 0x20,
  /** Fallback localizers added candidates (full-res Code 128, 2x QR ROIs). */
  fallbackLoc: 0x40,
  /** Live: blurry or repeatedly failing frame, so the frame budget was capped. */
  budgetCapped: 0x80,
  /** Live: Code 128 level 1 was cut by the deadline or resumed from an earlier frame. */
  c1Chunked: 0x100,
} as const;

/** Decodes se_telemetry.pipeline_flags into named booleans. */
export function decodePipelineFlags(f: number): Record<keyof typeof SE_PIPE, boolean> {
  const out = {} as Record<keyof typeof SE_PIPE, boolean>;
  for (const k of Object.keys(SE_PIPE) as (keyof typeof SE_PIPE)[]) out[k] = (f & SE_PIPE[k]) !== 0;
  return out;
}

/** Decodes se_result.flags. bit0 inverted (QR and Code 128), bit1 mirrored, bit2 GS1. */
export function decodeResultFlags(f: number): { inverted: boolean; mirrored: boolean; gs1: boolean } {
  return { inverted: (f & 1) !== 0, mirrored: (f & 2) !== 0, gs1: (f & 4) !== 0 };
}

/** Picks the binding layout from se_abi_version(); a module without it is treated as ABI 1. */
export function selectAbiLayout(M: Pick<SeModule, '_se_abi_version'>): SeAbiLayout {
  const v = M._se_abi_version ? M._se_abi_version() : 1;
  const L = SE_ABI_LAYOUTS[v];
  if (!L) throw new Error(`engine ABI ${v} is not supported by this binding (supports ${Object.keys(SE_ABI_LAYOUTS).join(', ')})`);
  return L;
}

/** Frame-buffer capacity we ask for: covers 1920x1080 in both orientations. */
export const SE_MAX_DIM = 1920;

/** The subset of an Emscripten module instance we use. */
export interface SeModule {
  HEAPU8?: Uint8Array;
  wasmMemory?: WebAssembly.Memory;
  UTF8ToString?: (ptr: number) => string;
  _malloc(n: number): number;
  _free(p: number): void;
  _se_create(cfgPtr: number): number;
  _se_frame_buffer(eng: number, w: number, h: number): number;
  _se_frame_stride?(eng: number): number;
  _se_rgba_buffer?(eng: number, w: number, h: number): number;
  _se_ingest_rgba?(eng: number, w: number, h: number): number;
  _se_process_frame(eng: number, w: number, h: number, tsMs: number, budgetMs: number): number;
  _se_results(eng: number, countPtr: number): number;
  _se_telemetry(eng: number): number;
  _se_decode_image(eng: number, w: number, h: number): number;
  _se_set_config(eng: number, cfgPtr: number): void;
  _se_destroy(eng: number): void;
  _se_abi_version?(): number;
  _se_sizeof_config?(): number;
  _se_sizeof_result?(): number;
  _se_sizeof_telemetry?(): number;
  _se_version?(): number;
  _se_config_alloc?(): number;
  _se_config_free?(p: number): void;
  _se_bench_tier?(): number;
}

export type SeModuleFactory = (overrides: Record<string, unknown>) => Promise<SeModule>;

const td = new TextDecoder('utf-8');

export class SeWasmBackend implements EngineBackend {
  readonly kind = 'se' as const;
  readonly providesStats = true;
  readonly version: string;
  private eng: number;
  private cfgPtr: number;
  private countPtr: number;
  private cfg: EngineConfig;

  /** True when the engine does min length + duplicate cooldown (ABI 2+); the main thread then skips its filter. */
  readonly engineConfirms: boolean;
  private readonly L: SeAbiLayout;

  constructor(private readonly M: SeModule, readonly variant: string, config: EngineConfig, layout?: SeAbiLayout) {
    const L = layout ?? selectAbiLayout(M);
    this.L = L;
    this.engineConfirms = L.engineConfirms;
    const checks: [string, (() => number) | undefined, number][] = [
      ['se_abi_version', M._se_abi_version, L.abiVersion],
      ['se_sizeof_config', M._se_sizeof_config, L.config.size],
      ['se_sizeof_result', M._se_sizeof_result, L.result.size],
      ['se_sizeof_telemetry', M._se_sizeof_telemetry, L.telemetry.size],
    ];
    for (const [name, fn, want] of checks) {
      if (fn) {
        const got = fn();
        if (got !== want) throw new Error(`engine ABI mismatch: ${name}() = ${got}, binding expects ${want}`);
      }
    }
    this.cfg = config;
    this.cfgPtr = M._se_config_alloc ? M._se_config_alloc() : M._malloc(L.config.size);
    this.countPtr = M._malloc(4);
    this.writeConfig(config);
    this.eng = M._se_create(this.cfgPtr);
    if (!this.eng) throw new Error('se_create returned NULL');
    this.version = M._se_version ? this.cString(M._se_version()) : 'unknown';
  }

  private heap(): Uint8Array {
    const M = this.M;
    if (M.HEAPU8 && M.HEAPU8.byteLength > 0) return M.HEAPU8;
    if (M.wasmMemory) return new Uint8Array(M.wasmMemory.buffer);
    throw new Error('engine does not expose HEAPU8 (add EXPORTED_RUNTIME_METHODS=HEAPU8)');
  }
  private dv(): DataView {
    const h = this.heap();
    return new DataView(h.buffer, h.byteOffset, h.byteLength);
  }
  private cString(ptr: number): string {
    if (!ptr) return '';
    if (this.M.UTF8ToString) return this.M.UTF8ToString(ptr);
    const h = this.heap();
    let end = ptr;
    while (end < h.length && h[end] !== 0) end++;
    return td.decode(h.slice(ptr, end));
  }

  writeConfig(c: EngineConfig): void {
    const L = this.L.config;
    const d = this.dv();
    const p = this.cfgPtr;
    for (let i = 0; i < L.size; i += 4) d.setInt32(p + i, 0, true);
    let mask = 0;
    for (const s of c.symbologies) mask |= this.L.symMask[s];
    d.setInt32(p + L.symbologies, mask, true);
    d.setInt32(p + L.maxWidth, SE_MAX_DIM, true);
    d.setInt32(p + L.maxHeight, SE_MAX_DIM, true);
    d.setInt32(p + L.maxResults, 1, true); // v1: single code
    d.setInt32(p + L.tier, this.L.tier[c.tier], true);
    d.setInt32(p + L.minLenCode128, c.minLength.code128 ?? 1, true);
    const r = c.roi;
    d.setFloat32(p + L.roiX, r ? r.x : 0, true);
    d.setFloat32(p + L.roiY, r ? r.y : 0, true);
    d.setFloat32(p + L.roiW, r ? r.width : 0, true);
    d.setFloat32(p + L.roiH, r ? r.height : 0, true);
    d.setInt32(p + L.tryHarder, 0, true);
    if (L.minLenQr !== undefined) d.setInt32(p + L.minLenQr, c.minLength.qr ?? 1, true);
    // JS API: 0 = continuous. Engine: 0 = default 1500, < 0 = continuous.
    if (L.duplicateCooldownMs !== undefined) d.setInt32(p + L.duplicateCooldownMs, c.duplicateCooldownMs > 0 ? Math.round(c.duplicateCooldownMs) : -1, true);
    if (L.engineFlags !== undefined) d.setInt32(p + L.engineFlags, 0, true);
  }

  setConfig(cfg: EngineConfig): void {
    this.cfg = cfg;
    this.writeConfig(cfg);
    this.M._se_set_config(this.eng, this.cfgPtr);
  }

  frameBuffer(w: number, h: number): FrameBufferView {
    const ptr = this.M._se_frame_buffer(this.eng, w, h);
    if (!ptr) throw new Error(`se_frame_buffer(${w}x${h}) returned NULL (exceeds ${SE_MAX_DIM}x${SE_MAX_DIM} capacity?)`);
    const stride = this.M._se_frame_stride ? this.M._se_frame_stride(this.eng) : w;
    const heap = this.heap();
    // Capacity = max_width * max_height bytes (api.h: any w x h with stride*h <= capacity fits).
    const cap = Math.min(SE_MAX_DIM * SE_MAX_DIM, heap.length - ptr);
    return { y: heap.subarray(ptr, ptr + stride * h), stride, capacity: heap.subarray(ptr, ptr + Math.max(cap, stride * h)) };
  }

  rgbaInput(w: number, h: number): Uint8Array | null {
    if (!this.M._se_rgba_buffer || !this.M._se_ingest_rgba) return null;
    const ptr = this.M._se_rgba_buffer(this.eng, w, h);
    if (!ptr) return null;
    return this.heap().subarray(ptr, ptr + w * h * 4);
  }
  ingestRgba(w: number, h: number): void {
    const rc = this.M._se_ingest_rgba!(this.eng, w, h);
    if (rc < 0) throw new Error(`se_ingest_rgba failed: ${rc}`);
  }

  process(w: number, h: number, ts: number, budgetMs: number) {
    const rc = this.M._se_process_frame(this.eng, w, h, ts, budgetMs);
    if (rc < 0) throw new Error(`se_process_frame failed: status ${-rc}`);
    return { results: this.readResults(), telemetry: this.readTelemetry() };
  }

  decodeImage(w: number, h: number): RawResult[] {
    const rc = this.M._se_decode_image(this.eng, w, h);
    if (rc < 0) throw new Error(`se_decode_image failed: status ${-rc}`);
    return this.readResults();
  }

  readResults(): RawResult[] {
    const ptr = this.M._se_results(this.eng, this.countPtr);
    const d = this.dv();
    const count = d.getInt32(this.countPtr, true);
    if (!ptr || count <= 0) return [];
    const L = this.L.result;
    const heap = this.heap();
    const out: RawResult[] = [];
    for (let i = 0; i < count; i++) {
      const b = ptr + i * L.size;
      if (d.getInt32(b + L.status, true) !== 0) continue;
      const symId = d.getInt32(b + L.symbology, true);
      const sym = (Object.keys(this.L.symId) as V1Symbology[]).find((k) => this.L.symId[k] === symId);
      if (!sym || !this.cfg.symbologies.includes(sym)) continue;
      const len = Math.min(Math.max(0, d.getInt32(b + L.textLen, true)), L.size - L.text);
      let bytes = heap.slice(b + L.text, b + L.text + len);
      const text = decodeEngineText(bytes);
      if (bytes[0] === 0xff) {
        bytes = new TextEncoder().encode(text); // `bytes` stays the UTF-8 of `text`
        if (bytes.length < (this.cfg.minLength[sym] ?? 1)) continue; // the engine counted the raw block headers too
      }
      // ABI 1 fallback: the engine has no QR min length, so apply both minimums here. ABI 2 filters in the engine.
      if (!this.engineConfirms && text.length < (this.cfg.minLength[sym] ?? 1)) continue;
      const quad: number[] = [];
      for (let k = 0; k < 8; k++) quad.push(d.getFloat32(b + L.quad + 4 * k, true));
      const r: RawResult = { symbology: sym, text, bytes, quad, confidence: d.getFloat32(b + L.confidence, true), trackId: d.getInt32(b + L.trackId, true) };
      if (L.level !== undefined) r.level = d.getInt32(b + L.level, true);
      if (L.source !== undefined) r.source = RESULT_SOURCES[d.getInt32(b + L.source, true)] ?? 'unknown';
      Object.assign(r, decodeResultFlags(d.getInt32(b + L.flags, true)));
      out.push(r);
    }
    return out;
  }

  readTelemetry(): BackendTelemetry {
    const p = this.M._se_telemetry(this.eng);
    if (!p) return {};
    const d = this.dv();
    const T = this.L.telemetry;
    const stageMs: Partial<Record<StageName, number>> = {};
    STAGE_ORDER.forEach((s, i) => (stageMs[s] = d.getFloat32(p + T.stageMs + 4 * i, true)));
    const t: BackendTelemetry = {
      stageMs,
      meanLuma: d.getFloat32(p + T.meanLuma, true),
      noiseSigma: d.getFloat32(p + T.noiseSigma, true),
      saturatedRatio: d.getFloat32(p + T.saturatedRatio, true),
      // ABI 2: normalized 0..1 (v / (v + 300)); ABI 1: raw Laplacian variance (~1000 scale).
      sharpness: d.getFloat32(p + T.sharpness, true),
    };
    if (T.candidates !== undefined && T.candidateX !== undefined && T.candidateY !== undefined) {
      t.candidates = d.getInt32(p + T.candidates, true);
      const cx = d.getFloat32(p + T.candidateX, true), cy = d.getFloat32(p + T.candidateY, true);
      const w = d.getInt32(p + T.width, true), h = d.getInt32(p + T.height, true);
      // The engine reports the best UNDECODED candidate normalized 0..1 (-1 = none); the JS contract is frame px.
      t.candidateCenter = cx >= 0 && cy >= 0 && w > 0 && h > 0 ? { x: cx * w, y: cy * h } : null;
    }
    if (T.tracks !== undefined) {
      t.engine = {
        abi: this.L.abiVersion,
        tracks: d.getInt32(p + T.tracks, true),
        cascadeSteps: d.getInt32(p + T.cascadeSteps!, true),
        adaptiveSteps: d.getInt32(p + T.adaptiveSteps!, true),
        sharpnessRaw: d.getFloat32(p + T.sharpnessRaw!, true),
        pipelineFlags: d.getInt32(p + T.pipelineFlags!, true),
      };
    }
    return t;
  }

  benchTier(): number | undefined {
    return this.M._se_bench_tier ? this.M._se_bench_tier() : undefined;
  }

  destroy(): void {
    if (this.eng) this.M._se_destroy(this.eng);
    if (this.M._se_config_free) this.M._se_config_free(this.cfgPtr);
    else this.M._free(this.cfgPtr);
    this.M._free(this.countPtr);
    this.eng = 0;
  }
}

export function engineScriptUrl(wasmUrl: string, variant: string): string {
  return new URL(`engine-${variant}.js`, wasmUrl).href;
}

async function loadFactory(url: string): Promise<SeModuleFactory> {
  const mod = (await import(/* @vite-ignore */ url)) as { default?: SeModuleFactory };
  if (typeof mod.default !== 'function') throw new Error(`${url}: no default export factory`);
  return mod.default;
}

/**
 * Loads dist/engine/engine-<variant>.js (Emscripten MODULARIZE + EXPORT_ES6) and instantiates it.
 * simd-mt falls back to simd-st when the threaded build is not deployed.
 */
export const createSeWasmBackend: BackendFactory = async (opts: BackendInitOptions) => {
  const order = opts.variant === 'simd-mt' ? ['simd-mt', 'simd-st'] : [opts.variant];
  const errors: string[] = [];
  for (const variant of order) {
    const url = engineScriptUrl(opts.wasmUrl, variant);
    let factory: SeModuleFactory;
    try {
      factory = await loadFactory(url);
    } catch (e) {
      errors.push(`failed to load ${url}: ${(e as Error).message}`);
      continue;
    }
    const M = await factory({
      locateFile: (p: string) => new URL(p, opts.wasmUrl).href,
      mainScriptUrlOrBlob: url, // pthread workers (simd-mt) load the same script
    });
    return new SeWasmBackend(M, variant, opts.config);
  }
  throw new Error(errors.join('; '));
};
