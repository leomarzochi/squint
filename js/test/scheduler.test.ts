import { afterEach, describe, expect, it, vi } from 'vitest';
import { FrameSource, type OutgoingFrame } from '../src/frame-source';
import { resizeY } from '../src/luma';
import { defaultMaxFps, ProcessScheduler } from '../src/scheduler';
import { resolveEngineConfig } from '../src/scanner';

describe('ProcessScheduler', () => {
  const opts = { maxFps: 20, idleFps: 8, idleAfterMs: 1000 };

  it('starts active and caps start-to-start spacing at maxFps', () => {
    const s = new ProcessScheduler(opts, 0);
    expect(s.state(0)).toBe('active');
    s.onStart(0);
    expect(s.holdMs(10)).toBeCloseTo(40); // 50 ms spacing at 20 fps
    expect(s.holdMs(60)).toBe(0); // the engine was slower than the cap: go at once
  });

  it('drops to idleFps after idleAfterMs without candidates and wakes on a candidate', () => {
    const s = new ProcessScheduler(opts, 0);
    s.onResult(100, { candidates: 0, tracks: 0, results: 0 });
    expect(s.state(900)).toBe('active');
    expect(s.state(1000)).toBe('idle');
    expect(s.rate(1000)).toBe(8);
    s.onStart(1000);
    expect(s.holdMs(1010)).toBeCloseTo(115); // 125 ms spacing at 8 fps
    s.onResult(1020, { candidates: 1 });
    expect(s.state(1020)).toBe('active');
    expect(s.holdMs(1020)).toBeCloseTo(30); // back to 50 ms spacing
    s.onResult(1500, { tracks: 1 });
    expect(s.state(2400)).toBe('active');
    s.onResult(2450, { results: 1 });
    expect(s.state(3400)).toBe('active');
    expect(s.state(3450)).toBe('idle');
  });

  it('0 means uncapped / no duty cycling; idle never exceeds the cap', () => {
    const u = new ProcessScheduler({ maxFps: 0, idleFps: 0, idleAfterMs: 1000 }, 0);
    u.onStart(0);
    expect(u.holdMs(1)).toBe(0);
    expect(u.state(1e6)).toBe('active');
    const low = new ProcessScheduler({ maxFps: 5, idleFps: 8, idleAfterMs: 100 }, 0);
    expect(low.rate(500)).toBe(5);
    const noCap = new ProcessScheduler({ maxFps: 0, idleFps: 8, idleAfterMs: 100 }, 0);
    expect(noCap.rate(0)).toBe(0);
    expect(noCap.rate(500)).toBe(8);
  });

  it('wake() forces the active rate (resume / config change)', () => {
    const s = new ProcessScheduler(opts, 0);
    expect(s.state(5000)).toBe('idle');
    s.wake(5000);
    expect(s.state(5000)).toBe('active');
  });

  it('default cap: 20 fps on phones and tablets, 30 on desktops; engine config carries it', () => {
    expect(defaultMaxFps({ userAgent: 'Mozilla/5.0 (iPhone; CPU iPhone OS 18_0 like Mac OS X) AppleWebKit/605.1.15 Mobile/15E148' })).toBe(20);
    expect(defaultMaxFps({ userAgent: 'Mozilla/5.0 (Linux; Android 14) Chrome/131 Mobile Safari/537.36' })).toBe(20);
    expect(defaultMaxFps({ userAgent: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/605.1.15 Safari/605.1.15', maxTouchPoints: 5 })).toBe(20); // iPadOS
    expect(defaultMaxFps({ userAgent: 'Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) Chrome/131', maxTouchPoints: 0 })).toBe(30);
    const e = resolveEngineConfig({ symbologies: ['qr'], power: { maxFps: 15, idleFps: 0 } });
    expect(e.rate).toEqual({ maxFps: 15, idleFps: 0, idleAfterMs: 1000 });
    expect(e.resolution).toBe(720);
    expect(resolveEngineConfig({ symbologies: ['qr'], resolution: 1080 }).resolution).toBe(1080);
  });
});

describe('resizeY', () => {
  it('downscales a gradient and keeps flat areas exact', () => {
    const sw = 12, sh = 6;
    const src = new Uint8Array(sw * sh).fill(90);
    const dst = new Uint8Array(8 * 4);
    resizeY(src, sw, sh, sw, dst, 8, 4);
    expect([...dst].every((v) => v === 90)).toBe(true);
    const g = new Uint8Array(sw * sh);
    for (let y = 0; y < sh; y++) for (let x = 0; x < sw; x++) g[y * sw + x] = x * 20;
    const out = new Uint8Array(16 * 4); // dst stride 16 > width 8
    resizeY(g, sw, sh, sw, out, 8, 4, 16);
    const row = [...out.subarray(16, 24)];
    for (let i = 1; i < row.length; i++) expect(row[i]!).toBeGreaterThan(row[i - 1]!);
    expect(row[0]!).toBeGreaterThanOrEqual(0);
    expect(row[7]!).toBeLessThanOrEqual(220);
    expect(out[8]).toBe(0); // padding untouched
  });
});

// ---- FrameSource honours the worker's holdMs ----
class FakeFrame {
  static open = 0;
  closed = false;
  visibleRect = { x: 0, y: 0, width: 64, height: 48 };
  displayWidth = 64; displayHeight = 48;
  constructor() { FakeFrame.open++; }
  close() { if (!this.closed) { this.closed = true; FakeFrame.open--; } }
}

afterEach(() => { vi.unstubAllGlobals(); vi.useRealTimers(); FakeFrame.open = 0; });

describe('FrameSource rate cap', () => {
  it('holds the next frame for holdMs, counts skipped frames as throttled (not dropped), then sends the newest', async () => {
    let i = 0;
    const reader = {
      read: async () => {
        await new Promise((r) => setTimeout(r, 1));
        return i++ < 1000 ? { done: false, value: new FakeFrame() } : { done: true };
      },
      cancel: async () => {}, releaseLock: () => {},
    };
    vi.stubGlobal('MediaStreamTrackProcessor', function () { return { readable: { getReader: () => reader } }; });
    let t = 0;
    const sent: OutgoingFrame[] = [];
    const src = new FrameSource({ track: {} as MediaStreamTrack, mode: 'mstp', now: () => t, send: (f) => void sent.push(f) });
    src.start();
    await vi.waitFor(() => expect(sent.length).toBe(1));
    (sent[0]!.frame as unknown as FakeFrame).close();
    const droppedBefore = src.dropped; // frames replaced while the first one was in flight (congestion)
    src.onProcessed(sent[0]!.id, 40); // worker: wait 40 ms (rate cap)
    await new Promise((r) => setTimeout(r, 15));
    expect(sent.length).toBe(1); // still held
    expect(src.throttled).toBeGreaterThan(0);
    expect(src.dropped).toBe(droppedBefore);
    t = 1000; // the hold expired
    await vi.waitFor(() => expect(sent.length).toBe(2), { timeout: 200 });
    (sent[1]!.frame as unknown as FakeFrame).close();
    src.stop();
    expect(FakeFrame.open).toBe(0);
  });
});
