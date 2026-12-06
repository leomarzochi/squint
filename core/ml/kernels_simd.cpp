// WASM SIMD128 kernels. Integer-only, bit-identical to kernels_scalar.cpp.
// Written with wasm_simd128.h intrinsics via core/simd/simd.h (natively mapped through SIMDe).
#include "ml/kernels.h"

#if SE_SIMD

namespace se::ml {
namespace {

// 4 int32 accumulators -> requantized int32 (pre-clamp). Bit-identical to the scalar int64 formula:
// a negative acc always ends at 0 after the [0,255] clamp (m > 0), so clamp acc at 0 first and use the
// unsigned 32x32->64 multiply + logical shift (native pmuludq/psrlq; i64x2.shr_s is emulated on x86).
// The result is < 2^31 (export.py checks max|acc|*M), so the low 32 bits are exact.
inline v128_t requant4(v128_t acc, v128_t m, v128_t rnd, int shift) {
  acc = wasm_i32x4_max(acc, wasm_i32x4_splat(0));
  v128_t lo = wasm_u64x2_extmul_low_u32x4(acc, m);
  v128_t hi = wasm_u64x2_extmul_high_u32x4(acc, m);
  lo = wasm_u64x2_shr(wasm_i64x2_add(lo, rnd), shift);
  hi = wasm_u64x2_shr(wasm_i64x2_add(hi, rnd), shift);
  return wasm_i32x4_shuffle(lo, hi, 0, 2, 4, 6);
}

// 8 lanes of int32 (lo, hi) -> 8 clamped uint8 stored at o.
inline void store8(uint8_t* o, v128_t lo, v128_t hi) {
  const v128_t s16 = wasm_i16x8_narrow_i32x4(lo, hi);
  const v128_t u8 = wasm_u8x16_narrow_i16x8(s16, s16);
  wasm_v128_store64_lane(o, u8, 0);
}

}  // namespace

void conv3x3s2c1_simd(const uint8_t* in, int inStride, int inH, int inW, const int8_t* w, const int32_t* bias,
                      const int32_t* mult, int shift, int coutPad, uint8_t* out) {
  const int outH = (inH - 1) / 2 + 1, outW = (inW - 1) / 2 + 1;
  const v128_t rnd = wasm_i64x2_splat(static_cast<int64_t>(1) << (shift - 1));
  const int nb = coutPad / 8;
  for (int oy = 0; oy < outH; ++oy) {
    for (int ox = 0; ox < outW; ++ox) {
      int32_t t[10];
      const bool interior = oy > 0 && ox > 0 && oy * 2 + 1 < inH && ox * 2 + 1 < inW;
      if (interior) {
        const uint8_t* r0 = in + (oy * 2 - 1) * inStride + ox * 2 - 1;
        for (int k = 0; k < 9; ++k) t[k] = static_cast<int32_t>(r0[(k / 3) * inStride + k % 3]) - 128;
      } else {
        for (int k = 0; k < 9; ++k) {
          const int iy = oy * 2 + k / 3 - 1, ix = ox * 2 + k % 3 - 1;
          t[k] = (iy >= 0 && iy < inH && ix >= 0 && ix < inW) ? static_cast<int32_t>(in[iy * inStride + ix]) - 128 : 0;
        }
      }
      t[9] = 0;
      v128_t xp[5];
      for (int p = 0; p < 5; ++p)
        xp[p] = wasm_i32x4_splat(static_cast<int32_t>((static_cast<uint32_t>(t[2 * p]) & 0xFFFFu) |
                                                      (static_cast<uint32_t>(t[2 * p + 1]) << 16)));
      uint8_t* o = out + (static_cast<size_t>(oy) * outW + ox) * coutPad;
      for (int b = 0; b < nb; ++b) {
        v128_t lo = wasm_v128_load(bias + b * 8), hi = wasm_v128_load(bias + b * 8 + 4);
        for (int p = 0; p < 5; ++p) {
          const v128_t wv = wasm_v128_load(w + (p * coutPad + b * 8) * 2);
          lo = wasm_i32x4_add(lo, wasm_i32x4_dot_i16x8(xp[p], wasm_i16x8_extend_low_i8x16(wv)));
          hi = wasm_i32x4_add(hi, wasm_i32x4_dot_i16x8(xp[p], wasm_i16x8_extend_high_i8x16(wv)));
        }
        store8(o + b * 8, requant4(lo, wasm_v128_load(mult + b * 8), rnd, shift),
               requant4(hi, wasm_v128_load(mult + b * 8 + 4), rnd, shift));
      }
    }
  }
}

namespace {

// One channel block (8 or 16 channels) of the depthwise conv over all output pixels.
// Taps are processed in pairs: the two taps' channel vectors are byte-interleaved (a0 b0 a1 b1 ...),
// zero-extended to i16 and multiplied with the [pair][C][2] weights by i32x4.dot_i16x8_s
// (pmaddwd: 1 instruction per 8 MACs). Tap 9 has weight 0 and re-reads tap 8's pixels.
template <int CB>
void dwBlock(const uint8_t* in, int inH, int inW, int C, int stride, int d, const int8_t* w, const int32_t* bias,
             const int32_t* mult, int shift, uint8_t* out, int c0, int outH, int outW, int ox0, int ox1, v128_t rnd) {
  constexpr int NV = CB / 8;
  v128_t wk[5][2 * NV], bv[2 * NV], mv[2 * NV];
  for (int p = 0; p < 5; ++p)
    for (int j = 0; j < NV; ++j) {
      const v128_t raw = wasm_v128_load(w + (p * C + c0 + 8 * j) * 2);
      wk[p][2 * j] = wasm_i16x8_extend_low_i8x16(raw);
      wk[p][2 * j + 1] = wasm_i16x8_extend_high_i8x16(raw);
    }
  for (int j = 0; j < 2 * NV; ++j) {
    bv[j] = wasm_v128_load(bias + c0 + 4 * j);
    mv[j] = wasm_v128_load(mult + c0 + 4 * j);
  }
  ptrdiff_t off[10];
  for (int k = 0; k < 9; ++k) off[k] = (static_cast<ptrdiff_t>((k / 3 - 1) * d) * inW + (k % 3 - 1) * d) * C;
  off[9] = off[8];
  const v128_t zero = wasm_i32x4_splat(0);
  auto load = [&](const uint8_t* q) -> v128_t {
    if constexpr (NV == 2) return wasm_v128_load(q);
    else return wasm_v128_load64_zero(q);
  };
  auto pair = [&](v128_t* acc, v128_t xa, v128_t xb, int p) {
    const v128_t i0 = wasm_i8x16_shuffle(xa, xb, 0, 16, 1, 17, 2, 18, 3, 19, 4, 20, 5, 21, 6, 22, 7, 23);
    acc[0] = wasm_i32x4_add(acc[0], wasm_i32x4_dot_i16x8(wasm_u16x8_extend_low_u8x16(i0), wk[p][0]));
    acc[1] = wasm_i32x4_add(acc[1], wasm_i32x4_dot_i16x8(wasm_u16x8_extend_high_u8x16(i0), wk[p][1]));
    if constexpr (NV == 2) {
      const v128_t i1 = wasm_i8x16_shuffle(xa, xb, 8, 24, 9, 25, 10, 26, 11, 27, 12, 28, 13, 29, 14, 30, 15, 31);
      acc[2] = wasm_i32x4_add(acc[2], wasm_i32x4_dot_i16x8(wasm_u16x8_extend_low_u8x16(i1), wk[p][2]));
      acc[3] = wasm_i32x4_add(acc[3], wasm_i32x4_dot_i16x8(wasm_u16x8_extend_high_u8x16(i1), wk[p][3]));
    }
  };
  for (int oy = 0; oy < outH; ++oy) {
    const int iyc = oy * stride;
    const bool rowInterior = iyc - d >= 0 && iyc + d < inH;
    uint8_t* orow = out + static_cast<size_t>(oy) * outW * C + c0;
    for (int ox = 0; ox < outW; ++ox) {
      v128_t acc[2 * NV];
      for (int j = 0; j < 2 * NV; ++j) acc[j] = bv[j];
      const int ixc = ox * stride;
      const uint8_t* ctr = in + (static_cast<ptrdiff_t>(iyc) * inW + ixc) * C + c0;
      if (rowInterior && ox >= ox0 && ox <= ox1) {
        for (int p = 0; p < 5; ++p) pair(acc, load(ctr + off[2 * p]), load(ctr + off[2 * p + 1]), p);
      } else {
        v128_t xs[10];
        for (int k = 0; k < 10; ++k) {
          const int kk = k < 9 ? k : 8;
          const int iy = iyc + (kk / 3 - 1) * d, ix = ixc + (kk % 3 - 1) * d;
          xs[k] = (iy < 0 || iy >= inH || ix < 0 || ix >= inW) ? zero : load(ctr + off[k]);
        }
        for (int p = 0; p < 5; ++p) pair(acc, xs[2 * p], xs[2 * p + 1], p);
      }
      for (int j = 0; j < NV; ++j)
        store8(orow + static_cast<size_t>(ox) * C + 8 * j, requant4(acc[2 * j], mv[2 * j], rnd, shift),
               requant4(acc[2 * j + 1], mv[2 * j + 1], rnd, shift));
    }
  }
}

}  // namespace

void dwconv3x3_simd(const uint8_t* in, int inH, int inW, int C, int stride, int dilation, const int8_t* w,
                    const int32_t* bias, const int32_t* mult, int shift, uint8_t* out) {
  const int outH = (inH - 1) / stride + 1, outW = (inW - 1) / stride + 1;
  const v128_t rnd = wasm_i64x2_splat(static_cast<int64_t>(1) << (shift - 1));
  const int d = dilation;
  int ox0 = (d + stride - 1) / stride, ox1 = outW - 1;  // interior columns: all taps in range
  while (ox1 >= ox0 && ox1 * stride + d >= inW) --ox1;
  int c0 = 0;
  for (; c0 + 16 <= C; c0 += 16)
    dwBlock<16>(in, inH, inW, C, stride, d, w, bias, mult, shift, out, c0, outH, outW, ox0, ox1, rnd);
  for (; c0 < C; c0 += 8)
    dwBlock<8>(in, inH, inW, C, stride, d, w, bias, mult, shift, out, c0, outH, outW, ox0, ox1, rnd);
}

template <bool kI32>
static void conv1x1_simd_impl(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad,
                              const int32_t* bias, const int32_t* mult, int shift, void* outv) {
  const int pairs = cin / 2;
  const v128_t rnd = wasm_i64x2_splat(kI32 ? 0 : (static_cast<int64_t>(1) << (shift - 1)));
  for (int ob = 0; ob < coutPad / 8; ++ob) {
    const int8_t* wb = w + static_cast<size_t>(ob) * pairs * 16;
    const v128_t b_lo = wasm_v128_load(bias + ob * 8), b_hi = wasm_v128_load(bias + ob * 8 + 4);
    v128_t m_lo = b_lo, m_hi = b_hi;
    if constexpr (!kI32) {
      m_lo = wasm_v128_load(mult + ob * 8);
      m_hi = wasm_v128_load(mult + ob * 8 + 4);
    }
    auto emit = [&](int p, v128_t lo, v128_t hi) {
      if constexpr (kI32) {
        int32_t* o = static_cast<int32_t*>(outv) + static_cast<size_t>(p) * coutPad + ob * 8;
        wasm_v128_store(o, lo);
        wasm_v128_store(o + 4, hi);
      } else {
        uint8_t* o = static_cast<uint8_t*>(outv) + static_cast<size_t>(p) * coutPad + ob * 8;
        store8(o, requant4(lo, m_lo, rnd, shift), requant4(hi, m_hi, rnd, shift));
      }
    };
    int p = 0;
    for (; p + 4 <= npix; p += 4) {
      const uint8_t* x0 = in + static_cast<size_t>(p) * cin;
      const uint8_t* x1 = x0 + cin;
      const uint8_t* x2 = x1 + cin;
      const uint8_t* x3 = x2 + cin;
      v128_t a0l = b_lo, a0h = b_hi, a1l = b_lo, a1h = b_hi, a2l = b_lo, a2h = b_hi, a3l = b_lo, a3h = b_hi;
      for (int ip = 0; ip < pairs; ++ip) {
        const v128_t wv = wasm_v128_load(wb + ip * 16);
        const v128_t wl = wasm_i16x8_extend_low_i8x16(wv);
        const v128_t wh = wasm_i16x8_extend_high_i8x16(wv);
        // load16_splat gives [x0,x1]*8 bytes; zero-extend -> i16 pairs (x0,x1) in every 32-bit lane
        const v128_t v0 = wasm_u16x8_extend_low_u8x16(wasm_v128_load16_splat(x0 + 2 * ip));
        const v128_t v1 = wasm_u16x8_extend_low_u8x16(wasm_v128_load16_splat(x1 + 2 * ip));
        const v128_t v2 = wasm_u16x8_extend_low_u8x16(wasm_v128_load16_splat(x2 + 2 * ip));
        const v128_t v3 = wasm_u16x8_extend_low_u8x16(wasm_v128_load16_splat(x3 + 2 * ip));
        a0l = wasm_i32x4_add(a0l, wasm_i32x4_dot_i16x8(v0, wl));
        a0h = wasm_i32x4_add(a0h, wasm_i32x4_dot_i16x8(v0, wh));
        a1l = wasm_i32x4_add(a1l, wasm_i32x4_dot_i16x8(v1, wl));
        a1h = wasm_i32x4_add(a1h, wasm_i32x4_dot_i16x8(v1, wh));
        a2l = wasm_i32x4_add(a2l, wasm_i32x4_dot_i16x8(v2, wl));
        a2h = wasm_i32x4_add(a2h, wasm_i32x4_dot_i16x8(v2, wh));
        a3l = wasm_i32x4_add(a3l, wasm_i32x4_dot_i16x8(v3, wl));
        a3h = wasm_i32x4_add(a3h, wasm_i32x4_dot_i16x8(v3, wh));
      }
      emit(p, a0l, a0h); emit(p + 1, a1l, a1h); emit(p + 2, a2l, a2h); emit(p + 3, a3l, a3h);
    }
    for (; p < npix; ++p) {
      const uint8_t* x0 = in + static_cast<size_t>(p) * cin;
      v128_t lo = b_lo, hi = b_hi;
      for (int ip = 0; ip < pairs; ++ip) {
        const v128_t wv = wasm_v128_load(wb + ip * 16);
        const v128_t v0 = wasm_u16x8_extend_low_u8x16(wasm_v128_load16_splat(x0 + 2 * ip));
        lo = wasm_i32x4_add(lo, wasm_i32x4_dot_i16x8(v0, wasm_i16x8_extend_low_i8x16(wv)));
        hi = wasm_i32x4_add(hi, wasm_i32x4_dot_i16x8(v0, wasm_i16x8_extend_high_i8x16(wv)));
      }
      emit(p, lo, hi);
    }
  }
}

void conv1x1_simd(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                  const int32_t* mult, int shift, uint8_t* out) {
  conv1x1_simd_impl<false>(in, npix, cin, w, coutPad, bias, mult, shift, out);
}

void conv1x1_i32_simd(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                      int32_t* out) {
  conv1x1_simd_impl<true>(in, npix, cin, w, coutPad, bias, nullptr, 1, out);
}

void residualAdd_simd(const uint8_t* a, const uint8_t* b, uint8_t* out, size_t n, int32_t ma, int32_t mb, int shift) {
  const v128_t vma = wasm_i32x4_splat(ma), vmb = wasm_i32x4_splat(mb), rnd = wasm_i32x4_splat(1 << (shift - 1));
  size_t i = 0;
  for (; i + 16 <= n; i += 16) {
    const v128_t va = wasm_v128_load(a + i), vb = wasm_v128_load(b + i);
    const v128_t al = wasm_u16x8_extend_low_u8x16(va), ah = wasm_u16x8_extend_high_u8x16(va);
    const v128_t bl = wasm_u16x8_extend_low_u8x16(vb), bh = wasm_u16x8_extend_high_u8x16(vb);
    v128_t r[4];
    const v128_t as[4] = {wasm_u32x4_extend_low_u16x8(al), wasm_u32x4_extend_high_u16x8(al),
                          wasm_u32x4_extend_low_u16x8(ah), wasm_u32x4_extend_high_u16x8(ah)};
    const v128_t bs[4] = {wasm_u32x4_extend_low_u16x8(bl), wasm_u32x4_extend_high_u16x8(bl),
                          wasm_u32x4_extend_low_u16x8(bh), wasm_u32x4_extend_high_u16x8(bh)};
    for (int k = 0; k < 4; ++k)
      r[k] = wasm_i32x4_shr(wasm_i32x4_add(wasm_i32x4_add(wasm_i32x4_mul(as[k], vma), wasm_i32x4_mul(bs[k], vmb)), rnd),
                            shift);
    const v128_t s0 = wasm_i16x8_narrow_i32x4(r[0], r[1]), s1 = wasm_i16x8_narrow_i32x4(r[2], r[3]);
    wasm_v128_store(out + i, wasm_u8x16_narrow_i16x8(s0, s1));
  }
  if (i < n) residualAdd_scalar(a + i, b + i, out + i, n - i, ma, mb, shift);
}

}  // namespace se::ml
#endif  // SE_SIMD
