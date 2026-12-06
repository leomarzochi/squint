// Y8 frame operations on se::ImageView. No heap allocation: scratch comes from an se::Arena.
//
// Each kernel with a SIMD path also exposes `<name>Scalar` (the reference) and, when SE_SIMD,
// `<name>Simd`. The un-suffixed function dispatches to the fastest path. Paths are bit-exact.
#pragma once
#include <cstdint>

#include "common/types.h"
#include "mem/arena.h"

namespace se {

// Allocate a Y8 image (64-byte aligned, stride padded to 16) from the arena.
inline ImageView makeImage(Arena& a, int w, int h) { return a.allocImage(w, h); }
// Sub-view (no copy). Caller guarantees the rect is inside `v`.
inline ImageView subView(const ImageView& v, int x, int y, int w, int h) {
  return ImageView{v.data + static_cast<ptrdiff_t>(y) * v.stride + x, w, h, v.stride};
}
void copyImage(const ImageView& src, const ImageView& dst);  // same w,h

// ---- RGBA -> Y ---------------------------------------------------------------------------
// Y = (77 R + 150 G + 29 B + 128) >> 8   (BT.601 luma, 8-bit weights). Alpha ignored.
// `rgbaStride` in bytes. dst must be w x h.
void rgbaToY(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst);
void rgbaToYScalar(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst);
void rgbaToYSimd(const uint8_t* rgba, int w, int h, int rgbaStride, const ImageView& dst);

// ---- Downsampling --------------------------------------------------------------------------
// 2x2 box: dst(x,y) = (sum of 4 + 2) >> 2. dst must be (src.w/2) x (src.h/2) (floor).
void downsample2x(const ImageView& src, const ImageView& dst);
void downsample2xScalar(const ImageView& src, const ImageView& dst);
void downsample2xSimd(const ImageView& src, const ImageView& dst);

// Area (box) downsample to an arbitrary dst size <= src size. Each dst pixel averages the
// integer source box [floor(x*sw/dw), floor((x+1)*sw/dw)) x [...] with rounding.
// Exact 2x uses downsample2x. Returns InvalidArgument if dst is larger than src.
Status downsampleTo(const ImageView& src, const ImageView& dst);

// ---- Polarity --------------------------------------------------------------------------------
// dst = 255 - src (light-on-dark codes: the cascade's inverted-polarity step re-runs the finders /
// decoders on the inverted ROI). dst may alias src. SIMD.
void invertImage(const ImageView& src, const ImageView& dst);

// ---- Geometry ------------------------------------------------------------------------------
// Maps `quad` (p0 TL, p1 TR, p2 BR, p3 BL in src pixel coords; pixel i covers [i, i+1)) onto
// the axis-aligned outW x outH rect of dst via a homography, with bilinear sampling.
// Samples outside src are clamped to the border. dst must be outW x outH.
// For 1D codes pass the quad so that bars become vertical (scan line along +x).
Status cropRotated(const ImageView& src, const Quad& quad, int outW, int outH, const ImageView& dst);

// Bicubic (Catmull-Rom, a = -0.5) 2x upsample. dst must be (2 src.w) x (2 src.h).
// Fixed-point (exact 1/128 taps), border clamped. Scratch: 4 * src.h * 2 src.w bytes (+pad).
Status upsample2xBicubic(const ImageView& src, const ImageView& dst, Arena& scratch);
Status upsample2xBicubicScalar(const ImageView& src, const ImageView& dst, Arena& scratch);
Status upsample2xBicubicSimd(const ImageView& src, const ImageView& dst, Arena& scratch);

// ---- Integral images ------------------------------------------------------------------------
// (w+1) x (h+1) tables with a zero first row/column: sum(x0,y0,x1,y1) over [x0,x1) x [y0,y1).
// uint32 sums are exact up to 16.8 Mpx; squared sums are uint64.
struct IntegralImage {
  uint32_t* sum = nullptr;  // (w+1)*(h+1), row stride `stride` elements
  uint64_t* sq = nullptr;   // optional, same layout
  int w = 0, h = 0, stride = 0;

  uint32_t boxSum(int x0, int y0, int x1, int y1) const {
    const uint32_t* a = sum + static_cast<ptrdiff_t>(y0) * stride;
    const uint32_t* b = sum + static_cast<ptrdiff_t>(y1) * stride;
    return b[x1] - b[x0] - a[x1] + a[x0];
  }
  uint64_t boxSq(int x0, int y0, int x1, int y1) const {
    const uint64_t* a = sq + static_cast<ptrdiff_t>(y0) * stride;
    const uint64_t* b = sq + static_cast<ptrdiff_t>(y1) * stride;
    return b[x1] - b[x0] - a[x1] + a[x0];
  }
};

// Allocates the tables from `a` (sq only if withSq) and computes them. Returns an empty
// IntegralImage (sum == nullptr) if the arena is exhausted.
IntegralImage computeIntegral(const ImageView& src, Arena& a, bool withSq);
// Compute into caller-provided tables (stride >= w+1).
void integralImage(const ImageView& src, uint32_t* sum, int stride);
void integralImageSq(const ImageView& src, uint32_t* sum, uint64_t* sq, int stride);

}  // namespace se
