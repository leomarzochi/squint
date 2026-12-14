import { describe, expect, it } from 'vitest';
import { cropY, computeStats, rgbaToY, roiToPixels, yToRgba } from '../src/luma';
import { videoToElementTransform } from '../src/overlay';
import { DuplicateFilter, resolveEngineConfig, toScanResult, validateConfig } from '../src/scanner';

describe('scanner config', () => {
  it('v1 accepts only qr and code128', () => {
    expect(() => validateConfig({ symbologies: ['qr', 'code128'] })).not.toThrow();
    expect(() => validateConfig({ symbologies: [] })).toThrow(/at least one/);
    expect(() => validateConfig({ symbologies: ['ean13' as 'qr'] })).toThrow(/not supported in v1/);
    expect(() => validateConfig({ symbologies: ['qr'], regionOfInterest: { x: 0.5, y: 0, width: 0.8, height: 1 } })).toThrow(/normalized/);
  });
  it('resolves engine config with tier sentinels and defaults', () => {
    const e = resolveEngineConfig({ symbologies: ['qr', 'qr'], debug: { telemetryEveryFrame: true } });
    expect(e).toMatchObject({ symbologies: ['qr'], budgetMs: 0, maxCascadeLevel: -2, duplicateCooldownMs: 1500, roi: null, debug: { telemetryEveryFrame: true } });
  });
  it('duplicate filter: cooldown and continuous mode', () => {
    const d = new DuplicateFilter(1000);
    const r = { symbology: 'qr', text: 'a' };
    expect(d.accept(r, 0)).toBe(true);
    expect(d.accept(r, 500)).toBe(false);
    expect(d.accept(r, 1600)).toBe(true);
    expect(d.accept({ symbology: 'qr', text: 'b' }, 1601)).toBe(true);
    const c = new DuplicateFilter(0);
    expect(c.accept(r, 0) && c.accept(r, 1)).toBe(true);
  });
  it('wire result keeps SE ABI 2 level/source, omits them for comparators', () => {
    const base = { symbology: 'qr' as const, text: 'x', bytes: new Uint8Array(1), quad: [0, 0, 1, 0, 1, 1, 0, 1], confidence: 1, trackId: 3, frameId: 1, timestamp: 0 };
    expect(toScanResult({ ...base, level: 2, source: 'fusion' }, 5)).toMatchObject({ level: 2, source: 'fusion', trackId: 3 });
    const plain = toScanResult(base, 5);
    expect('level' in plain || 'source' in plain).toBe(false);
  });
  it('wire result → ScanResult quad points', () => {
    const s = toScanResult({ symbology: 'qr', text: 't', bytes: new Uint8Array(), quad: [1, 2, 3, 4, 5, 6, 7, 8], confidence: 1, trackId: 0, frameId: 4, timestamp: 0 }, 99);
    expect(s.quad).toEqual([{ x: 1, y: 2 }, { x: 3, y: 4 }, { x: 5, y: 6 }, { x: 7, y: 8 }]);
    expect(s.timestamp).toBe(99);
  });
});

describe('luma helpers', () => {
  it('RGBA/BGRA → Y with (77,150,29)>>8', () => {
    const px = new Uint8Array([255, 0, 0, 255, 0, 255, 0, 255, 0, 0, 255, 255, 255, 255, 255, 255]);
    const y = new Uint8Array(4);
    rgbaToY(px, y, 4, 1);
    expect([...y]).toEqual([76, 149, 28, 255]);
    rgbaToY(px, y, 4, 1, 16, true);
    expect([...y]).toEqual([28, 149, 76, 255]);
  });
  it('Y → RGBA grey and back is lossless', () => {
    const y = new Uint8Array([0, 17, 128, 255]);
    const rgba = new Uint8ClampedArray(16);
    yToRgba(y, rgba, 4);
    expect([...rgba.subarray(4, 8)]).toEqual([17, 17, 17, 255]);
    const back = new Uint8Array(4);
    rgbaToY(rgba, back, 4, 1);
    expect([...back]).toEqual([...y]);
  });
  it('stats: mean, saturation, noise ~ sigma', () => {
    const w = 400, h = 400;
    const flat = new Uint8Array(w * h).fill(100);
    expect(computeStats(flat, w, h)).toMatchObject({ meanLuma: 100, saturatedRatio: 0, noiseSigma: 0, sharpness: 0 });
    let s = 1;
    const rnd = () => ((s = (s * 1103515245 + 12345) & 0x7fffffff) / 0x7fffffff);
    const noisy = new Uint8Array(w * h).map(() => {
      const g = Math.sqrt(-2 * Math.log(rnd() + 1e-9)) * Math.cos(2 * Math.PI * rnd());
      return Math.max(0, Math.min(255, Math.round(128 + 10 * g)));
    });
    expect(computeStats(noisy, w, h, 1).noiseSigma).toBeGreaterThan(8);
    expect(computeStats(noisy, w, h, 1).noiseSigma).toBeLessThan(12);
    expect(computeStats(new Uint8Array(w * h).fill(255), w, h).saturatedRatio).toBe(1);
  });
  it('roi → even-aligned pixel rect and crop', () => {
    expect(roiToPixels(null, 640, 480)).toEqual({ x: 0, y: 0, w: 640, h: 480 });
    expect(roiToPixels({ x: 0.25, y: 0.25, width: 0.5, height: 0.5 }, 640, 480)).toEqual({ x: 160, y: 120, w: 320, h: 240 });
    const src = new Uint8Array([0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15]);
    const dst = new Uint8Array(4);
    cropY(src, 4, { x: 1, y: 1, w: 2, h: 2 }, dst);
    expect([...dst]).toEqual([5, 6, 9, 10]);
  });
  it('overlay transform for object-fit cover', () => {
    expect(videoToElementTransform(1280, 720, 640, 640)).toEqual({ scale: 640 / 720, dx: (640 - 1280 * (640 / 720)) / 2, dy: 0 });
  });
});

describe('beep', () => {
  it('beeps once per accepted read, never when off, not for cooldown repeats', async () => {
    const { Beeper } = await import('../src/beep');
    let made = 0, started = 0;
    class FakeCtx {
      state = 'running'; currentTime = 0; destination = {};
      constructor() { made++; }
      resume() { return Promise.resolve(); }
      close() { return Promise.resolve(); }
      createOscillator() { return { type: '', frequency: { value: 0 }, connect: (n: unknown) => n, start() { started++; }, stop() {} }; }
      createGain() { return { gain: { setValueAtTime() {}, linearRampToValueAtTime() {}, exponentialRampToValueAtTime() {} }, connect: (n: unknown) => n }; }
    }
    (globalThis as { AudioContext?: unknown }).AudioContext = FakeCtx;
    const off = new Beeper();
    off.unlock(); off.play(0);
    expect(made + started).toBe(0);
    const b = new Beeper();
    b.on = true;
    b.unlock(); b.unlock();
    expect(made).toBe(1);
    const dup = new DuplicateFilter(1500);
    const r = { symbology: 'qr', text: 'a' };
    for (const t of [0, 100, 600, 1000, 2000]) if (dup.accept(r, t)) b.play(t);
    expect(started).toBe(1); // only t=0 passes the cooldown filter
    delete (globalThis as { AudioContext?: unknown }).AudioContext;
  });
  it('toScanResult maps a landscape frame onto a portrait video (iOS, no rotation metadata)', () => {
    const base = { symbology: 'qr' as const, text: 't', bytes: new Uint8Array(), confidence: 1, trackId: 0, frameId: 1, timestamp: 0 };
    // 1280x720 frame, point (100, 50) -> portrait 720x1280: x = 720 - 50, y = 100
    const r = toScanResult({ ...base, quad: [100, 50, 200, 50, 200, 150, 100, 150], fw: 1280, fh: 720 }, 1, 720, 1280);
    expect(r.quad[0]).toEqual({ x: 670, y: 100 });
    expect(r.quad[2]).toEqual({ x: 570, y: 200 });
    // same orientation, different size: plain scale
    expect(toScanResult({ ...base, quad: [100, 50, 0, 0, 0, 0, 0, 0], fw: 1280, fh: 720 }, 1, 640, 360).quad[0]).toEqual({ x: 50, y: 25 });
  });

});
