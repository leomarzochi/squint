// JS pixel helpers used by the worker until the engine exposes its own converter (docs/03: Y = (77R + 150G + 29B) >> 8).

/** RGBA/RGBX → Y8. `stride` is in bytes of the source row (default w*4). */
export function rgbaToY(src: Uint8Array | Uint8ClampedArray, dst: Uint8Array, w: number, h: number, stride = w * 4, bgr = false, dstStride = w): void {
  const ri = bgr ? 2 : 0;
  const bi = bgr ? 0 : 2;
  for (let y = 0; y < h; y++) {
    let s = y * stride;
    let d = y * dstStride;
    const end = d + w;
    while (d < end) {
      dst[d++] = (77 * src[s + ri]! + 150 * src[s + 1]! + 29 * src[s + bi]!) >> 8;
      s += 4;
    }
  }
}

/** Y8 → opaque grey RGBA (for comparator backends and the fake camera). */
export function yToRgba(src: Uint8Array, dst: Uint8Array | Uint8ClampedArray, n: number): void {
  // Write 32-bit words when aligned (≈4x faster than byte writes).
  if (dst.byteOffset % 4 === 0 && dst.byteLength >= n * 4) {
    const u32 = new Uint32Array(dst.buffer, dst.byteOffset, n);
    const le = LITTLE_ENDIAN;
    for (let i = 0; i < n; i++) {
      const v = src[i]!;
      u32[i] = le ? (0xff000000 | (v << 16) | (v << 8) | v) >>> 0 : ((v << 24) | (v << 16) | (v << 8) | 0xff) >>> 0;
    }
    return;
  }
  for (let i = 0, o = 0; i < n; i++, o += 4) {
    const v = src[i]!;
    dst[o] = v; dst[o + 1] = v; dst[o + 2] = v; dst[o + 3] = 255;
  }
}

const LITTLE_ENDIAN = new Uint8Array(new Uint32Array([1]).buffer)[0] === 1;

export interface JsFrameStats {
  meanLuma: number;
  /** Fraction of sampled pixels >= 250. */
  saturatedRatio: number;
  /** Rough noise sigma from the 1-D second difference (Immerkaer-style), in grey levels. */
  noiseSigma: number;
  /** 0..1: mean absolute horizontal gradient / 64, clamped. Placeholder until the engine reports its own. */
  sharpness: number;
}

/** Subsampled stats (every `step`-th pixel and row): ~1 ms for 720p at step 4 on a low-end phone. */
export function computeStats(y8: Uint8Array, w: number, h: number, step = 4, roi?: { x0: number; y0: number; x1: number; y1: number }, stride = w): JsFrameStats {
  const x0 = Math.max(1, roi?.x0 ?? 1);
  const x1 = Math.min(w - 1, roi?.x1 ?? w - 1);
  const y0 = Math.max(0, roi?.y0 ?? 0);
  const y1 = Math.min(h, roi?.y1 ?? h);
  let n = 0, sum = 0, sat = 0, grad = 0, lap = 0;
  for (let y = y0; y < y1; y += step) {
    const r = y * stride;
    for (let x = x0; x < x1; x += step) {
      const c = y8[r + x]!;
      const l = y8[r + x - 1]!;
      const rr = y8[r + x + 1]!;
      sum += c;
      if (c >= 250) sat++;
      grad += Math.abs(rr - l);
      lap += Math.abs(l - 2 * c + rr);
      n++;
    }
  }
  if (n === 0) return { meanLuma: 0, saturatedRatio: 0, noiseSigma: 0, sharpness: 0 };
  // For pure Gaussian noise E|l - 2c + r| = sigma * sqrt(6) * sqrt(2/pi).
  const noiseSigma = (lap / n) / (Math.sqrt(6) * Math.sqrt(2 / Math.PI));
  return {
    meanLuma: sum / n,
    saturatedRatio: sat / n,
    noiseSigma,
    sharpness: Math.min(1, grad / n / 64),
  };
}

/** Normalized ROI → integer pixel rect clamped to the frame (even-aligned for chroma-subsampled copies). */
export function roiToPixels(roi: { x: number; y: number; width: number; height: number } | null | undefined, w: number, h: number): { x: number; y: number; w: number; h: number } {
  if (!roi || roi.width <= 0 || roi.height <= 0) return { x: 0, y: 0, w, h };
  const x = Math.max(0, Math.min(w - 2, Math.floor(roi.x * w))) & ~1;
  const y = Math.max(0, Math.min(h - 2, Math.floor(roi.y * h))) & ~1;
  const rw = Math.max(2, Math.min(w - x, Math.round(roi.width * w))) & ~1;
  const rh = Math.max(2, Math.min(h - y, Math.round(roi.height * h))) & ~1;
  return { x, y, w: rw, h: rh };
}

/** Copy a sub-rectangle of a Y8 image into a tightly packed buffer. */
export function cropY(src: Uint8Array, w: number, rect: { x: number; y: number; w: number; h: number }, dst: Uint8Array): void {
  for (let row = 0; row < rect.h; row++) {
    const s = (rect.y + row) * w + rect.x;
    dst.set(src.subarray(s, s + rect.w), row * rect.w);
  }
}

/** Copy a tightly packed Y8 image into a strided buffer (one set() when stride == w). */
export function copyYStrided(src: Uint8Array, w: number, h: number, dst: Uint8Array, dstStride: number): void {
  if (dstStride === w) {
    dst.set(src.subarray(0, w * h));
    return;
  }
  for (let r = 0; r < h; r++) dst.set(src.subarray(r * w, r * w + w), r * dstStride);
}

/** Strided Y8 → new tightly packed copy. */
export function packY(src: Uint8Array, w: number, h: number, stride: number): Uint8Array {
  const out = new Uint8Array(w * h);
  if (stride === w) out.set(src.subarray(0, w * h));
  else for (let r = 0; r < h; r++) out.set(src.subarray(r * stride, r * stride + w), r * w);
  return out;
}

/**
 * Bilinear Y8 resize (downscale) with 16.16 fixed point. Used when the camera delivers more pixels than the
 * processing resolution (e.g. 1920x1080 when 1280x720 was asked for): a Y-plane copy plus this resize is
 * much cheaper than a GPU readback.
 */
export function resizeY(src: Uint8Array, sw: number, sh: number, sstride: number, dst: Uint8Array, dw: number, dh: number, dstride = dw): void {
  const fx = Math.floor((sw << 16) / dw);
  const fy = Math.floor((sh << 16) / dh);
  for (let y = 0; y < dh; y++) {
    const syf = Math.max(0, ((y * fy + (fy >> 1)) >> 0) - 32768);
    const sy = Math.min(sh - 1, syf >>> 16);
    const sy1 = Math.min(sh - 1, sy + 1);
    const wy = (syf >>> 8) & 0xff;
    const r0 = sy * sstride, r1 = sy1 * sstride;
    let d = y * dstride;
    for (let x = 0; x < dw; x++) {
      const sxf = Math.max(0, x * fx + (fx >> 1) - 32768);
      const sx = Math.min(sw - 1, sxf >>> 16);
      const sx1 = Math.min(sw - 1, sx + 1);
      const wx = (sxf >>> 8) & 0xff;
      const top = src[r0 + sx]! * (256 - wx) + src[r0 + sx1]! * wx;
      const bot = src[r1 + sx]! * (256 - wx) + src[r1 + sx1]! * wx;
      dst[d++] = (top * (256 - wy) + bot * wy + 32768) >> 16;
    }
  }
}
