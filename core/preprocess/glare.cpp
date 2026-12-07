#include <cstdint>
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

void invert(const ImageView& v, bool simd) {
  for (int y = 0; y < v.h; ++y) {
    uint8_t* d = v.row(y);
    int x = 0;
#if SE_SIMD
    if (simd)
      for (; x + 16 <= v.w; x += 16) wasm_v128_store(d + x, wasm_v128_not(wasm_v128_load(d + x)));
#endif
    for (; x < v.w; ++x) d[x] = static_cast<uint8_t>(~d[x]);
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

// Overexposed paper vs specular glare, decided per 8x8 block over a (2r+1)^2-block tile around it.
// Glare is added light: the paper around it stays below saturation, so the tile holds flat, bright,
// unsaturated pixels (a paper plateau) -- or, on saturated paper, the glare washes the ink out so the
// tile holds no dark pixel. Overexposed paper is the saturation level itself: the tile has visible ink
// (min < structureDark) and its only unsaturated bright pixels are ink edge transitions (steep).
// A masked block whose tile has ink and no plateau is cleared.
bool clearPaperBlocks(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p, bool simd) {
  (void)simd;  // scalar-only builds
  const int bw = (src.w + 7) >> 3, bh = (src.h + 7) >> 3, r = p.paperTileRadius;
  const int rp = p.plateauTileRadius > r ? p.plateauTileRadius : r;
  const size_t nb = static_cast<size_t>(bw) * bh;
  uint8_t* bmin = scratch.allocArray<uint8_t>(nb);
  uint8_t* bmax = scratch.allocArray<uint8_t>(nb);
  uint8_t* bmask = scratch.allocArray<uint8_t>(nb);
  uint8_t* tmin = scratch.allocArray<uint8_t>(nb);
  uint8_t* need = scratch.allocArray<uint8_t>(nb);
  uint8_t* tmp = scratch.allocArray<uint8_t>(nb);
  int32_t* sum = scratch.allocArray<int32_t>(static_cast<size_t>(bw + 1) * (bh + 1));
  if (!bmin || !bmax || !bmask || !tmin || !need || !tmp || !sum) return false;
  auto x1Of = [&](int bx) { return bx * 8 + 8 < src.w ? bx * 8 + 8 : src.w; };
  auto y1Of = [&](int by) { return by * 8 + 8 < src.h ? by * 8 + 8 : src.h; };
  bool any = false;
  auto blockStats = [&](int by, int bx) {
    uint8_t mn = 255, mx = 0, mk = 0;
    for (int y = by * 8, ye = y1Of(by); y < ye; ++y) {
      const uint8_t* s = src.row(y);
      const uint8_t* d = dst.row(y);
      for (int x = bx * 8, xe = x1Of(bx); x < xe; ++x) {
        mn = s[x] < mn ? s[x] : mn;
        mx = s[x] > mx ? s[x] : mx;
        mk |= d[x];
      }
    }
    const size_t i = static_cast<size_t>(by) * bw + bx;
    bmin[i] = mn;
    bmax[i] = mx;
    bmask[i] = mk;
    any |= mk != 0;
  };
  for (int by = 0; by < bh; ++by) {
    int bx = 0;
#if SE_SIMD
    if (simd) {
      const int ye = y1Of(by);
      for (; bx * 8 + 16 <= src.w; bx += 2) {  // two blocks per 16 lanes
        v128_t vmn = wasm_u8x16_splat(255), vmx = wasm_u8x16_splat(0), vmk = wasm_u8x16_splat(0);
        for (int y = by * 8; y < ye; ++y) {
          const v128_t v = wasm_v128_load(src.row(y) + bx * 8);
          vmn = wasm_u8x16_min(vmn, v);
          vmx = wasm_u8x16_max(vmx, v);
          vmk = wasm_v128_or(vmk, wasm_v128_load(dst.row(y) + bx * 8));
        }
        alignas(16) uint8_t a[16], b[16], c[16];
        wasm_v128_store(a, vmn);
        wasm_v128_store(b, vmx);
        wasm_v128_store(c, vmk);
        for (int h = 0; h < 2; ++h) {
          uint8_t mn = 255, mx = 0, mk = 0;
          for (int k = h * 8; k < h * 8 + 8; ++k) {
            mn = a[k] < mn ? a[k] : mn;
            mx = b[k] > mx ? b[k] : mx;
            mk |= c[k];
          }
          const size_t i = static_cast<size_t>(by) * bw + bx + h;
          bmin[i] = mn;
          bmax[i] = mx;
          bmask[i] = mk;
          any |= mk != 0;
        }
      }
    }
#endif
    for (; bx < bw; ++bx) blockStats(by, bx);
  }
  if (!any) return true;
  // separable block-level min (tile ink) / max (dilation of the candidate flags) over radius rad
  auto filter = [&](const uint8_t* in, uint8_t* out, int rad, bool isMin) {
    for (int by = 0; by < bh; ++by)
      for (int bx = 0; bx < bw; ++bx) {
        uint8_t v = isMin ? 255 : 0;
        for (int i = clampi(bx - rad, 0, bw - 1); i <= clampi(bx + rad, 0, bw - 1); ++i) {
          const uint8_t u = in[by * bw + i];
          v = isMin ? (u < v ? u : v) : (u > v ? u : v);
        }
        tmp[by * bw + bx] = v;
      }
    for (int by = 0; by < bh; ++by)
      for (int bx = 0; bx < bw; ++bx) {
        uint8_t v = isMin ? 255 : 0;
        for (int j = clampi(by - rad, 0, bh - 1); j <= clampi(by + rad, 0, bh - 1); ++j) {
          const uint8_t u = tmp[j * bw + bx];
          v = isMin ? (u < v ? u : v) : (u > v ? u : v);
        }
        out[by * bw + bx] = v;
      }
  };
  filter(bmin, tmin, r, true);
  bool cand = false;
  for (size_t i = 0; i < nb; ++i) {
    bmask[i] = bmask[i] && tmin[i] < p.structureDark ? 1 : 0;  // masked block with ink around it
    cand |= bmask[i] != 0;
  }
  if (!cand) return true;
  filter(bmask, need, rp, false);
  // plateau pixels: Y in [mid, threshold) with mid halfway between the tile's ink and white, and
  // |gx| + |gy| < plateauGrad. Per-block counts -> 2D prefix sum for the tile totals.
  for (int i = 0; i <= bw; ++i) sum[i] = 0;
  for (int by = 0; by < bh; ++by) {
    int32_t rowAcc = 0;
    int32_t* srow = sum + static_cast<size_t>(by + 1) * (bw + 1);
    const int32_t* prow = srow - (bw + 1);
    srow[0] = 0;
    for (int bx = 0; bx < bw; ++bx) {
      const size_t i = static_cast<size_t>(by) * bw + bx;
      const int mid = (tmin[i] + 256) >> 1;
      int cnt = 0;
      if (need[i] && bmax[i] >= mid && bmin[i] < p.threshold) {
        const int xs = bx * 8, xe = x1Of(bx);
        for (int y = by * 8, ye = y1Of(by); y < ye; y += 2) {  // even rows: a statistic, half the cost
          const uint8_t* s = src.row(y);
          const uint8_t* s0 = src.row(y > 0 ? y - 1 : y);
          const uint8_t* s1 = src.row(y < src.h - 1 ? y + 1 : y);
          int x = xs;
#if SE_SIMD
          if (simd && x > 0 && xe - xs == 8 && x + 9 <= src.w) {
            // 8 lanes (low half of a 16-lane op); |gx| + |gy| < G  ==  sat_add(|gx|, |gy|) < G for G <= 255
            const v128_t v = wasm_v128_load64_zero(s + x);
            const v128_t l = wasm_v128_load64_zero(s + x - 1), r = wasm_v128_load64_zero(s + x + 1);
            const v128_t u = wasm_v128_load64_zero(s0 + x), d = wasm_v128_load64_zero(s1 + x);
            const v128_t gx = wasm_v128_or(wasm_u8x16_sub_sat(r, l), wasm_u8x16_sub_sat(l, r));
            const v128_t gy = wasm_v128_or(wasm_u8x16_sub_sat(d, u), wasm_u8x16_sub_sat(u, d));
            const v128_t g = wasm_u8x16_add_sat(gx, gy);
            v128_t ok = wasm_v128_and(wasm_u8x16_ge(v, wasm_u8x16_splat(static_cast<uint8_t>(mid > 255 ? 255 : mid))),
                                      wasm_u8x16_lt(v, wasm_u8x16_splat(p.threshold)));
            ok = wasm_v128_and(ok, wasm_u8x16_lt(g, wasm_u8x16_splat(static_cast<uint8_t>(clampi(p.plateauGrad, 0, 255)))));
            cnt += __builtin_popcount(static_cast<unsigned>(wasm_i8x16_bitmask(ok)) & 0xffu);
            continue;
          }
#endif
          for (; x < xe; ++x) {
            if (s[x] < mid || s[x] >= p.threshold) continue;
            const int xl = x > 0 ? x - 1 : x, xr = x < src.w - 1 ? x + 1 : x;
            cnt += std::abs(s[xr] - s[xl]) + std::abs(s1[x] - s0[x]) < p.plateauGrad ? 1 : 0;
          }
        }
      }
      rowAcc += cnt;
      srow[bx + 1] = prow[bx + 1] + rowAcc;
    }
  }
  for (int by = 0; by < bh; ++by)
    for (int bx = 0; bx < bw; ++bx) {
      if (!bmask[static_cast<size_t>(by) * bw + bx]) continue;
      const int x0 = clampi(bx - rp, 0, bw - 1), x1 = clampi(bx + rp, 0, bw - 1) + 1;
      const int y0 = clampi(by - rp, 0, bh - 1), y1 = clampi(by + rp, 0, bh - 1) + 1;
      const int32_t flat = sum[y1 * (bw + 1) + x1] - sum[y0 * (bw + 1) + x1] - sum[y1 * (bw + 1) + x0] +
                           sum[y0 * (bw + 1) + x0];
      const int area = (x1 - x0) * (y1 - y0) * 32;  // even rows sampled
      const int xs = bx * 8, xe = x1Of(bx);
      // keep: glare (a paper plateau around = added light) over a block whose own ink is washed out.
      // A block that still shows ink is cleared either way (wave-1 rule): the QR / Code 128 decoders read
      // more from partly washed modules than from erasures (synth glare-large / glare-stripe A/B).
      if (flat >= p.plateauFrac * area && bmin[static_cast<size_t>(by) * bw + bx] >= p.structureDark) continue;
      for (int y = by * 8, ye = y1Of(by); y < ye; ++y) std::memset(dst.row(y) + xs, 0, static_cast<size_t>(xe - xs));
    }
  return true;
}

float glareCommon(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p, bool simd) {
  if (!src.data || dst.w != src.w || dst.h != src.h || p.dilate < 0 || p.bloomRadius < 0) return -1.f;
  ArenaScope scope(scratch);
  ImageView sat = scratch.allocImage(src.w, src.h);
  ImageView tmp = scratch.allocImage(src.w, src.h);
  if (!sat.data || !tmp.data) return -1.f;
  thresholdGe(src, sat, p.threshold, simd);
  if (p.openRadius > 0) {
    // opening (erode, then dilate) of the saturated set: drops sensor-noise speckles on near-white
    // paper (isolated pixels >= threshold), keeps glare blobs and stripes (> 2*openRadius px wide)
    ImageView er = scratch.allocImage(src.w, src.h);
    if (!er.data) return -1.f;
    invert(sat, simd);
    dilate(sat, tmp, er, p.openRadius, simd);
    invert(er, simd);
    dilate(er, tmp, sat, p.openRadius, simd);
  }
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
  if (p.structureDark > 0 && !clearPaperBlocks(src, dst, scratch, p, simd)) return -1.f;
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
