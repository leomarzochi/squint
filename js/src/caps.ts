// P1.1 capability detection and variant choice (docs/01 ADR-3).
import type { Capabilities, Variant } from './types.js';

/**
 * Smallest valid module that uses a SIMD128 opcode:
 *   (module (func (result v128) i32.const 0 i8x16.splat i8x16.popcnt))
 * Same probe as wasm-feature-detect. validate() returns false on engines without SIMD.
 */
export const SIMD_PROBE = new Uint8Array([
  0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00, // magic + version
  0x01, 0x05, 0x01, 0x60, 0x00, 0x01, 0x7b,       // type: () -> v128
  0x03, 0x02, 0x01, 0x00,                         // func 0 has type 0
  0x0a, 0x0a, 0x01, 0x08, 0x00,                   // code section, 1 body, 8 bytes, 0 locals
  0x41, 0x00,                                     // i32.const 0
  0xfd, 0x0f,                                     // i8x16.splat
  0xfd, 0x62,                                     // i8x16.popcnt
  0x0b,                                           // end
]);

/** Minimal view of the globals we probe; injectable for tests. */
export interface CapsEnv {
  WebAssembly?: { validate(bytes: BufferSource): boolean } | undefined;
  crossOriginIsolated?: boolean | undefined;
  SharedArrayBuffer?: unknown;
  MediaStreamTrackProcessor?: unknown;
  BarcodeDetector?: unknown;
  hardwareConcurrency?: number | undefined;
}

export function currentEnv(): CapsEnv {
  const g = globalThis as unknown as Record<string, unknown> & { navigator?: { hardwareConcurrency?: number } };
  return {
    WebAssembly: g.WebAssembly as CapsEnv['WebAssembly'],
    crossOriginIsolated: g.crossOriginIsolated as boolean | undefined,
    SharedArrayBuffer: g.SharedArrayBuffer,
    MediaStreamTrackProcessor: g.MediaStreamTrackProcessor,
    BarcodeDetector: g.BarcodeDetector,
    hardwareConcurrency: g.navigator?.hardwareConcurrency,
  };
}

export function detectSimd(env: CapsEnv = currentEnv()): boolean {
  try {
    return !!env.WebAssembly && env.WebAssembly.validate(SIMD_PROBE);
  } catch {
    return false;
  }
}

/** Threads need cross-origin isolation (COOP/COEP) and SharedArrayBuffer. */
export function detectThreads(env: CapsEnv = currentEnv()): boolean {
  return env.crossOriginIsolated === true && typeof env.SharedArrayBuffer === 'function';
}

export function detectCapabilitiesSync(env: CapsEnv = currentEnv()): Capabilities {
  return {
    simd: detectSimd(env),
    threads: detectThreads(env),
    mstp: typeof env.MediaStreamTrackProcessor === 'function',
    barcodeDetector: typeof env.BarcodeDetector === 'function',
  };
}

/**
 * Async for API compatibility (docs/08). Also checks that BarcodeDetector supports qr_code/code_128,
 * since some platforms expose the constructor with no formats.
 */
export async function detectCapabilities(env: CapsEnv = currentEnv()): Promise<Capabilities> {
  const caps = detectCapabilitiesSync(env);
  if (caps.barcodeDetector) {
    try {
      const bd = env.BarcodeDetector as { getSupportedFormats?: () => Promise<string[]> };
      if (typeof bd.getSupportedFormats === 'function') {
        const formats = await bd.getSupportedFormats();
        caps.barcodeDetector = formats.includes('qr_code') || formats.includes('code_128');
      }
    } catch {
      caps.barcodeDetector = false;
    }
  }
  return caps;
}

/**
 * ADR-3: simd-mt if isolated + SIMD + >= 4 cores; simd-st if SIMD; else scalar-st.
 * A forced variant is honored only if the browser can run it (else we degrade and say so).
 */
export function chooseVariant(
  caps: Pick<Capabilities, 'simd' | 'threads'>,
  hardwareConcurrency: number | undefined,
  forced: 'auto' | Variant = 'auto',
): { variant: Variant; reason: string } {
  const cores = hardwareConcurrency ?? 1;
  const canMt = caps.simd && caps.threads && cores >= 4;
  if (forced !== 'auto') {
    if (forced === 'simd-mt' && !canMt) {
      return chooseVariant(caps, hardwareConcurrency, 'auto').variant === 'simd-st'
        ? { variant: 'simd-st', reason: 'forced simd-mt unavailable (needs COOP/COEP + SAB + >=4 cores)' }
        : { variant: 'scalar-st', reason: 'forced simd-mt unavailable, no SIMD' };
    }
    if (forced === 'simd-st' && !caps.simd) return { variant: 'scalar-st', reason: 'forced simd-st unavailable, no SIMD' };
    return { variant: forced, reason: 'forced' };
  }
  if (canMt) return { variant: 'simd-mt', reason: `isolated, SIMD, ${cores} cores` };
  if (caps.simd) {
    return { variant: 'simd-st', reason: caps.threads ? `SIMD, only ${cores} cores` : 'SIMD, not cross-origin isolated' };
  }
  return { variant: 'scalar-st', reason: 'no SIMD' };
}
