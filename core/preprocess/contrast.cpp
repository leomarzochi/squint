#include <cmath>
#include <cstring>

#include "preprocess/preprocess.h"
#include "simd/simd.h"

namespace se {

void stretchLut(uint8_t lo, uint8_t hi, uint8_t lut[256]) {
  if (hi <= lo) {
    for (int i = 0; i < 256; ++i) lut[i] = static_cast<uint8_t>(i);
    return;
  }
  const int range = hi - lo;
  for (int i = 0; i < 256; ++i) {
    int v = i <= lo ? 0 : (i >= hi ? 255 : ((i - lo) * 255 + range / 2) / range);
    lut[i] = static_cast<uint8_t>(v);
  }
}

void percentileStretch(const ImageView& src, const ImageView& dst, float pLo, float pHi, uint8_t* outLo,
                       uint8_t* outHi) {
  uint32_t hist[256];
  histogram256(src, hist);
  const uint32_t total = static_cast<uint32_t>(src.w) * src.h;
  uint8_t lo = histPercentile(hist, total, pLo), hi = histPercentile(hist, total, pHi);
  uint8_t lut[256];
  stretchLut(lo, hi, lut);
  applyLut(src, dst, lut);
  if (outLo) *outLo = lo;
  if (outHi) *outHi = hi;
}

void gammaLut(float gamma, uint8_t lut[256]) {
  if (!(gamma > 0)) gamma = 1;
  for (int i = 0; i < 256; ++i) {
    double v = 255.0 * std::pow(i / 255.0, static_cast<double>(gamma));
    int r = static_cast<int>(v + 0.5);
    lut[i] = static_cast<uint8_t>(r < 0 ? 0 : (r > 255 ? 255 : r));
  }
}

void applyLutScalar(const ImageView& src, const ImageView& dst, const uint8_t lut[256]) {
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* s = src.row(y);
    uint8_t* d = dst.row(y);
    int x = 0;
    for (; x + 4 <= src.w; x += 4) {
      uint8_t a = lut[s[x]], b = lut[s[x + 1]], c = lut[s[x + 2]], e = lut[s[x + 3]];
      d[x] = a;
      d[x + 1] = b;
      d[x + 2] = c;
      d[x + 3] = e;
    }
    for (; x < src.w; ++x) d[x] = lut[s[x]];
  }
}

#if SE_SIMD
void applyLutSimd(const ImageView& src, const ImageView& dst, const uint8_t lut[256]) {
  // 256-entry LUT as 16 swizzles: swizzle() yields 0 for indices >= 16, so OR-ing the 16
  // table slices indexed by (v - 16 i) (mod 256) selects exactly one slice per lane.
  v128_t t[16];
  for (int i = 0; i < 16; ++i) t[i] = wasm_v128_load(lut + 16 * i);
  const v128_t sixteen = wasm_i8x16_splat(16);
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* s = src.row(y);
    uint8_t* d = dst.row(y);
    int x = 0;
    for (; x + 16 <= src.w; x += 16) {
      v128_t idx = wasm_v128_load(s + x);
      v128_t r = wasm_i8x16_swizzle(t[0], idx);
      for (int i = 1; i < 16; ++i) {
        idx = wasm_i8x16_sub(idx, sixteen);
        r = wasm_v128_or(r, wasm_i8x16_swizzle(t[i], idx));
      }
      wasm_v128_store(d + x, r);
    }
    for (; x < src.w; ++x) d[x] = lut[s[x]];
  }
}
#else
void applyLutSimd(const ImageView& src, const ImageView& dst, const uint8_t lut[256]) { applyLutScalar(src, dst, lut); }
#endif

void applyLut(const ImageView& src, const ImageView& dst, const uint8_t lut[256]) {
  // Measured (status/A.md): the 16-swizzle SIMD LUT is not faster than scalar lookups, natively
  // (SIMDe) or in WASM (0.49 vs 0.36 ms at 720p), so dispatch to scalar. applyLutSimd stays for reference.
  applyLutScalar(src, dst, lut);
}

// ---------------------------------------------------------------------------------------------
// CLAHE-lite
// ---------------------------------------------------------------------------------------------
Status claheLite(const ImageView& src, const ImageView& dst, Arena& scratch, const ClaheParams& p) {
  const int w = src.w, h = src.h;
  const int tx = p.tilesX, ty = p.tilesY;
  if (!src.data || dst.w != w || dst.h != h || tx < 1 || ty < 1 || tx > 16 || ty > 16 || w < tx || h < ty)
    return Status::InvalidArgument;
  ArenaScope scope(scratch);
  uint8_t* luts = scratch.allocArray<uint8_t>(static_cast<size_t>(tx) * ty * 256);
  // Per-column interpolation table: left tile index, right tile index, weight (0..256) of right.
  int16_t* colI0 = scratch.allocArray<int16_t>(w);
  int16_t* colI1 = scratch.allocArray<int16_t>(w);
  int16_t* colW = scratch.allocArray<int16_t>(w);
  if (!luts || !colI0 || !colI1 || !colW) return Status::OutOfMemory;

  int xb[17], yb[17];
  for (int i = 0; i <= tx; ++i) xb[i] = i * w / tx;
  for (int j = 0; j <= ty; ++j) yb[j] = j * h / ty;

  // Tile LUTs.
  for (int j = 0; j < ty; ++j) {
    for (int i = 0; i < tx; ++i) {
      uint32_t hist[256];
      std::memset(hist, 0, sizeof hist);
      for (int y = yb[j]; y < yb[j + 1]; ++y) {
        const uint8_t* r = src.row(y);
        for (int x = xb[i]; x < xb[i + 1]; ++x) ++hist[r[x]];
      }
      const uint32_t n = static_cast<uint32_t>((xb[i + 1] - xb[i]) * (yb[j + 1] - yb[j]));
      uint32_t limit = static_cast<uint32_t>(p.clip * n / 256.0f);
      if (limit < 1) limit = 1;
      uint32_t excess = 0;
      for (int v = 0; v < 256; ++v)
        if (hist[v] > limit) {
          excess += hist[v] - limit;
          hist[v] = limit;
        }
      const uint32_t add = excess / 256, rem = excess % 256;
      // Spread the remainder evenly over the range (not just the first bins).
      for (int v = 0; v < 256; ++v) hist[v] += add + ((static_cast<uint32_t>(v) * rem) / 256 != (static_cast<uint32_t>(v + 1) * rem) / 256 ? 1 : 0);
      uint8_t* lut = luts + (static_cast<size_t>(j) * tx + i) * 256;
      uint32_t cdf = 0;
      for (int v = 0; v < 256; ++v) {
        cdf += hist[v];
        lut[v] = static_cast<uint8_t>((static_cast<uint64_t>(cdf) * 255 + n / 2) / n);
      }
    }
  }

  // Interpolation tables between tile centres (2x tile coordinates to stay integral).
  for (int x = 0; x < w; ++x) {
    int i = 0;
    while (i + 1 < tx && 2 * x + 1 >= xb[i + 1] + xb[i + 2]) ++i;  // centre_{i+1} <= x + 0.5
    int c0 = xb[i] + xb[i + 1];                                    // 2 * centre_i
    int i1 = i, wgt = 0;
    if (2 * x + 1 < c0) {
      i1 = i;  // left of the first centre
    } else if (i + 1 < tx) {
      int c1 = xb[i + 1] + xb[i + 2];
      i1 = i + 1;
      wgt = ((2 * x + 1 - c0) * 256 + (c1 - c0) / 2) / (c1 - c0);
    }
    colI0[x] = static_cast<int16_t>(i);
    colI1[x] = static_cast<int16_t>(i1);
    colW[x] = static_cast<int16_t>(wgt);
  }

  for (int y = 0; y < h; ++y) {
    int j = 0;
    while (j + 1 < ty && 2 * y + 1 >= yb[j + 1] + yb[j + 2]) ++j;
    int c0 = yb[j] + yb[j + 1];
    int j1 = j, wy = 0;
    if (2 * y + 1 >= c0 && j + 1 < ty) {
      int c1 = yb[j + 1] + yb[j + 2];
      j1 = j + 1;
      wy = ((2 * y + 1 - c0) * 256 + (c1 - c0) / 2) / (c1 - c0);
    }
    const uint8_t* lt = luts + static_cast<size_t>(j) * tx * 256;
    const uint8_t* lb = luts + static_cast<size_t>(j1) * tx * 256;
    const uint8_t* s = src.row(y);
    uint8_t* d = dst.row(y);
    for (int x = 0; x < w; ++x) {
      const int v = s[x];
      const int a = colI0[x] * 256 + v, b = colI1[x] * 256 + v, wx = colW[x];
      const int top = lt[a] * (256 - wx) + lt[b] * wx;
      const int bot = lb[a] * (256 - wx) + lb[b] * wx;
      d[x] = static_cast<uint8_t>((top * (256 - wy) + bot * wy + 32768) >> 16);
    }
  }
  return Status::Ok;
}

Status smoothAlongBars(const ImageView& src, const ImageView& dst, int radius, Arena& scratch) {
  if (!src.data || !dst.data || dst.w != src.w || dst.h != src.h || src.data == dst.data || radius < 0)
    return Status::InvalidArgument;
  ArenaScope scope(scratch);
  uint32_t* acc = scratch.allocArray<uint32_t>(static_cast<size_t>(src.w));
  if (!acc) return Status::OutOfMemory;
  const int w = src.w, h = src.h;
  // Running column sums over [y - r, y + r] clipped to the image.
  for (int x = 0; x < w; ++x) acc[x] = 0;
  int lo = 0, hi = -1;  // rows currently in acc
  for (int y = 0; y < h; ++y) {
    const int want0 = y - radius < 0 ? 0 : y - radius;
    const int want1 = y + radius >= h ? h - 1 : y + radius;
    while (hi < want1) {
      const uint8_t* r = src.row(++hi);
      for (int x = 0; x < w; ++x) acc[x] += r[x];
    }
    while (lo < want0) {
      const uint8_t* r = src.row(lo++);
      for (int x = 0; x < w; ++x) acc[x] -= r[x];
    }
    const uint32_t n = static_cast<uint32_t>(hi - lo + 1), half = n / 2;
    uint8_t* d = dst.row(y);
    for (int x = 0; x < w; ++x) d[x] = static_cast<uint8_t>((acc[x] + half) / n);
  }
  return Status::Ok;
}

}  // namespace se
