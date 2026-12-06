#include <cstdlib>
#include <cstring>

#include "preprocess/preprocess.h"
#include "simd/simd.h"

namespace se {

namespace {
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

void thresholdGe(const ImageView& src, const ImageView& dst, uint8_t t, bool simd) {
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* s = src.row(y);
    uint8_t* d = dst.row(y);
    int x = 0;
#if SE_SIMD
    if (simd) {
      const v128_t tv = wasm_u8x16_splat(t);
      for (; x + 16 <= src.w; x += 16) wasm_v128_store(d + x, wasm_u8x16_ge(wasm_v128_load(s + x), tv));
    }
#endif
    for (; x < src.w; ++x) d[x] = s[x] >= t ? 255 : 0;
  }
  (void)simd;
}

// Square dilation (max filter) of radius r, separable: horizontal src->tmp, vertical tmp->dst.
void dilate(const ImageView& src, const ImageView& tmp, const ImageView& dst, int r, bool simd) {
  const int w = src.w, h = src.h;
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = src.row(y);
    uint8_t* d = tmp.row(y);
    int x = 0;
    auto scalarAt = [&](int xx) {
      uint8_t m = 0;
      for (int i = clampi(xx - r, 0, w - 1); i <= clampi(xx + r, 0, w - 1); ++i) m = s[i] > m ? s[i] : m;
      d[xx] = m;
    };
    for (; x < r && x < w; ++x) scalarAt(x);
#if SE_SIMD
    if (simd) {
      for (; x + r + 16 <= w; x += 16) {
        v128_t m = wasm_v128_load(s + x - r);
        for (int i = -r + 1; i <= r; ++i) m = wasm_u8x16_max(m, wasm_v128_load(s + x + i));
        wasm_v128_store(d + x, m);
      }
    }
#endif
    for (; x < w; ++x) scalarAt(x);
  }
  for (int y = 0; y < h; ++y) {
    const int y0 = clampi(y - r, 0, h - 1), y1 = clampi(y + r, 0, h - 1);
    uint8_t* d = dst.row(y);
    int x = 0;
#if SE_SIMD
    if (simd) {
      for (; x + 16 <= w; x += 16) {
        v128_t m = wasm_v128_load(tmp.row(y0) + x);
        for (int j = y0 + 1; j <= y1; ++j) m = wasm_u8x16_max(m, wasm_v128_load(tmp.row(j) + x));
        wasm_v128_store(d + x, m);
      }
    }
#endif
    for (; x < w; ++x) {
      uint8_t m = 0;
      for (int j = y0; j <= y1; ++j) m = tmp.row(j)[x] > m ? tmp.row(j)[x] : m;
      d[x] = m;
    }
  }
  (void)simd;
}

float glareCommon(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p, bool simd) {
  if (!src.data || dst.w != src.w || dst.h != src.h || p.dilate < 0 || p.bloomRadius < 0) return -1.f;
  ArenaScope scope(scratch);
  ImageView sat = scratch.allocImage(src.w, src.h);
  ImageView tmp = scratch.allocImage(src.w, src.h);
  if (!sat.data || !tmp.data) return -1.f;
  thresholdGe(src, sat, p.threshold, simd);
  dilate(sat, tmp, dst, p.dilate, simd);

  if (p.bloomGrad > 0 && p.bloomRadius > 0) {
    ImageView ring = scratch.allocImage(src.w, src.h);
    if (!ring.data) return -1.f;
    dilate(sat, tmp, ring, p.dilate + p.bloomRadius, simd);
    for (int y = 0; y < src.h; ++y) {
      const uint8_t* rr = ring.row(y);
      uint8_t* d = dst.row(y);
      const uint8_t* s0 = src.row(y > 0 ? y - 1 : y);
      const uint8_t* s1 = src.row(y < src.h - 1 ? y + 1 : y);
      const uint8_t* s = src.row(y);
      for (int x = 0; x < src.w; ++x) {
        if (!rr[x] || d[x]) continue;
        const int xl = x > 0 ? x - 1 : x, xr = x < src.w - 1 ? x + 1 : x;
        const int g = std::abs(s[xr] - s[xl]) + std::abs(s1[x] - s0[x]);
        if (g >= p.bloomGrad) d[x] = 255;
      }
    }
  }
  if (p.structureDark > 0) {
    for (int by = 0; by < src.h; by += 8)
      for (int bx = 0; bx < src.w; bx += 8) {
        const int ye = by + 8 < src.h ? by + 8 : src.h, xe = bx + 8 < src.w ? bx + 8 : src.w;
        bool sat = false, dark = false;
        for (int y = by; y < ye; ++y) {
          const uint8_t* s = src.row(y);
          for (int x = bx; x < xe; ++x) {
            sat |= s[x] >= p.threshold;
            dark |= s[x] < p.structureDark;
          }
        }
        if (!(sat && dark)) continue;
        for (int y = by; y < ye; ++y) std::memset(dst.row(y) + bx, 0, static_cast<size_t>(xe - bx));
      }
  }
  uint64_t cnt = 0;
  for (int y = 0; y < dst.h; ++y) {
    const uint8_t* d = dst.row(y);
    for (int x = 0; x < dst.w; ++x) cnt += d[x] ? 1 : 0;
  }
  return static_cast<float>(static_cast<double>(cnt) / (static_cast<double>(src.w) * src.h));
}
}  // namespace

float glareMaskScalar(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p) {
  return glareCommon(src, dst, scratch, p, false);
}
float glareMaskSimd(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p) {
  return glareCommon(src, dst, scratch, p, true);
}
float glareMask(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p) {
  return glareCommon(src, dst, scratch, p, simd::kEnabled);
}

}  // namespace se
