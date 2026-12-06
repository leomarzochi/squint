// ZxingWasmBackend: vanilla zxing-cpp (npm `zxing-wasm`) as a dev/benchmark comparator.
// zxing-wasm is NOT a dependency of this package: the caller injects its reader module, e.g. in a worker
//   import * as zxing from 'zxing-wasm/reader';
//   import wasmUrl from 'zxing-wasm/reader/zxing_reader.wasm?url';
//   runWorker(self, { zxing: zxingBackendFactory(zxing, { wasmUrl }) });
import { JsFrameBuffer, type BackendFactory, type EngineBackend } from '../backend.js';
import type { EngineConfig, RawResult } from '../protocol.js';
import { cropY, roiToPixels, yToRgba } from '../luma.js';
import type { V1Symbology } from '../types.js';

interface ZxPoint { x: number; y: number }
export interface ZxingReadResultLike {
  isValid: boolean;
  format: string;
  text: string;
  bytes: Uint8Array;
  position: { topLeft: ZxPoint; topRight: ZxPoint; bottomRight: ZxPoint; bottomLeft: ZxPoint };
}
export interface ImageDataLike { data: Uint8ClampedArray; width: number; height: number; colorSpace?: string }
/** Structural subset of `zxing-wasm/reader`. */
export interface ZxingReaderModuleLike {
  readBarcodes(input: ImageData, options?: any): Promise<ZxingReadResultLike[]>; // eslint-disable-line @typescript-eslint/no-explicit-any
  prepareZXingModule?(options: { overrides?: Record<string, unknown>; fireImmediately?: boolean }): unknown;
  ZXING_WASM_VERSION?: string;
  ZXING_CPP_COMMIT?: string;
}

const FORMAT: Record<V1Symbology, string> = { qr: 'QRCode', code128: 'Code128' };

export function zxFormatToSymbology(f: string): V1Symbology | null {
  if (f === 'QRCode' || f === 'QRCodeModel2' || f === 'QRCodeModel1') return 'qr';
  if (f === 'Code128') return 'code128';
  return null;
}

export class ZxingWasmBackend implements EngineBackend {
  readonly kind = 'zxing' as const;
  readonly variant = 'zxing-wasm';
  readonly providesStats = false;
  readonly version: string;
  private fb = new JsFrameBuffer();
  private crop = new Uint8Array(0);
  private rgba: Uint8ClampedArray<ArrayBuffer> = new Uint8ClampedArray(0);
  private cfg: EngineConfig;

  constructor(private readonly zx: ZxingReaderModuleLike, cfg: EngineConfig) {
    this.cfg = cfg;
    this.version = `zxing-wasm ${zx.ZXING_WASM_VERSION ?? '?'}`;
  }

  setConfig(cfg: EngineConfig): void { this.cfg = cfg; }
  frameBuffer(w: number, h: number) { return this.fb.get(w, h); }

  private options(stillMode: boolean): Record<string, unknown> {
    return {
      formats: this.cfg.symbologies.map((s) => FORMAT[s]),
      tryHarder: true,
      tryRotate: true,
      tryInvert: true,
      tryDownscale: true,
      maxNumberOfSymbols: stillMode ? 8 : 1, // v1: single code per scan
    };
  }

  private async read(w: number, h: number, stillMode: boolean): Promise<RawResult[]> {
    const y = this.fb.get(w, h).y;
    const r = stillMode ? { x: 0, y: 0, w, h } : roiToPixels(this.cfg.roi, w, h);
    let src = y;
    if (r.w !== w || r.h !== h) {
      if (this.crop.length < r.w * r.h) this.crop = new Uint8Array(r.w * r.h);
      cropY(y, w, r, this.crop);
      src = this.crop;
    }
    const n = r.w * r.h;
    if (this.rgba.length !== n * 4) this.rgba = new Uint8ClampedArray(n * 4);
    yToRgba(src, this.rgba, n);
    const img: ImageData = typeof ImageData === 'function'
      ? new ImageData(this.rgba, r.w, r.h)
      : ({ data: this.rgba, width: r.w, height: r.h, colorSpace: 'srgb' } satisfies ImageDataLike as unknown as ImageData);
    const res = await this.zx.readBarcodes(img, this.options(stillMode));
    const out: RawResult[] = [];
    for (const z of res) {
      if (!z.isValid) continue;
      const sym = zxFormatToSymbology(z.format);
      if (!sym || !this.cfg.symbologies.includes(sym)) continue;
      const minLen = this.cfg.minLength[sym] ?? 1;
      if (z.text.length < minLen) continue;
      const p = z.position;
      out.push({
        symbology: sym,
        text: z.text,
        bytes: new Uint8Array(z.bytes),
        quad: [p.topLeft, p.topRight, p.bottomRight, p.bottomLeft].flatMap((q) => [q.x + r.x, q.y + r.y]),
        confidence: 1,
        trackId: -1,
      });
    }
    return out;
  }

  async process(w: number, h: number) {
    const t0 = performance.now();
    const results = await this.read(w, h, false);
    return { results: results.slice(0, 1), telemetry: { stageMs: { decode: performance.now() - t0 } } };
  }

  decodeImage(w: number, h: number) { return this.read(w, h, true); }
  destroy(): void { this.rgba = new Uint8ClampedArray(0); }
}

/** Factory bound to an injected zxing-wasm reader module. `wasmUrl` = URL of zxing_reader.wasm (else CDN default). */
export function zxingBackendFactory(zx: ZxingReaderModuleLike, opts: { wasmUrl?: string } = {}): BackendFactory {
  return async ({ config }) => {
    if (opts.wasmUrl && zx.prepareZXingModule) {
      const wasmUrl = opts.wasmUrl;
      await zx.prepareZXingModule({
        overrides: { locateFile: (p: string, prefix: string) => (p.endsWith('.wasm') ? wasmUrl : prefix + p) },
        fireImmediately: true,
      });
    }
    return new ZxingWasmBackend(zx, config);
  };
}
