// Scalar reference kernels (bit-exact with ml/localizer/reference_infer.py).
#include "ml/kernels.h"

namespace se::ml {

void conv3x3s2c1_scalar(const uint8_t* in, int inStride, int inH, int inW, const int8_t* w, const int32_t* bias,
                        const int32_t* mult, int shift, int coutPad, uint8_t* out) {
  const int outH = (inH - 1) / 2 + 1, outW = (inW - 1) / 2 + 1;
  for (int oy = 0; oy < outH; ++oy) {
    for (int ox = 0; ox < outW; ++ox) {
      int32_t t[10];
      for (int k = 0; k < 9; ++k) {
        const int iy = oy * 2 + k / 3 - 1, ix = ox * 2 + k % 3 - 1;
        t[k] = (iy >= 0 && iy < inH && ix >= 0 && ix < inW) ? static_cast<int32_t>(in[iy * inStride + ix]) - 128 : 0;
      }
      t[9] = 0;
      uint8_t* o = out + (static_cast<size_t>(oy) * outW + ox) * coutPad;
      for (int c = 0; c < coutPad; ++c) {
        int32_t acc = bias[c];
        for (int p = 0; p < 5; ++p) {
          const int8_t* wp = w + (p * coutPad + c) * 2;
          acc += t[2 * p] * wp[0] + t[2 * p + 1] * wp[1];
        }
        o[c] = requantize(acc, mult[c], shift);
      }
    }
  }
}

void dwconv3x3_scalar(const uint8_t* in, int inH, int inW, int C, int stride, int dilation, const int8_t* w,
                      const int32_t* bias, const int32_t* mult, int shift, uint8_t* out) {
  const int outH = (inH - 1) / stride + 1, outW = (inW - 1) / stride + 1;
  for (int oy = 0; oy < outH; ++oy) {
    for (int ox = 0; ox < outW; ++ox) {
      uint8_t* o = out + (static_cast<size_t>(oy) * outW + ox) * C;
      for (int c = 0; c < C; ++c) {
        int32_t acc = bias[c];
        for (int k = 0; k < 9; ++k) {
          const int iy = oy * stride + (k / 3 - 1) * dilation, ix = ox * stride + (k % 3 - 1) * dilation;
          if (iy < 0 || iy >= inH || ix < 0 || ix >= inW) continue;  // pad value 0 contributes 0
          acc += static_cast<int32_t>(in[(static_cast<size_t>(iy) * inW + ix) * C + c]) * w[((k / 2) * C + c) * 2 + (k % 2)];
        }
        o[c] = requantize(acc, mult[c], shift);
      }
    }
  }
}

template <bool kI32>
static void conv1x1_impl(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                         const int32_t* mult, int shift, void* outv) {
  const int pairs = cin / 2;
  for (int p = 0; p < npix; ++p) {
    const uint8_t* x = in + static_cast<size_t>(p) * cin;
    for (int ob = 0; ob < coutPad / 8; ++ob) {
      int32_t acc[8];
      for (int j = 0; j < 8; ++j) acc[j] = bias[ob * 8 + j];
      const int8_t* wb = w + static_cast<size_t>(ob) * pairs * 16;
      for (int ip = 0; ip < pairs; ++ip) {
        const int32_t x0 = x[2 * ip], x1 = x[2 * ip + 1];
        const int8_t* wp = wb + ip * 16;
        for (int j = 0; j < 8; ++j) acc[j] += x0 * wp[2 * j] + x1 * wp[2 * j + 1];
      }
      if constexpr (kI32) {
        int32_t* o = static_cast<int32_t*>(outv) + static_cast<size_t>(p) * coutPad + ob * 8;
        for (int j = 0; j < 8; ++j) o[j] = acc[j];
      } else {
        uint8_t* o = static_cast<uint8_t*>(outv) + static_cast<size_t>(p) * coutPad + ob * 8;
        for (int j = 0; j < 8; ++j) o[j] = requantize(acc[j], mult[ob * 8 + j], shift);
      }
    }
  }
}

void conv1x1_scalar(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                    const int32_t* mult, int shift, uint8_t* out) {
  conv1x1_impl<false>(in, npix, cin, w, coutPad, bias, mult, shift, out);
}

void conv1x1_i32_scalar(const uint8_t* in, int npix, int cin, const int8_t* w, int coutPad, const int32_t* bias,
                        int32_t* out) {
  conv1x1_impl<true>(in, npix, cin, w, coutPad, bias, nullptr, 0, out);
}

void residualAdd_scalar(const uint8_t* a, const uint8_t* b, uint8_t* out, size_t n, int32_t ma, int32_t mb, int shift) {
  const int32_t rnd = 1 << (shift - 1);
  for (size_t i = 0; i < n; ++i) {
    const int32_t v = (a[i] * ma + b[i] * mb + rnd) >> shift;
    out[i] = static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
  }
}

}  // namespace se::ml
