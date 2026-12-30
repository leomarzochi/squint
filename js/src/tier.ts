// P1.7 device tiering (docs/03 "Device tiering").
// The worker runs a ~150-200 ms micro-benchmark. When the engine exports se_bench_tier() that number
// is used directly; otherwise a JS placeholder kernel is timed and scaled (swap via TierBenchImpl).
// se_bench_tier (core/api, ABI 2) = ms of 20 x (2x downsample 1280x720 + Sauvola w15 on 320x180) + 1 ML pass,
// the median of the runs that fit in ~150-200 ms: the same units as DEFAULT_THRESHOLDS (docs/03 table).
import type { Tier } from './types.js';

export interface TierThresholds {
  /** bench ms above this → low */
  lowAboveMs: number;
  /** bench ms below this → high (between = mid) */
  highBelowMs: number;
  /** <= this many cores → low, unless the bench is fast (< highBelowMs). WebKit reports 4 cores on every
   * device with fewer than 8 (anti-fingerprinting), so a 6-core iPhone shows 4: the bench must win there. */
  lowMaxCores: number;
}

// se_bench_tier units (ABI 2). Calibration (agent I, 2026-11-27): desktop i7 WASM simd-st = 12.6 ms median
// (G: 13-15 simd-st, 28 scalar-st). Cortex-A53 estimated at 4-5x, so >= 50 ms -> low. 20-45 ms -> mid, < 20 -> high.
// Device pass needed (owner) before these are final.
export const DEFAULT_THRESHOLDS: TierThresholds = { lowAboveMs: 45, highBelowMs: 20, lowMaxCores: 4 };

export interface TierProfile {
  tier: Tier;
  width: number;
  height: number;
  budgetMs: number;
  /** -1 = full cascade */
  maxCascadeLevel: number;
  ml: boolean;
}

// budgetMs is a ceiling for a frame with an undecoded candidate, not a typical cost: slower devices need more wall time
// for the same work (4x slower CPU, replay clips: 30 ms reads 52 of 115 runs, 100 ms reads 79). Failing or blurry frames
// get 40% of it (BudgetPolicy::capShare).
export const TIER_PROFILES: Record<Tier, TierProfile> = {
  low: { tier: 'low', width: 1280, height: 720, budgetMs: 100, maxCascadeLevel: 4, ml: true },
  mid: { tier: 'mid', width: 1280, height: 720, budgetMs: 60, maxCascadeLevel: 6, ml: true },
  high: { tier: 'high', width: 1920, height: 1080, budgetMs: 33, maxCascadeLevel: -1, ml: true },
};

export function classifyTier(benchMs: number, cores: number | undefined, t: TierThresholds = DEFAULT_THRESHOLDS): Tier {
  if (!Number.isFinite(benchMs) || benchMs > t.lowAboveMs) return 'low';
  if (benchMs < t.highBelowMs) return 'high';
  if (cores !== undefined && cores > 0 && cores <= t.lowMaxCores) return 'low';
  return 'mid';
}

/** One iteration of the tier workload; returns a checksum so the JIT cannot drop the work. */
export interface TierBenchImpl {
  name: string;
  /** Scale factor from this implementation's ms to "engine ms" (the thresholds are in engine ms). */
  scaleToEngine: number;
  setup(): void;
  iterate(): number;
}

/**
 * JS placeholder for the engine workload (downsample 2x + 15x15 box mean via integral image, i.e. the
 * Sauvola core) on a synthetic 1280x720 frame. The scale factor is a guess at JS→WASM-SIMD speed-up
 * Only used when the engine has no se_bench_tier (comparator backends). Scale calibrated against se_bench_tier.
 */
export function createJsTierBench(width = 1280, height = 720): TierBenchImpl {
  let src = new Uint8Array(0);
  let half = new Uint8Array(0);
  let integral = new Uint32Array(0);
  let out = new Uint8Array(0);
  const hw = width >> 1;
  const hh = height >> 1;
  return {
    name: 'js-placeholder',
    scaleToEngine: 1.56, // calibrated: se_bench_tier 12.6 ms / this bench 8.07 ms raw (node 20, desktop i7)
    setup() {
      src = new Uint8Array(width * height);
      let s = 0x12345678;
      for (let i = 0; i < src.length; i++) {
        s ^= s << 13; s ^= s >>> 17; s ^= s << 5;
        src[i] = (s >>> 24) & 0xff;
      }
      half = new Uint8Array(hw * hh);
      integral = new Uint32Array((hw + 1) * (hh + 1));
      out = new Uint8Array(hw * hh);
    },
    iterate() {
      for (let y = 0; y < hh; y++) {
        const r0 = 2 * y * width;
        const r1 = r0 + width;
        for (let x = 0; x < hw; x++) {
          const i = 2 * x;
          half[y * hw + x] = (src[r0 + i]! + src[r0 + i + 1]! + src[r1 + i]! + src[r1 + i + 1]! + 2) >> 2;
        }
      }
      const iw = hw + 1;
      for (let y = 0; y < hh; y++) {
        let row = 0;
        for (let x = 0; x < hw; x++) {
          row += half[y * hw + x]!;
          integral[(y + 1) * iw + x + 1] = integral[y * iw + x + 1]! + row;
        }
      }
      const r = 7;
      let acc = 0;
      for (let y = 0; y < hh; y++) {
        const y0 = Math.max(0, y - r);
        const y1 = Math.min(hh, y + r + 1);
        for (let x = 0; x < hw; x++) {
          const x0 = Math.max(0, x - r);
          const x1 = Math.min(hw, x + r + 1);
          const sum = integral[y1 * iw + x1]! - integral[y0 * iw + x1]! - integral[y1 * iw + x0]! + integral[y0 * iw + x0]!;
          const mean = sum / ((y1 - y0) * (x1 - x0));
          const v = half[y * hw + x]! > mean * 0.9 ? 255 : 0;
          out[y * hw + x] = v;
          acc += v;
        }
      }
      return acc;
    },
  };
}

export interface TierBenchResult {
  benchMs: number;
  rawMs: number;
  iterations: number;
  impl: string;
}

/**
 * Runs up to maxIterations (default 20) iterations, stopping early when the time budget is spent.
 * Reports the median iteration time, scaled to engine ms. One warm-up iteration is not counted.
 */
export function runTierBench(
  impl: TierBenchImpl = createJsTierBench(),
  opts: { maxIterations?: number; budgetMs?: number; now?: () => number } = {},
): TierBenchResult {
  const now = opts.now ?? (() => performance.now());
  const maxIt = opts.maxIterations ?? 20;
  const budget = opts.budgetMs ?? 180;
  impl.setup();
  const t0 = now();
  impl.iterate();
  const samples: number[] = [];
  let sink = 0;
  while (samples.length < maxIt && now() - t0 < budget) {
    const a = now();
    sink += impl.iterate();
    samples.push(now() - a);
  }
  if (samples.length === 0) samples.push(now() - t0);
  samples.sort((a, b) => a - b);
  const raw = samples[samples.length >> 1]!;
  void sink;
  return { benchMs: raw * impl.scaleToEngine, rawMs: raw, iterations: samples.length, impl: impl.name };
}

// ---- localStorage cache (main thread only; the key includes the UA so a browser update re-benches) ----

export interface StorageLike {
  getItem(k: string): string | null;
  setItem(k: string, v: string): void;
  removeItem(k: string): void;
}

// v2: the engine's se_bench_tier (ABI 2) replaced the JS placeholder, so cached v1 tiers are re-benched.
// v3: a fast bench now beats the core-count rule (iPhones report 4 cores and were cached as 'low').
const CACHE_KEY = 'wse.tier.v3';

export interface CachedTier { tier: Tier; benchMs: number; ua: string; at: number }

export function readCachedTier(storage: StorageLike | undefined, ua: string, maxAgeMs = 7 * 24 * 3600e3, nowMs = Date.now()): CachedTier | null {
  if (!storage) return null;
  try {
    const raw = storage.getItem(CACHE_KEY);
    if (!raw) return null;
    const v = JSON.parse(raw) as Partial<CachedTier>;
    if (v.ua !== ua || (v.tier !== 'low' && v.tier !== 'mid' && v.tier !== 'high')) return null;
    if (typeof v.at !== 'number' || nowMs - v.at > maxAgeMs) return null;
    return v as CachedTier;
  } catch {
    return null;
  }
}

export function writeCachedTier(storage: StorageLike | undefined, entry: CachedTier): void {
  try {
    storage?.setItem(CACHE_KEY, JSON.stringify(entry));
  } catch {
    /* quota / privacy mode */
  }
}

export function safeLocalStorage(): StorageLike | undefined {
  try {
    const s = (globalThis as { localStorage?: StorageLike }).localStorage;
    return s ?? undefined;
  } catch {
    return undefined;
  }
}
