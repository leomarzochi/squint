// Preprocessing kernels (docs/04-vision-pipeline.md §1, §4, §5 mask, §6b). All operate on Y8
// se::ImageView, never allocate (scratch from se::Arena) and, where a SIMD path exists, expose
// `<name>Scalar` / `<name>Simd` variants that are bit-exact with each other.
//
// In-place (src == dst) is allowed for: applyLut, percentileStretch, claheLite.
#pragma once
#include <cstdint>

#include "common/types.h"
#include "frame/frame_ops.h"
#include "mem/arena.h"

namespace se {

// ---- §1 Frame statistics -------------------------------------------------------------------
// Intended input: the 1/4 downsample (320x180 for 720p), <= 1 ms on tier-low.
//  meanLuma, p2/p50/p98 (256-bin histogram), saturatedRatio (Y >= 245),
//  noiseSigma = 1.4826 * median(|Immerkaer Laplacian|) / 6   (sigma of additive Gaussian noise),
//  sharpness  = variance of the 4-neighbour Laplacian (interior pixels).
FrameStats computeStats(const ImageView& img);

void histogram256(const ImageView& img, uint32_t hist[256]);
// Smallest value v with cdf(v) >= p * total.
uint8_t histPercentile(const uint32_t hist[256], uint32_t total, float p);

// ---- §4 Contrast ----------------------------------------------------------------------------
// lo -> 0, hi -> 255 linear, clamped. hi <= lo yields the identity LUT.
void stretchLut(uint8_t lo, uint8_t hi, uint8_t lut[256]);
// Histogram percentiles of src (pLo, pHi in 0..1), then stretch. Returns the (lo, hi) used.
void percentileStretch(const ImageView& src, const ImageView& dst, float pLo = 0.02f, float pHi = 0.98f,
                       uint8_t* outLo = nullptr, uint8_t* outHi = nullptr);
// out = round(255 * (i / 255)^gamma); gamma < 1 lifts shadows (0.6-0.8 for low light).
void gammaLut(float gamma, uint8_t lut[256]);
void applyLut(const ImageView& src, const ImageView& dst, const uint8_t lut[256]);
void applyLutScalar(const ImageView& src, const ImageView& dst, const uint8_t lut[256]);
void applyLutSimd(const ImageView& src, const ImageView& dst, const uint8_t lut[256]);

// CLAHE-lite: tilesX x tilesY tiles (<= 16 each), clip limit `clip` x mean bin count,
// excess redistributed uniformly, bilinear interpolation between tile LUTs.
struct ClaheParams {
  int tilesX = 8;
  int tilesY = 8;
  float clip = 2.5f;
};
Status claheLite(const ImageView& src, const ImageView& dst, Arena& scratch, const ClaheParams& p = {});

// ---- §4 Adaptive threshold (Sauvola / Wolf-Jolion) ------------------------------------------
enum class ThresholdMethod : int32_t { Sauvola = 0, Wolf = 1 };
struct ThresholdParams {
  int window = 15;          // odd, ~2-3 modules; radius = window / 2 (clamped at borders)
  float k = 0.34f;          // cascade sweeps {0.2, 0.34, 0.5}
  float R = 128.f;          // Sauvola dynamic range of the std-dev (Wolf uses the max std instead)
  ThresholdMethod method = ThresholdMethod::Sauvola;
  bool outputThreshold = false;  // true: dst = clamp(T) instead of the binary image
};
// Binary output: dst = 255 where src > T (background/paper), 0 where src <= T (ink).
//   Sauvola: T = m * (1 + k * (s / R - 1))
//   Wolf:    T = (1 - k) m + k M + k (s / maxS) (m - M),  M = image min, maxS = max window std
Status sauvola(const ImageView& src, const ImageView& dst, const ThresholdParams& p, Arena& scratch);
// Same, reusing a precomputed integral + squared integral (computeIntegral(src, a, true)) so a
// k sweep pays for the integral once.
Status sauvolaWithIntegral(const ImageView& src, const IntegralImage& ii, const ImageView& dst,
                           const ThresholdParams& p);

// ---- §4 Along-bar smoothing (1D codes) ------------------------------------------------------
// Vertical box mean of radius r (2r+1 taps, border-normalized) on a crop whose bars are vertical
// (scan along x). Averages noise along the bars without touching the bar edges: on contrast-15%
// Code 128 (GT crops, bench/cli se-probe) r = 5 reads 33 / 38 vs 26 raw. dst may not alias src.
Status smoothAlongBars(const ImageView& src, const ImageView& dst, int radius, Arena& scratch);

// ---- §5 Glare mask --------------------------------------------------------------------------
struct GlareParams {
  uint8_t threshold = 245;  // saturated if Y >= threshold
  int dilate = 2;           // square dilation radius (px)
  int openRadius = 1;       // opening of the saturated set before dilation (drops noise speckles); 0 = off
  int bloomRadius = 2;      // extra ring around the dilated mask checked for blooming
  int bloomGrad = 0;        // ring pixel masked if |gx| + |gy| >= bloomGrad; 0 disables
  // Overexposed paper is not glare. Per 8x8 block, over a (2*paperTileRadius+1)^2-block tile: if the
  // tile shows ink (min Y < structureDark) and holds no paper plateau (fewer than plateauFrac of its
  // pixels are flat -- |gx|+|gy| < plateauGrad -- and lie in [mid(ink, 255), threshold)), the paper
  // itself is the saturation level and the block's mask is cleared. Specular glare is added light:
  // the paper around it stays unsaturated (a plateau), or the ink under it is washed out (no dark
  // pixel). structureDark = 0 disables (wave-1 behaviour).
  uint8_t structureDark = 185;
  int paperTileRadius = 2;    // blocks: ink tile 40x40 px
  int plateauTileRadius = 4;  // blocks: plateau tile 72x72 px (must exceed the glare halo width)
  int plateauGrad = 20;
  float plateauFrac = 0.03f;
};
// dst = 255 where masked, 0 elsewhere. Returns the masked fraction (0..1), -1 on error.
float glareMask(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p = {});
float glareMaskScalar(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p = {});
float glareMaskSimd(const ImageView& src, const ImageView& dst, Arena& scratch, const GlareParams& p = {});

// ---- §4 Temporal denoise ---------------------------------------------------------------------
// dst(x, y) = mean_i frames[i](x + shifts[i].x, y + shifts[i].y), bilinear (1/128 px steps),
// border clamped. n in [1, 16]; all frames >= dst size is NOT required (coords are clamped
// per frame). Registration (shift estimation) is the caller's job (track + phase correlation).
Status temporalDenoise(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst, Arena& scratch);
Status temporalDenoiseScalar(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst,
                             Arena& scratch);
Status temporalDenoiseSimd(const ImageView* frames, const PointF* shifts, int n, const ImageView& dst,
                           Arena& scratch);

// ---- §6b Deblur ------------------------------------------------------------------------------
struct MotionPsf {
  float angleRad = 0;    // motion direction in image coords (x right, y down), in [0, pi)
  float lengthPx = 0;    // linear (box) PSF length; 0 = no motion blur detected
  float confidence = 0;  // 0..1 (depth of the spectral zero)
  float anisotropy = 0;  // structure-tensor coherence used for the direction
};
// Direction: weakest-gradient axis of the ROI structure tensor (or `angleHintRad` if finite,
// e.g. from track velocity). Length: first zero of the averaged 1D power spectrum along the
// direction (rows of a rotated crop, Hann window, radix-2 FFT).
MotionPsf estimateMotionPsf(const ImageView& roi, Arena& scratch, float angleHintRad = 1e30f);

// 1D Wiener deconvolution of a linear box PSF of `lengthPx` along `angleRad`. snr is the linear
// signal/noise power ratio (e.g. (contrast / noiseSigma)^2, typically 30..1000). Angles off the
// x axis are handled by rotating into a working buffer and back (two bilinear resamples).
// FFT per row (radix-2, padded to a power of two with mirrored borders). dst may not alias src.
Status wienerDeblur1D(const ImageView& src, const ImageView& dst, float angleRad, float lengthPx, float snr,
                      Arena& scratch);
// Blind blur length along x for a 1D code crop with the bars vertical (scan along x): sweeps box
// lengths 1.5..maxLenPx (0.5 px steps), Wiener-deconvolves the mean row profile with each and keeps
// the one whose central profile is most two-level (between-class / total variance). Returns 0 when
// no length beats the raw profile. *outGain (optional) = binarity gain over the raw profile.
// Cost: one FFT pair per length on a <= 4096 profile (~0.1-0.3 ms for a 600 px crop).
float estimateBlurLength1D(const ImageView& roi, float snr, Arena& scratch, float maxLenPx = 16.f,
                           float* outGain = nullptr);
// Defocus: Gaussian PSF (sigma px), Wiener applied separably (rows, then columns).
Status gaussianDeblur(const ImageView& src, const ImageView& dst, float sigma, float snr, Arena& scratch);

// Radix-2 complex FFT helper (exposed for tests and other modules).
struct Fft {
  int n = 0, log2n = 0;
  float* cosT = nullptr;  // n (per-stage contiguous twiddles)
  float* sinT = nullptr;  // n
  uint16_t* rev = nullptr;
  // n must be a power of two in [2, 4096]. Tables come from `a`.
  Status init(int n, Arena& a);
  // In-place; inverse=true computes the unnormalized inverse (caller divides by n).
  void run(float* re, float* im, bool inverse) const;
};

}  // namespace se
