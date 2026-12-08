import { afterEach, describe, expect, it, vi } from 'vitest';
import { FrameSource, type OutgoingFrame } from '../src/frame-source';

class FakeFrame {
  static open = 0;
  closed = false;
  visibleRect = { x: 0, y: 0, width: 64, height: 48 };
  displayWidth = 64; displayHeight = 48;
  constructor() { FakeFrame.open++; }
  close() { if (!this.closed) { this.closed = true; FakeFrame.open--; } }
}

function installMstp(n: number) {
  let i = 0;
  let cancelled = false;
  const reader = {
    read: async () => {
      await new Promise((r) => setTimeout(r, 0));
      if (cancelled || i >= n) return { done: true };
      i++;
      return { done: false, value: new FakeFrame() };
    },
    cancel: async () => { cancelled = true; },
    releaseLock: () => {},
  };
  vi.stubGlobal('MediaStreamTrackProcessor', function (this: unknown) { return { readable: { getReader: () => reader } }; });
}

afterEach(() => { vi.unstubAllGlobals(); FakeFrame.open = 0; });

describe('FrameSource (MSTP)', () => {
  it('keeps 1 frame in flight + the newest pending, drops + closes the rest, never leaks', async () => {
    installMstp(10);
    const sent: OutgoingFrame[] = [];
    const src = new FrameSource({ track: {} as MediaStreamTrack, mode: 'mstp', send: (f) => void sent.push(f) });
    src.start();
    await vi.waitFor(() => expect(src.dropped).toBe(8), { timeout: 2000 });
    // nobody answered: only the first frame went out; frame 10 waits as pending
    expect(sent).toHaveLength(1);
    expect(sent[0]!.path).toBe('mstp');
    // the worker owns (and will close) the in-flight frame; all dropped ones are closed
    expect(FakeFrame.open).toBe(2);
    (sent[0]!.frame as unknown as FakeFrame).close();
    // the answer sends the pending (newest) frame immediately, without waiting for the camera
    src.onProcessed(sent[0]!.id);
    expect(sent).toHaveLength(2);
    (sent[1]!.frame as unknown as FakeFrame).close();
    expect(FakeFrame.open).toBe(0);
    src.stop();
  });

  it('stop and pause close the pending frame', async () => {
    installMstp(3);
    const sent: OutgoingFrame[] = [];
    const src = new FrameSource({ track: {} as MediaStreamTrack, mode: 'mstp', send: (f) => void sent.push(f) });
    src.start();
    await vi.waitFor(() => expect(FakeFrame.open).toBe(2), { timeout: 2000 });
    src.pause();
    expect(FakeFrame.open).toBe(1);
    (sent[0]!.frame as unknown as FakeFrame).close();
    src.stop();
    expect(FakeFrame.open).toBe(0);
  });

  it('sends the next frame after processed; closes frames when send throws or after stop', async () => {
    installMstp(6);
    const sent: OutgoingFrame[] = [];
    let fail = false;
    const src = new FrameSource({
      track: {} as MediaStreamTrack, mode: 'mstp',
      send: (f) => { if (fail) throw new Error('postMessage failed'); sent.push(f); src.onProcessed(f.id); (f.frame as unknown as FakeFrame).close(); },
    });
    src.start();
    await new Promise((r) => setTimeout(r, 5));
    fail = true;
    await new Promise((r) => setTimeout(r, 20));
    expect(sent.length).toBeGreaterThan(0);
    expect(sent.map((s) => s.id)).toEqual(sent.map((_, i) => i + 1));
    expect(src.dropped).toBe(0);
    expect(FakeFrame.open).toBe(0);
    src.stop();
  });

  it('expires a stuck in-flight frame after the timeout', async () => {
    installMstp(3);
    let t = 0;
    const sent: OutgoingFrame[] = [];
    const src = new FrameSource({ track: {} as MediaStreamTrack, mode: 'mstp', now: () => (t += 1500), send: (f) => void sent.push(f) });
    src.start();
    await vi.waitFor(() => expect(sent.length).toBe(2), { timeout: 2000 });
  });

  it('paused frames are closed, not counted as drops', async () => {
    installMstp(4);
    const src = new FrameSource({ track: {} as MediaStreamTrack, mode: 'mstp', send: () => { throw new Error('should not send'); } });
    src.pause();
    src.start();
    await vi.waitFor(() => expect(FakeFrame.open).toBe(0), { timeout: 2000 });
    await new Promise((r) => setTimeout(r, 30));
    expect(src.dropped).toBe(0);
    expect(FakeFrame.open).toBe(0);
  });
});
