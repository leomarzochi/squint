#include "frame/frame_ops.h"

#include <cmath>
#include <cstring>

#include "simd/simd.h"

namespace se {

namespace {
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline uint8_t clampU8(int v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v)); }
}  // namespace

void copyImage(const ImageView& src, const ImageView& dst) {
  for (int y = 0; y < src.h; ++y) std::memcpy(dst.row(y), src.row(y), static_cast<size_t>(src.w));
}

// ---------------------------------------------------------------------------------------------
// RGBA -> Y
// ---------------------------------------------------------------------------------------------
void rgbaToYScalar(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst) {
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = rgba + static_cast<ptrdiff_t>(y) * rgbaStride;
    uint8_t* d = dst.row(y);
    for (int x = 0; x < w; ++x, s += 4) d[x] = static_cast<uint8_t>((77 * s[0] + 150 * s[1] + 29 * s[2] + 128) >> 8);
  }
}

#if SE_SIMD
void rgbaToYSimd(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst) {
  const v128_t mask = wasm_i32x4_splat(0xFF);
  const v128_t wr = wasm_i16x8_splat(77), wg = wasm_i16x8_splat(150), wb = wasm_i16x8_splat(29);
  const v128_t rnd = wasm_i16x8_splat(128);
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = rgba + static_cast<ptrdiff_t>(y) * rgbaStride;
    uint8_t* d = dst.row(y);
    int x = 0;
    for (; x + 16 <= w; x += 16) {
      v128_t v0 = wasm_v128_load(s + 4 * x), v1 = wasm_v128_load(s + 4 * x + 16);
      v128_t v2 = wasm_v128_load(s + 4 * x + 32), v3 = wasm_v128_load(s + 4 * x + 48);
#define SE_CH(v, sh) wasm_v128_and(wasm_u32x4_shr(v, sh), mask)
      v128_t r01 = wasm_i16x8_narrow_i32x4(SE_CH(v0, 0), SE_CH(v1, 0));
      v128_t g01 = wasm_i16x8_narrow_i32x4(SE_CH(v0, 8), SE_CH(v1, 8));
      v128_t b01 = wasm_i16x8_narrow_i32x4(SE_CH(v0, 16), SE_CH(v1, 16));
      v128_t r23 = wasm_i16x8_narrow_i32x4(SE_CH(v2, 0), SE_CH(v3, 0));
      v128_t g23 = wasm_i16x8_narrow_i32x4(SE_CH(v2, 8), SE_CH(v3, 8));
      v128_t b23 = wasm_i16x8_narrow_i32x4(SE_CH(v2, 16), SE_CH(v3, 16));
#undef SE_CH
      // Sum <= 65408: exact modulo 2^16, then a logical shift.
      v128_t y01 = wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(r01, wr), wasm_i16x8_mul(g01, wg)),
                                  wasm_i16x8_add(wasm_i16x8_mul(b01, wb), rnd));
      v128_t y23 = wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(r23, wr), wasm_i16x8_mul(g23, wg)),
                                  wasm_i16x8_add(wasm_i16x8_mul(b23, wb), rnd));
      y01 = wasm_u16x8_shr(y01, 8);
      y23 = wasm_u16x8_shr(y23, 8);
      wasm_v128_store(d + x, wasm_u8x16_narrow_i16x8(y01, y23));
    }
    for (const uint8_t* p = s + 4 * x; x < w; ++x, p += 4)
      d[x] = static_cast<uint8_t>((77 * p[0] + 150 * p[1] + 29 * p[2] + 128) >> 8);
  }
}
#else
void rgbaToYSimd(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst) {
  rgbaToYScalar(rgba, w, h, rgbaStride, dst);
}
#endif

void rgbaToY(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst) {
#if SE_SIMD
  rgbaToYSimd(rgba, w, h, rgbaStride, dst);
#else
  rgbaToYScalar(rgba, w, h, rgbaStride, dst);
#endif
}

// ---------------------------------------------------------------------------------------------
// Downsample
// ---------------------------------------------------------------------------------------------
void downsample2xScalar(const ImageView& src, const ImageView& dst) {
  const int dw = src.w / 2, dh = src.h / 2;
  for (int y = 0; y < dh; ++y) {
    const uint8_t* a = src.row(2 * y);
    const uint8_t* b = src.row(2 * y + 1);
    uint8_t* d = dst.row(y);
    for (int x = 0; x < dw; ++x) d[x] = static_cast<uint8_t>((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
  }
}

#if SE_SIMD
void downsample2xSimd(const ImageView& src, const ImageView& dst) {
  const int dw = src.w / 2, dh = src.h / 2;
  const v128_t two = wasm_i16x8_splat(2);
  for (int y = 0; y < dh; ++y) {
    const uint8_t* a = src.row(2 * y);
    const uint8_t* b = src.row(2 * y + 1);
    uint8_t* d = dst.row(y);
    int x = 0;
    for (; x + 16 <= dw; x += 16) {
      v128_t s0 = wasm_i16x8_add(wasm_u16x8_extadd_pairwise_u8x16(wasm_v128_load(a + 2 * x)),
                                 wasm_u16x8_extadd_pairwise_u8x16(wasm_v128_load(b + 2 * x)));
      v128_t s1 = wasm_i16x8_add(wasm_u16x8_extadd_pairwise_u8x16(wasm_v128_load(a + 2 * x + 16)),
                                 wasm_u16x8_extadd_pairwise_u8x16(wasm_v128_load(b + 2 * x + 16)));
      s0 = wasm_u16x8_shr(wasm_i16x8_add(s0, two), 2);
      s1 = wasm_u16x8_shr(wasm_i16x8_add(s1, two), 2);
      wasm_v128_store(d + x, wasm_u8x16_narrow_i16x8(s0, s1));
    }
    for (; x < dw; ++x) d[x] = static_cast<uint8_t>((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
  }
}
#else
void downsample2xSimd(const ImageView& src, const ImageView& dst) { downsample2xScalar(src, dst); }
#endif

void downsample2x(const ImageView& src, const ImageView& dst) {
#if SE_SIMD
  downsample2xSimd(src, dst);
#else
  downsample2xScalar(src, dst);
#endif
}

void invertImage(const ImageView& src, const ImageView& dst) {
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* a = src.row(y);
    uint8_t* d = dst.row(y);
    int x = 0;
#if SE_SIMD
    const v128_t ff = wasm_i8x16_splat(-1);
    for (; x + 16 <= src.w; x += 16) wasm_v128_store(d + x, wasm_v128_xor(wasm_v128_load(a + x), ff));
#endif
    for (; x < src.w; ++x) d[x] = static_cast<uint8_t>(255 - a[x]);
  }
}

Status downsampleTo(const ImageView& src, const ImageView& dst) {
  const int sw = src.w, sh = src.h, dw = dst.w, dh = dst.h;
  if (dw <= 0 || dh <= 0 || dw > sw || dh > sh) return Status::InvalidArgument;
  if (dw * 2 == sw && dh * 2 == sh) {
    downsample2x(src, dst);
    return Status::Ok;
  }
  if (dw == sw && dh == sh) {
    copyImage(src, dst);
    return Status::Ok;
  }
  // Integer factor fast path (e.g. 1280x720 -> 320x180): fixed box size, reciprocal multiply.
  if (sw % dw == 0 && sh % dh == 0 && (sw / dw) * (sh / dh) <= 256) {
    const int fx = sw / dw, fy = sh / dh, n = fx * fy;
    const uint32_t mul = (65536u + n / 2) / n;  // (sum * mul + 32768) >> 16 ~= round(sum / n), exact for n = 2^k
    if (sw <= 8192) {
      // Vertical sums into a u16 row (fy * 255 <= 65535 since n <= 256), then horizontal boxes.
      uint16_t acc[8192];
      for (int y = 0; y < dh; ++y) {
        const uint8_t* r0 = src.row(y * fy);
        for (int x = 0; x < sw; ++x) acc[x] = r0[x];
        for (int j = 1; j < fy; ++j) {
          const uint8_t* r = src.row(y * fy + j);
          for (int x = 0; x < sw; ++x) acc[x] = static_cast<uint16_t>(acc[x] + r[x]);
        }
        uint8_t* d = dst.row(y);
        for (int x = 0; x < dw; ++x) {
          uint32_t s = 0;
          const uint16_t* a = acc + x * fx;
          for (int i = 0; i < fx; ++i) s += a[i];
          uint32_t v = (s * mul + 32768u) >> 16;
          d[x] = static_cast<uint8_t>(v > 255 ? 255 : v);
        }
      }
      return Status::Ok;
    }
    for (int y = 0; y < dh; ++y) {
      uint8_t* d = dst.row(y);
      for (int x = 0; x < dw; ++x) {
        uint32_t s = 0;
        for (int j = 0; j < fy; ++j) {
          const uint8_t* r = src.row(y * fy + j) + x * fx;
          for (int i = 0; i < fx; ++i) s += r[i];
        }
        uint32_t v = (s * mul + 32768u) >> 16;
        d[x] = static_cast<uint8_t>(v > 255 ? 255 : v);
      }
    }
    return Status::Ok;
  }
  for (int y = 0; y < dh; ++y) {
    int y0 = static_cast<int>(static_cast<int64_t>(y) * sh / dh);
    int y1 = static_cast<int>(static_cast<int64_t>(y + 1) * sh / dh);
    if (y1 <= y0) y1 = y0 + 1;
    uint8_t* d = dst.row(y);
    for (int x = 0; x < dw; ++x) {
      int x0 = static_cast<int>(static_cast<int64_t>(x) * sw / dw);
      int x1 = static_cast<int>(static_cast<int64_t>(x + 1) * sw / dw);
      if (x1 <= x0) x1 = x0 + 1;
      uint32_t s = 0;
      for (int j = y0; j < y1; ++j) {
        const uint8_t* r = src.row(j);
        for (int i = x0; i < x1; ++i) s += r[i];
      }
      uint32_t n = static_cast<uint32_t>((x1 - x0) * (y1 - y0));
      d[x] = static_cast<uint8_t>((s + n / 2) / n);
    }
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------
// Rotated crop (homography + bilinear)
// ---------------------------------------------------------------------------------------------
Status cropRotated(const ImageView& src, const Quad& q, int outW, int outH, const ImageView& dst) {
  if (outW <= 0 || outH <= 0 || dst.w != outW || dst.h != outH || !src.data || src.w < 1 || src.h < 1)
    return Status::InvalidArgument;
  // Unit square -> quad (Heckbert). Corners: (0,0)->p0, (1,0)->p1, (1,1)->p2, (0,1)->p3.
  const double x0 = q.p[0].x, y0 = q.p[0].y, x1 = q.p[1].x, y1 = q.p[1].y;
  const double x2 = q.p[2].x, y2 = q.p[2].y, x3 = q.p[3].x, y3 = q.p[3].y;
  const double dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
  const double dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
  double g = 0, hh = 0;
  if (std::fabs(dx3) > 1e-9 || std::fabs(dy3) > 1e-9) {
    double det = dx1 * dy2 - dx2 * dy1;
    if (std::fabs(det) < 1e-12) return Status::InvalidArgument;
    g = (dx3 * dy2 - dx2 * dy3) / det;
    hh = (dx1 * dy3 - dx3 * dy1) / det;
  }
  const double a = x1 - x0 + g * x1, b = x3 - x0 + hh * x3, c = x0;
  const double d = y1 - y0 + g * y1, e = y3 - y0 + hh * y3, f = y0;

  const float maxX = static_cast<float>(src.w - 1), maxY = static_cast<float>(src.h - 1);
  // Per row, numerators and denominator are affine in u: step them incrementally (float).
  const float du = static_cast<float>(1.0 / outW);
  const float sa = static_cast<float>(a * du), sd = static_cast<float>(d * du), sg = static_cast<float>(g * du);
  for (int v = 0; v < outH; ++v) {
    const double vv = (v + 0.5) / outH, u0 = 0.5 / outW;
    float nx = static_cast<float>(a * u0 + b * vv + c);
    float ny = static_cast<float>(d * u0 + e * vv + f);
    float nz = static_cast<float>(g * u0 + hh * vv + 1.0);
    uint8_t* out = dst.row(v);
    for (int u = 0; u < outW; ++u, nx += sa, ny += sd, nz += sg) {
      const float iz = 1.0f / nz;
      float sx = nx * iz - 0.5f;
      float sy = ny * iz - 0.5f;
      sx = sx < 0 ? 0 : (sx > maxX ? maxX : sx);
      sy = sy < 0 ? 0 : (sy > maxY ? maxY : sy);
      int ix = static_cast<int>(sx), iy = static_cast<int>(sy);
      int fx = static_cast<int>((sx - ix) * 256.0f + 0.5f), fy = static_cast<int>((sy - iy) * 256.0f + 0.5f);
      int ix1 = ix + 1 < src.w ? ix + 1 : ix, iy1 = iy + 1 < src.h ? iy + 1 : iy;
      const uint8_t* r0 = src.row(iy);
      const uint8_t* r1 = src.row(iy1);
      int top = r0[ix] * (256 - fx) + r0[ix1] * fx;
      int bot = r1[ix] * (256 - fx) + r1[ix1] * fx;
      out[u] = static_cast<uint8_t>((top * (256 - fy) + bot * fy + 32768) >> 16);
    }
  }
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------
// Bicubic 2x upsample (Catmull-Rom). Taps /128: phase 0.75 -> {-3,29,111,-9} at k-2..k+1,
// phase 0.25 -> {-9,111,29,-3} at k-1..k+2. Horizontal pass to int16 H = (sum + 1) >> 1
// (value * 64), vertical pass out = clamp((sum + 4096) >> 13).
// ---------------------------------------------------------------------------------------------
namespace {
constexpr int kTapEven[4] = {-3, 29, 111, -9};  // offsets -2..+1
constexpr int kTapOdd[4] = {-9, 111, 29, -3};   // offsets -1..+2

inline void bicubicRowH(const uint8_t* s, int w, int16_t* H, int k0, int k1) {
  for (int k = k0; k < k1; ++k) {
    int se = 0, so = 0;
    for (int t = 0; t < 4; ++t) {
      se += kTapEven[t] * s[clampi(k - 2 + t, 0, w - 1)];
      so += kTapOdd[t] * s[clampi(k - 1 + t, 0, w - 1)];
    }
    H[2 * k] = static_cast<int16_t>((se + 1) >> 1);
    H[2 * k + 1] = static_cast<int16_t>((so + 1) >> 1);
  }
}

inline void bicubicRowV(const int16_t* r0, const int16_t* r1, const int16_t* r2, const int16_t* r3, const int* wt,
                        uint8_t* out, int x0, int x1) {
  for (int x = x0; x < x1; ++x) {
    int s = wt[0] * r0[x] + wt[1] * r1[x] + wt[2] * r2[x] + wt[3] * r3[x];
    out[x] = clampU8((s + 4096) >> 13);
  }
}

struct UpsampleBufs {
  int16_t* H;
  int hStride;
};

Status upsampleCommon(const ImageView& src, const ImageView& dst, Arena& scratch, bool simd) {
  if (!src.data || dst.w != 2 * src.w || dst.h != 2 * src.h) return Status::InvalidArgument;
  const int w = src.w, h = src.h, W = 2 * w;
  ArenaScope scope(scratch);
  const int hStride = (W + 15) & ~15;
  int16_t* H = scratch.allocArray<int16_t>(static_cast<size_t>(hStride) * h);
  if (!H) return Status::OutOfMemory;

  // Horizontal pass.
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = src.row(y);
    int16_t* Hr = H + static_cast<ptrdiff_t>(y) * hStride;
    int k = 0;
#if SE_SIMD
    if (simd && w >= 12) {
      bicubicRowH(s, w, Hr, 0, 2);
      k = 2;
      const v128_t bias = wasm_i16x8_splat(4609), unbias = wasm_i16x8_splat(2304);
      const v128_t m3 = wasm_i16x8_splat(-3), m9 = wasm_i16x8_splat(-9), c29 = wasm_i16x8_splat(29),
                   c111 = wasm_i16x8_splat(111);
      for (; k + 10 <= w; k += 8) {
        v128_t a = wasm_u16x8_load8x8(s + k - 2), b = wasm_u16x8_load8x8(s + k - 1), c = wasm_u16x8_load8x8(s + k);
        v128_t d = wasm_u16x8_load8x8(s + k + 1), e = wasm_u16x8_load8x8(s + k + 2);
        // Biased sums stay in [18, 40309]: exact mod 2^16, logical shift == floor((sum+1)/2) + 2304.
        v128_t ev = wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(a, m3), wasm_i16x8_mul(b, c29)),
                                   wasm_i16x8_add(wasm_i16x8_mul(c, c111), wasm_i16x8_add(wasm_i16x8_mul(d, m9), bias)));
        v128_t od = wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(b, m9), wasm_i16x8_mul(c, c111)),
                                   wasm_i16x8_add(wasm_i16x8_mul(d, c29), wasm_i16x8_add(wasm_i16x8_mul(e, m3), bias)));
        ev = wasm_i16x8_sub(wasm_u16x8_shr(ev, 1), unbias);
        od = wasm_i16x8_sub(wasm_u16x8_shr(od, 1), unbias);
        wasm_v128_store(Hr + 2 * k, wasm_i16x8_shuffle(ev, od, 0, 8, 1, 9, 2, 10, 3, 11));
        wasm_v128_store(Hr + 2 * k + 8, wasm_i16x8_shuffle(ev, od, 4, 12, 5, 13, 6, 14, 7, 15));
      }
    }
#endif
    bicubicRowH(s, w, Hr, k, w);
  }

  // Vertical pass.
  for (int Y = 0; Y < 2 * h; ++Y) {
    const int k = Y >> 1;
    const int* wt = (Y & 1) ? kTapOdd : kTapEven;
    const int base = (Y & 1) ? k - 1 : k - 2;
    const int16_t* r[4];
    for (int t = 0; t < 4; ++t) r[t] = H + static_cast<ptrdiff_t>(clampi(base + t, 0, h - 1)) * hStride;
    uint8_t* out = dst.row(Y);
    int x = 0;
#if SE_SIMD
    if (simd) {
      const v128_t w0 = wasm_i16x8_splat(static_cast<int16_t>(wt[0])), w1 = wasm_i16x8_splat(static_cast<int16_t>(wt[1]));
      const v128_t w2 = wasm_i16x8_splat(static_cast<int16_t>(wt[2])), w3 = wasm_i16x8_splat(static_cast<int16_t>(wt[3]));
      const v128_t rnd = wasm_i32x4_splat(4096);
      for (; x + 16 <= W; x += 16) {
        v128_t q[2];
        for (int half = 0; half < 2; ++half) {
          const int o = x + 8 * half;
          v128_t a = wasm_v128_load(r[0] + o), b = wasm_v128_load(r[1] + o);
          v128_t c = wasm_v128_load(r[2] + o), d = wasm_v128_load(r[3] + o);
          v128_t lo = wasm_i32x4_add(
              wasm_i32x4_add(wasm_i32x4_extmul_low_i16x8(a, w0), wasm_i32x4_extmul_low_i16x8(b, w1)),
              wasm_i32x4_add(wasm_i32x4_extmul_low_i16x8(c, w2), wasm_i32x4_extmul_low_i16x8(d, w3)));
          v128_t hi = wasm_i32x4_add(
              wasm_i32x4_add(wasm_i32x4_extmul_high_i16x8(a, w0), wasm_i32x4_extmul_high_i16x8(b, w1)),
              wasm_i32x4_add(wasm_i32x4_extmul_high_i16x8(c, w2), wasm_i32x4_extmul_high_i16x8(d, w3)));
          lo = wasm_i32x4_shr(wasm_i32x4_add(lo, rnd), 13);
          hi = wasm_i32x4_shr(wasm_i32x4_add(hi, rnd), 13);
          q[half] = wasm_i16x8_narrow_i32x4(lo, hi);
        }
        wasm_v128_store(out + x, wasm_u8x16_narrow_i16x8(q[0], q[1]));
      }
    }
#endif
    bicubicRowV(r[0], r[1], r[2], r[3], wt, out, x, W);
  }
  (void)simd;
  return Status::Ok;
}
}  // namespace

Status upsample2xBicubicScalar(const ImageView& src, const ImageView& dst, Arena& scratch) {
  return upsampleCommon(src, dst, scratch, false);
}
Status upsample2xBicubicSimd(const ImageView& src, const ImageView& dst, Arena& scratch) {
  return upsampleCommon(src, dst, scratch, true);
}
Status upsample2xBicubic(const ImageView& src, const ImageView& dst, Arena& scratch) {
  return upsampleCommon(src, dst, scratch, simd::kEnabled);
}

// ---------------------------------------------------------------------------------------------
// Integral images
// ---------------------------------------------------------------------------------------------
void integralImage(const ImageView& src, uint32_t* __restrict sum, int stride) {
  std::memset(sum, 0, sizeof(uint32_t) * static_cast<size_t>(src.w + 1));
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* s = src.row(y);
    const uint32_t* prev = sum + static_cast<ptrdiff_t>(y) * stride;
    uint32_t* cur = sum + static_cast<ptrdiff_t>(y + 1) * stride;
    cur[0] = 0;
    uint32_t run = 0;
    for (int x = 0; x < src.w; ++x) {
      run += s[x];
      cur[x + 1] = prev[x + 1] + run;
    }
  }
}

void integralImageSq(const ImageView& src, uint32_t* __restrict sum, uint64_t* __restrict sq, int stride) {
  std::memset(sum, 0, sizeof(uint32_t) * static_cast<size_t>(src.w + 1));
  std::memset(sq, 0, sizeof(uint64_t) * static_cast<size_t>(src.w + 1));
  for (int y = 0; y < src.h; ++y) {
    const uint8_t* s = src.row(y);
    const ptrdiff_t po = static_cast<ptrdiff_t>(y) * stride, co = po + stride;
    sum[co] = 0;
    sq[co] = 0;
    uint32_t run = 0, runSq = 0;  // a row of <= 66k px fits uint32 squares
    for (int x = 0; x < src.w; ++x) {
      const uint32_t v = s[x];
      run += v;
      runSq += v * v;
      sum[co + x + 1] = sum[po + x + 1] + run;
      sq[co + x + 1] = sq[po + x + 1] + runSq;
    }
  }
}

IntegralImage computeIntegral(const ImageView& src, Arena& a, bool withSq) {
  IntegralImage ii;
  const int stride = src.w + 1;
  const size_t n = static_cast<size_t>(stride) * (src.h + 1);
  auto m = a.mark();
  ii.sum = a.allocArray<uint32_t>(n);
  if (withSq) ii.sq = a.allocArray<uint64_t>(n);
  if (!ii.sum || (withSq && !ii.sq)) {
    a.rewind(m);
    return {};
  }
  ii.w = src.w;
  ii.h = src.h;
  ii.stride = stride;
  if (withSq)
    integralImageSq(src, ii.sum, ii.sq, stride);
  else
    integralImage(src, ii.sum, stride);
  return ii;
}

}  // namespace se
