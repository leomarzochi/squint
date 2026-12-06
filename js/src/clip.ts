// .seclip clip format (spec: bench/web/CLIP_FORMAT.md) and a .y4m reader.
//   bytes 0..7   ASCII "SECLIP01"
//   bytes 8..11  uint32 LE  N = header length in bytes (JSON, UTF-8, space-padded so 12+N is a multiple of 8)
//   bytes 12..   header JSON
//   then frameCount Y8 frames of width*height bytes each, concatenated (stride = width).

export const SECLIP_MAGIC = 'SECLIP01';

export interface ClipExpected { symbology: 'qr' | 'code128'; text: string }

export interface ClipHeader {
  format: 'seclip';
  version: 1;
  width: number;
  height: number;
  pixelFormat: 'Y8';
  frameCount: number;
  /** Nominal fps (frameCount-1) / duration; replay uses timestampsMs. */
  fps: number;
  /** Per-frame capture time, ms, relative to the first frame (first = 0). */
  timestampsMs: number[];
  createdAt: string;
  source: string;
  device?: Record<string, unknown>;
  /** Condition tags from docs/07 (e.g. "dim", "glare", "motion", "small"). */
  tags: string[];
  notes?: string;
  /** Ground truth, if known. */
  expected?: ClipExpected[];
  [k: string]: unknown;
}

export interface ClipData {
  header: ClipHeader;
  /** Y8 view of frame i (no copy). */
  frame(i: number): Uint8Array;
}

const te = new TextEncoder();
const td = new TextDecoder();

export function encodeHeader(h: ClipHeader): Uint8Array {
  let json = te.encode(JSON.stringify(h));
  const pad = (8 - ((12 + json.length) % 8)) % 8;
  const out = new Uint8Array(12 + json.length + pad);
  out.set(te.encode(SECLIP_MAGIC), 0);
  new DataView(out.buffer).setUint32(8, json.length + pad, true);
  out.set(json, 12);
  out.fill(0x20, 12 + json.length);
  json = new Uint8Array(0);
  return out;
}

/** Builds a .seclip from frames; memory-friendly in browsers (Blob parts). */
export class ClipWriter {
  private frames: Uint8Array[] = [];
  private ts: number[] = [];
  private t0 = NaN;
  width = 0;
  height = 0;

  constructor(private meta: Partial<ClipHeader> & { source: string }) {}

  get frameCount(): number { return this.frames.length; }
  get durationMs(): number { return this.ts.length ? this.ts[this.ts.length - 1]! : 0; }
  get bytes(): number { return this.frames.length * this.width * this.height; }

  /** Returns false (frame ignored) if the size differs from the first frame. */
  addFrame(y: Uint8Array, w: number, h: number, tsMs: number): boolean {
    if (this.frames.length === 0) {
      this.width = w;
      this.height = h;
      this.t0 = tsMs;
    } else if (w !== this.width || h !== this.height) {
      return false;
    }
    this.frames.push(y.length === w * h ? y : y.slice(0, w * h));
    this.ts.push(Math.round((tsMs - this.t0) * 1000) / 1000);
    return true;
  }

  header(): ClipHeader {
    const n = this.frames.length;
    const dur = n > 1 ? this.ts[n - 1]! : 0;
    return {
      tags: [],
      ...this.meta,
      format: 'seclip',
      version: 1,
      width: this.width,
      height: this.height,
      pixelFormat: 'Y8',
      frameCount: n,
      fps: n > 1 && dur > 0 ? Math.round(((n - 1) * 1000 / dur) * 100) / 100 : 0,
      timestampsMs: this.ts.slice(),
      createdAt: this.meta.createdAt ?? new Date().toISOString(),
    } as ClipHeader;
  }

  parts(): Uint8Array[] { return [encodeHeader(this.header()), ...this.frames]; }

  toBytes(): Uint8Array {
    const parts = this.parts();
    const out = new Uint8Array(parts.reduce((a, p) => a + p.length, 0));
    let o = 0;
    for (const p of parts) { out.set(p, o); o += p.length; }
    return out;
  }

  toBlob(): Blob {
    return new Blob(this.parts() as BlobPart[], { type: 'application/octet-stream' });
  }
}

export function isSeclip(buf: ArrayBuffer | Uint8Array): boolean {
  const u = buf instanceof Uint8Array ? buf : new Uint8Array(buf);
  return u.length >= 12 && td.decode(u.subarray(0, 8)) === SECLIP_MAGIC;
}

export function decodeSeclip(input: ArrayBuffer | Uint8Array): ClipData {
  const u = input instanceof Uint8Array ? input : new Uint8Array(input);
  if (!isSeclip(u)) throw new Error('not a .seclip file (bad magic)');
  const n = new DataView(u.buffer, u.byteOffset, u.byteLength).getUint32(8, true);
  const header = JSON.parse(td.decode(u.subarray(12, 12 + n))) as ClipHeader;
  if (header.format !== 'seclip' || header.version !== 1 || header.pixelFormat !== 'Y8') throw new Error('unsupported seclip header');
  const fb = header.width * header.height;
  const start = 12 + n;
  const avail = Math.floor((u.length - start) / fb);
  if (avail < header.frameCount) header.frameCount = avail; // truncated file: keep what is there
  if (header.timestampsMs.length < header.frameCount) {
    const dt = 1000 / (header.fps || 30);
    for (let i = header.timestampsMs.length; i < header.frameCount; i++) header.timestampsMs.push(i * dt);
  }
  return {
    header,
    frame(i: number) {
      if (i < 0 || i >= header.frameCount) throw new RangeError(`frame ${i} out of range`);
      return u.subarray(start + i * fb, start + (i + 1) * fb);
    },
  };
}

/** YUV4MPEG2 reader: uses the Y plane only. Supports C420*, C422, C444, Cmono; F<num>:<den>. */
export function decodeY4m(input: ArrayBuffer | Uint8Array, name = 'clip.y4m'): ClipData {
  const u = input instanceof Uint8Array ? input : new Uint8Array(input);
  const nl = u.indexOf(0x0a);
  if (nl < 0) throw new Error('bad y4m header');
  const line = td.decode(u.subarray(0, nl));
  if (!line.startsWith('YUV4MPEG2')) throw new Error('not a y4m file');
  let w = 0, h = 0, fpsN = 30, fpsD = 1, cs = '420';
  for (const tok of line.split(' ').slice(1)) {
    const k = tok[0], v = tok.slice(1);
    if (k === 'W') w = Number(v);
    else if (k === 'H') h = Number(v);
    else if (k === 'F') { const [a, b] = v.split(':'); fpsN = Number(a); fpsD = Number(b) || 1; }
    else if (k === 'C') cs = v;
  }
  if (!w || !h) throw new Error('y4m: missing W/H');
  const cw = Math.ceil(w / 2), ch = Math.ceil(h / 2);
  const chroma = cs.startsWith('mono') ? 0 : cs.startsWith('444') ? 2 * w * h : cs.startsWith('422') ? 2 * cw * h : 2 * cw * ch;
  if (/p1\d|p9/.test(cs)) throw new Error(`y4m: high bit depth ${cs} not supported`);
  const frameBytes = w * h + chroma;
  const offsets: number[] = [];
  let o = nl + 1;
  while (o + 5 < u.length) {
    if (td.decode(u.subarray(o, o + 5)) !== 'FRAME') throw new Error(`y4m: bad frame marker at ${o}`);
    const e = u.indexOf(0x0a, o);
    if (e < 0) break;
    const y0 = e + 1;
    if (y0 + frameBytes > u.length) break;
    offsets.push(y0);
    o = y0 + frameBytes;
  }
  const fps = fpsN / fpsD;
  const header: ClipHeader = {
    format: 'seclip', version: 1, width: w, height: h, pixelFormat: 'Y8', frameCount: offsets.length, fps,
    timestampsMs: offsets.map((_, i) => (i * 1000) / fps), createdAt: '', source: `y4m:${name}`, tags: [],
  };
  return { header, frame: (i) => u.subarray(offsets[i]!, offsets[i]! + w * h) };
}

export function decodeClip(input: ArrayBuffer | Uint8Array, name = ''): ClipData {
  return isSeclip(input) ? decodeSeclip(input) : decodeY4m(input, name);
}
