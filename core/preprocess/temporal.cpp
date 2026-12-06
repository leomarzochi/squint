#include <cmath>
#include <cstring>

#include "preprocess/preprocess.h"
#include "simd/simd.h"

namespace se {

namespace {
inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }

// Per-frame sample: h0 = (p00 (128 - fx) + p01 fx + 64) >> 7 (same for the next row -> h1),
// v = h0 (128 - fy) + h1 fy  in [0, 32640]. acc = sum_i v_i; out = (acc * mul + 2^21) >> 22,
// mul = round(32768 / n)  (acc * mul <= ~1.07e9 fits uint32 for any n).
struct Shift {
  int ix, iy, fx, fy;
};

Shift splitShift(PointF s) {
  Shift r;
  float fxv = std::floor(s.x), fyv = std::floor(s.y);
  r.ix = static_cast<int>(fxv);
  r.iy = static_cast<int>(fyv);
  r.fx = static_cast<int>(std::lround((s.x - fxv) * 128.0f));
  r.fy = static_cast<int>(std::lround((s.y - fyv) * 128.0f));
  if (r.fx >= 128) { r.fx -= 128; ++r.ix; }
  if (r.fy >= 128) { r.fy -= 128; ++r.iy; }
  return r;
}

Status denoiseCommon(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst, Arena& scratch,
                     bool simd) {
  if (!frames || !shifts || n < 1 || n > 16 || !dst.data) return Status::InvalidArgument;
  for (int i = 0; i < n; ++i)
    if (!frames[i].data || frames[i].w < 1 || frames[i].h < 1) return Status::InvalidArgument;
  const int w = dst.w, h = dst.h;
  ArenaScope scope(scratch);
  uint32_t* acc = scratch.allocArray<uint32_t>(static_cast<size_t>(w) + 16);
  if (!acc) return Status::OutOfMemory;
  Shift sh[16];
  for (int i = 0; i < n; ++i) sh[i] = splitShift(shifts[i]);
  const uint32_t mul = (32768u + static_cast<uint32_t>(n) / 2) / static_cast<uint32_t>(n);

  for (int y = 0; y < h; ++y) {
    std::memset(acc, 0, sizeof(uint32_t) * static_cast<size_t>(w));
    for (int i = 0; i < n; ++i) {
      const ImageView& f = frames[i];
      const Shift& s = sh[i];
      const uint8_t* r0 = f.row(clampi(y + s.iy, 0, f.h - 1));
      const uint8_t* r1 = f.row(clampi(y + s.iy + 1, 0, f.h - 1));
      const int fx = s.fx, fy = s.fy;
      // Interior span where x + ix and x + ix + 1 are inside the frame.
      int xa = clampi(-s.ix, 0, w), xb = clampi(f.w - 1 - s.ix, 0, w);
      if (xb < xa) xb = xa;
      auto scalarAt = [&](int x) {
        const int a = clampi(x + s.ix, 0, f.w - 1), b = clampi(x + s.ix + 1, 0, f.w - 1);
        const int h0 = (r0[a] * (128 - fx) + r0[b] * fx + 64) >> 7;
        const int h1 = (r1[a] * (128 - fx) + r1[b] * fx + 64) >> 7;
        acc[x] += static_cast<uint32_t>(h0 * (128 - fy) + h1 * fy);
      };
      int x = 0;
      for (; x < xa; ++x) scalarAt(x);
#if SE_SIMD
      if (simd) {
        const v128_t wx0 = wasm_i16x8_splat(static_cast<int16_t>(128 - fx)), wx1 = wasm_i16x8_splat(static_cast<int16_t>(fx));
        const v128_t wy0 = wasm_i16x8_splat(static_cast<int16_t>(128 - fy)), wy1 = wasm_i16x8_splat(static_cast<int16_t>(fy));
        const v128_t r64 = wasm_i16x8_splat(64);
        for (; x + 8 <= xb; x += 8) {
          const uint8_t* p0 = r0 + x + s.ix;
          const uint8_t* p1 = r1 + x + s.ix;
          // p*(128-fx) + q*fx <= 32640 + 64: fits u16, logical shift.
          v128_t h0 = wasm_u16x8_shr(wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(wasm_u16x8_load8x8(p0), wx0),
                                                                     wasm_i16x8_mul(wasm_u16x8_load8x8(p0 + 1), wx1)),
                                                      r64), 7);
          v128_t h1 = wasm_u16x8_shr(wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_mul(wasm_u16x8_load8x8(p1), wx0),
                                                                     wasm_i16x8_mul(wasm_u16x8_load8x8(p1 + 1), wx1)),
                                                      r64), 7);
          v128_t v = wasm_i16x8_add(wasm_i16x8_mul(h0, wy0), wasm_i16x8_mul(h1, wy1));  // <= 32640
          v128_t lo = wasm_u32x4_extend_low_u16x8(v), hi = wasm_u32x4_extend_high_u16x8(v);
          wasm_v128_store(acc + x, wasm_i32x4_add(wasm_v128_load(acc + x), lo));
          wasm_v128_store(acc + x + 4, wasm_i32x4_add(wasm_v128_load(acc + x + 4), hi));
        }
      }
#endif
      for (; x < w; ++x) scalarAt(x);
    }
    uint8_t* d = dst.row(y);
    int x = 0;
#if SE_SIMD
    if (simd) {
      const v128_t mv = wasm_i32x4_splat(static_cast<int32_t>(mul)), rnd = wasm_i32x4_splat(1 << 21);
      for (; x + 8 <= w; x += 8) {
        v128_t a = wasm_u32x4_shr(wasm_i32x4_add(wasm_i32x4_mul(wasm_v128_load(acc + x), mv), rnd), 22);
        v128_t b = wasm_u32x4_shr(wasm_i32x4_add(wasm_i32x4_mul(wasm_v128_load(acc + x + 4), mv), rnd), 22);
        v128_t s16 = wasm_i16x8_narrow_i32x4(a, b);
        wasm_v128_store64_lane(d + x, wasm_u8x16_narrow_i16x8(s16, s16), 0);
      }
    }
#endif
    for (; x < w; ++x) {
      uint32_t v = (acc[x] * mul + (1u << 21)) >> 22;
      d[x] = static_cast<uint8_t>(v > 255 ? 255 : v);
    }
  }
  (void)simd;
  return Status::Ok;
}
}  // namespace

Status temporalDenoiseScalar(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst,
                             Arena& scratch) {
  return denoiseCommon(frames, shifts, n, dst, scratch, false);
}
Status temporalDenoiseSimd(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst,
                           Arena& scratch) {
  return denoiseCommon(frames, shifts, n, dst, scratch, true);
}
Status temporalDenoise(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst, Arena& scratch) {
  return denoiseCommon(frames, shifts, n, dst, scratch, simd::kEnabled);
}

}  // namespace se
