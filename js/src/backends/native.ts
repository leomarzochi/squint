// NativeBackend: the Shape Detection API BarcodeDetector (benchmark reference only, ADR-1).
import { JsFrameBuffer, type BackendFactory, type EngineBackend } from '../backend.js';
import type { EngineConfig, RawResult } from '../protocol.js';
import { cropY, roiToPixels, yToRgba } from '../luma.js';
import type { V1Symbology } from '../types.js';

interface DetectedBarcodeLike { format: string; rawValue: string; cornerPoints: { x: number; y: number }[] }
interface BarcodeDetectorLike { detect(img: ImageData): Promise<DetectedBarcodeLike[]> }
interface BarcodeDetectorCtor {
  new (opts: { formats: string[] }): BarcodeDetectorLike;
  getSupportedFormats?(): Promise<string[]>;
}

const FORMAT: Record<V1Symbology, string> = { qr: 'qr_code', code128: 'code_128' };
const enc = new TextEncoder();

export class NativeBackend implements EngineBackend {
  readonly kind = 'native' as const;
  readonly variant = 'BarcodeDetector';
  readonly version = 'native';
  readonly providesStats = false;
  private fb = new JsFrameBuffer();
  private crop = new Uint8Array(0);
  private det: BarcodeDetectorLike;

  constructor(private readonly Ctor: BarcodeDetectorCtor, private cfg: EngineConfig) {
    this.det = new Ctor({ formats: cfg.symbologies.map((s) => FORMAT[s]) });
  }

  setConfig(cfg: EngineConfig): void {
    this.cfg = cfg;
    this.det = new this.Ctor({ formats: cfg.symbologies.map((s) => FORMAT[s]) });
  }
  frameBuffer(w: number, h: number) { return this.fb.get(w, h); }

  private async read(w: number, h: number, still: boolean): Promise<RawResult[]> {
    const y = this.fb.get(w, h).y;
    const r = still ? { x: 0, y: 0, w, h } : roiToPixels(this.cfg.roi, w, h);
    let src = y;
    if (r.w !== w || r.h !== h) {
      if (this.crop.length < r.w * r.h) this.crop = new Uint8Array(r.w * r.h);
      cropY(y, w, r, this.crop);
      src = this.crop;
    }
    const img = new ImageData(r.w, r.h);
    yToRgba(src, img.data, r.w * r.h);
    const found = await this.det.detect(img);
    const out: RawResult[] = [];
    for (const b of found) {
      const sym: V1Symbology | null = b.format === 'qr_code' ? 'qr' : b.format === 'code_128' ? 'code128' : null;
      if (!sym) continue;
      const pts = b.cornerPoints.length === 4 ? b.cornerPoints : [{ x: 0, y: 0 }, { x: 0, y: 0 }, { x: 0, y: 0 }, { x: 0, y: 0 }];
      out.push({
        symbology: sym,
        text: b.rawValue,
        bytes: enc.encode(b.rawValue),
        quad: pts.flatMap((p) => [p.x + r.x, p.y + r.y]),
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
  destroy(): void {}
}

export const createNativeBackend: BackendFactory = async ({ config }) => {
  const Ctor = (globalThis as { BarcodeDetector?: BarcodeDetectorCtor }).BarcodeDetector;
  if (typeof Ctor !== 'function') throw new Error('BarcodeDetector is not available in this worker');
  return new NativeBackend(Ctor, config);
};
