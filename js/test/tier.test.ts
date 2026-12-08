import { describe, expect, it } from 'vitest';
import { classifyTier, createJsTierBench, readCachedTier, runTierBench, writeCachedTier, type StorageLike } from '../src/tier';

const mem = (): StorageLike & { m: Map<string, string> } => {
  const m = new Map<string, string>();
  return { m, getItem: (k) => m.get(k) ?? null, setItem: (k, v) => void m.set(k, v), removeItem: (k) => void m.delete(k) };
};

describe('tier', () => {
  it('classifies per docs/03 table', () => {
    expect(classifyTier(60, 8)).toBe('low');
    expect(classifyTier(30, 8)).toBe('mid');
    expect(classifyTier(8, 8)).toBe('high');
    // <= 4 cores is low only when the bench is not fast: WebKit reports 4 cores on a 6-core iPhone.
    expect(classifyTier(8, 4)).toBe('high');
    expect(classifyTier(30, 4)).toBe('low');
    expect(classifyTier(19.9, 2)).toBe('high');
    expect(classifyTier(NaN, 8)).toBe('low');
    expect(classifyTier(12.6, 8)).toBe('high'); // desktop i7 se_bench_tier;
    expect(classifyTier(45, 8)).toBe('mid');
    expect(classifyTier(20, 8)).toBe('mid');
  });
  it('runTierBench takes the median and scales; stops at the budget', () => {
    let t = 0;
    const times = [5, 10, 20, 30, 40];
    let i = 0;
    const impl = { name: 'fake', scaleToEngine: 0.5, setup() {}, iterate() { t += times[i++ % times.length]!; return 1; } };
    const r = runTierBench(impl, { maxIterations: 5, budgetMs: 1e9, now: () => t });
    expect(r.iterations).toBe(5);
    // warm-up consumed times[0]; samples = 10,20,30,40,5 → sorted median 20
    expect(r.rawMs).toBe(20);
    expect(r.benchMs).toBe(10);
    t = 0; i = 0;
    const r2 = runTierBench(impl, { maxIterations: 20, budgetMs: 50, now: () => t });
    expect(r2.iterations).toBeLessThan(20);
  });
  it('JS placeholder kernel runs and is deterministic', () => {
    const b = createJsTierBench(64, 48);
    b.setup();
    expect(b.iterate()).toBe(b.iterate());
  });
  it('ignores tiers cached under older keys (v1 JS bench, v2 core rule)', () => {
    const s = mem();
    s.m.set('wse.tier.v1', JSON.stringify({ tier: 'high', benchMs: 5, ua: 'UA1', at: 1000 }));
    s.m.set('wse.tier.v2', JSON.stringify({ tier: 'low', benchMs: 8, ua: 'UA1', at: 1000 }));
    expect(readCachedTier(s, 'UA1', 1e9, 2000)).toBeNull();
    writeCachedTier(s, { tier: 'low', benchMs: 40, ua: 'UA1', at: 1000 });
    expect(s.m.has('wse.tier.v3')).toBe(true);
    expect(readCachedTier(s, 'UA1', 1e9, 2000)?.tier).toBe('low');
  });
  it('cache is keyed by UA and expires', () => {
    const s = mem();
    writeCachedTier(s, { tier: 'mid', benchMs: 18, ua: 'UA1', at: 1000 });
    expect(readCachedTier(s, 'UA1', 1e9, 2000)?.tier).toBe('mid');
    expect(readCachedTier(s, 'UA2', 1e9, 2000)).toBeNull();
    expect(readCachedTier(s, 'UA1', 500, 2000)).toBeNull();
    s.m.set('wse.tier.v3', '{bad');
    expect(readCachedTier(s, 'UA1')).toBeNull();
    expect(readCachedTier(undefined, 'UA1')).toBeNull();
  });
});
