import { describe, expect, it } from 'vitest';
import { chooseVariant, detectCapabilities, detectCapabilitiesSync, detectSimd, detectThreads, SIMD_PROBE } from '../src/caps';

describe('caps', () => {
  it('SIMD probe is a valid module on a SIMD engine (Node 20)', () => {
    expect(WebAssembly.validate(SIMD_PROBE)).toBe(true);
    expect(detectSimd()).toBe(true);
  });
  it('SIMD probe fails when validate rejects / throws / missing', () => {
    expect(detectSimd({ WebAssembly: { validate: () => false } })).toBe(false);
    expect(detectSimd({ WebAssembly: { validate: () => { throw new Error('x'); } } })).toBe(false);
    expect(detectSimd({})).toBe(false);
  });
  it('threads need crossOriginIsolated AND SharedArrayBuffer', () => {
    expect(detectThreads({ crossOriginIsolated: true, SharedArrayBuffer })).toBe(true);
    expect(detectThreads({ crossOriginIsolated: false, SharedArrayBuffer })).toBe(false);
    expect(detectThreads({ crossOriginIsolated: true })).toBe(false);
  });
  it('detects MSTP and BarcodeDetector constructors', () => {
    const c = detectCapabilitiesSync({ MediaStreamTrackProcessor: function () {}, BarcodeDetector: function () {} });
    expect(c.mstp).toBe(true);
    expect(c.barcodeDetector).toBe(true);
    expect(detectCapabilitiesSync({}).mstp).toBe(false);
  });
  it('BarcodeDetector without qr/code128 formats counts as unavailable', async () => {
    const BD = Object.assign(function () {}, { getSupportedFormats: async () => ['ean_13'] });
    expect((await detectCapabilities({ BarcodeDetector: BD })).barcodeDetector).toBe(false);
    const BD2 = Object.assign(function () {}, { getSupportedFormats: async () => ['qr_code'] });
    expect((await detectCapabilities({ BarcodeDetector: BD2 })).barcodeDetector).toBe(true);
  });
  it('chooseVariant follows ADR-3', () => {
    expect(chooseVariant({ simd: true, threads: true }, 8).variant).toBe('simd-mt');
    expect(chooseVariant({ simd: true, threads: true }, 2).variant).toBe('simd-st');
    expect(chooseVariant({ simd: true, threads: false }, 8).variant).toBe('simd-st');
    expect(chooseVariant({ simd: false, threads: true }, 8).variant).toBe('scalar-st');
    expect(chooseVariant({ simd: true, threads: false }, 8, 'simd-mt').variant).toBe('simd-st');
    expect(chooseVariant({ simd: false, threads: false }, 8, 'simd-st').variant).toBe('scalar-st');
    expect(chooseVariant({ simd: true, threads: true }, 8, 'scalar-st').variant).toBe('scalar-st');
  });
});
