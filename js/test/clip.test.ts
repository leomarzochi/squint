import { describe, expect, it } from 'vitest';
import { ClipWriter, decodeClip, decodeSeclip, decodeY4m, isSeclip } from '../src/clip';

describe('seclip', () => {
  it('round-trips frames, timestamps and metadata', () => {
    const w = new ClipWriter({ source: 'test', tags: ['dim'], expected: [{ symbology: 'qr', text: 'hi' }] });
    for (let i = 0; i < 3; i++) w.addFrame(new Uint8Array(6 * 4).fill(i * 10), 6, 4, 1000 + i * 33.3);
    expect(w.addFrame(new Uint8Array(4), 2, 2, 2000)).toBe(false);
    const bytes = w.toBytes();
    expect(isSeclip(bytes)).toBe(true);
    const hdrLen = new DataView(bytes.buffer).getUint32(8, true);
    expect((12 + hdrLen) % 8).toBe(0);
    const c = decodeSeclip(bytes);
    expect(c.header.frameCount).toBe(3);
    expect(c.header.width).toBe(6);
    expect(c.header.tags).toEqual(['dim']);
    expect(c.header.expected?.[0]?.text).toBe('hi');
    expect(c.header.timestampsMs).toEqual([0, 33.3, 66.6]);
    expect(c.header.fps).toBeCloseTo(30.03, 1);
    expect(c.frame(2)[0]).toBe(20);
    expect(() => c.frame(3)).toThrow();
  });
  it('tolerates truncated files', () => {
    const w = new ClipWriter({ source: 't' });
    for (let i = 0; i < 4; i++) w.addFrame(new Uint8Array(16), 4, 4, i * 10);
    const b = w.toBytes();
    expect(decodeSeclip(b.subarray(0, b.length - 10)).header.frameCount).toBe(3);
  });
  it('reads y4m (420 and mono), Y plane only', () => {
    const W = 4, H = 2;
    const hdr = new TextEncoder().encode(`YUV4MPEG2 W${W} H${H} F15:1 Ip A1:1 C420jpeg\n`);
    const fr = (v: number) => [...new TextEncoder().encode('FRAME\n'), ...new Array(W * H).fill(v), ...new Array(2 * 2 * 1).fill(128)];
    const buf = new Uint8Array([...hdr, ...fr(7), ...fr(9)]);
    const c = decodeY4m(buf);
    expect(c.header.frameCount).toBe(2);
    expect(c.header.fps).toBe(15);
    expect(c.frame(1)[0]).toBe(9);
    expect(c.header.timestampsMs[1]).toBeCloseTo(66.67, 1);
    const mono = new Uint8Array([...new TextEncoder().encode(`YUV4MPEG2 W2 H2 F30:1 Cmono\nFRAME\n`), 1, 2, 3, 4]);
    expect(decodeClip(mono).frame(0)).toEqual(new Uint8Array([1, 2, 3, 4]));
  });
});
