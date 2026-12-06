import { describe, expect, it } from 'vitest';
import { ZxingWasmBackend, zxFormatToSymbology, type ZxingReaderModuleLike } from '../src/backends/zxing';
import type { EngineConfig } from '../src/protocol';

const cfg = (over: Partial<EngineConfig> = {}): EngineConfig => ({
  symbologies: ['qr', 'code128'], tier: 'low', budgetMs: 30, maxCascadeLevel: 4, roi: null, minLength: {}, duplicateCooldownMs: 0, debug: {}, ...over,
});

function mockZx() {
  const calls: { w: number; h: number; first: number; opts: Record<string, unknown> }[] = [];
  const zx: ZxingReaderModuleLike = {
    ZXING_WASM_VERSION: 't',
    async readBarcodes(img, opts) {
      calls.push({ w: img.width, h: img.height, first: img.data[0]!, opts });
      const pos = { topLeft: { x: 1, y: 2 }, topRight: { x: 3, y: 2 }, bottomRight: { x: 3, y: 4 }, bottomLeft: { x: 1, y: 4 } };
      return [
        { isValid: true, format: 'QRCode', text: 'hello', bytes: new Uint8Array([104]), position: pos },
        { isValid: true, format: 'EAN13', text: '123', bytes: new Uint8Array(), position: pos },
        { isValid: false, format: 'Code128', text: 'bad', bytes: new Uint8Array(), position: pos },
      ];
    },
  };
  return { zx, calls };
}

describe('ZxingWasmBackend', () => {
  it('maps formats', () => {
    expect(zxFormatToSymbology('QRCode')).toBe('qr');
    expect(zxFormatToSymbology('Code128')).toBe('code128');
    expect(zxFormatToSymbology('EAN13')).toBeNull();
  });
  it('converts Y→RGBA, asks for v1 formats, filters invalid/other symbologies, single code', async () => {
    const { zx, calls } = mockZx();
    const be = new ZxingWasmBackend(zx, cfg());
    be.frameBuffer(8, 4).y.fill(77);
    const out = await be.process(8, 4);
    expect(calls[0]).toMatchObject({ w: 8, h: 4, first: 77, opts: { formats: ['QRCode', 'Code128'], maxNumberOfSymbols: 1 } });
    expect(out.results).toHaveLength(1);
    expect(out.results[0]).toMatchObject({ symbology: 'qr', text: 'hello', quad: [1, 2, 3, 2, 3, 4, 1, 4] });
  });
  it('crops to the ROI and offsets the quad back to frame pixels; minLength filters', async () => {
    const { zx, calls } = mockZx();
    const be = new ZxingWasmBackend(zx, cfg({ roi: { x: 0.5, y: 0.5, width: 0.5, height: 0.5 } }));
    be.frameBuffer(16, 8);
    const out = await be.process(16, 8);
    expect(calls[0]).toMatchObject({ w: 8, h: 4 });
    expect(out.results[0]!.quad).toEqual([9, 6, 11, 6, 11, 8, 9, 8]);
    be.setConfig(cfg({ minLength: { qr: 10 } }));
    expect((await be.process(16, 8)).results).toHaveLength(0);
  });
});
