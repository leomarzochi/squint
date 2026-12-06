// int8 kernels of the localizer runtime. NHWC uint8 activations (zero-point 0), int8 weights,
// int32 accumulators, fixed-point requant (int64 product, one shift per layer, clamp [0,255] = ReLU6).
// Each kernel has a scalar reference (*_scalar) and, when compiled with -msimd128, a WASM SIMD path
// (*_simd). Both produce bit-identical results (integer arithmetic only); see test_ml.
#pragma once
#include "simd/simd.h"
#include <cstddef>
#include <cstdint>

namespace se::ml {

inline uint8_t requantize(int32_t acc, int32_t mult, int shift) {
  const int64_t v = (static_cast<int64_t>(acc) * mult + (static_cast<int64_t>(1) << (shift - 1))) >> shift;
  return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

// First layer: 3x3 stride 2, 1 input channel (uint8 image, value u-128, padding = 128 grey),
// out NHWC [outH][outW][coutPad]. w packed [5 tap-pairs][coutPad][2].
void conv3x3s2c1_scalar(const uint8_t* in, int inStride, int inH, int inW, const int8_t* w, const int32_t* bias,
                        const int32_t* mult, int shift, int coutPad, uint8_t* out);
// Depthwise 3x3, stride 1/2, dilation 1/2, pad = dilation. C multiple of 8. w packed [5 tap-pairs][C][2].
void dwconv3x3_scalar(const uint8_t* in, int inH, int inW, int C, int stride, int dilation, const int8_t* w,
                      const int32_t* bias, const int32_t* mult, int shift, uint8_t* out);
// Pointwise int8 GEMM over npix pixels: in [npix][cin], out [npix][coutPad]. w packed [coutPad/8][cin/2][8][2].
void conv1x1_scalar(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                    const int32_t* mult, int shift, uint8_t* out);
// Same, raw int32 output (head).
void conv1x1_i32_scalar(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                        int32_t* out);
// out[i] = clamp((a[i]*ma + b[i]*mb + 2^(shift-1)) >> shift, 0, 255); out may alias b (in place).
void residualAdd_scalar(const uint8_t* a, const uint8_t* b, uint8_t* out, size_t n, int32_t ma, int32_t mb, int shift);

#if SE_SIMD  // WASM SIMD128, or natively via SIMDe (core/simd/simd.h)
#define SE_ML_HAVE_SIMD 1
void conv3x3s2c1_simd(const uint8_t* in, int inStride, int inH, int inW, const int8_t* w, const int32_t* bias,
                      const int32_t* mult, int shift, int coutPad, uint8_t* out);
void dwconv3x3_simd(const uint8_t* in, int inH, int inW, int C, int stride, int dilation, const int8_t* w,
                    const int32_t* bias, const int32_t* mult, int shift, uint8_t* out);
void conv1x1_simd(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                  const int32_t* mult, int shift, uint8_t* out);
void conv1x1_i32_simd(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                      int32_t* out);
void residualAdd_simd(const uint8_t* a, const uint8_t* b, uint8_t* out, size_t n, int32_t ma, int32_t mb, int shift);
#else
#define SE_ML_HAVE_SIMD 0
#endif

}  // namespace se::ml
