// Per-kernel timings (status/A.md). Native: ./se_kernel_bench ; WASM: node se_kernel_bench.js
// Best of N runs, ms. Frame-level kernels at 1280x720, ROI kernels at 256x128 (typical crop).
#include <algorithm>
#include <cstdio>

#include "api/clock.h"
#include "frame/frame_ops.h"
#include "preprocess/preprocess.h"
#include "simd/parity.h"
#include "simd/simd.h"

using namespace se;

template <class F>
static double med(F&& f, int n = 25) {
  double t[64];
  f();
  for (int i = 0; i < n; ++i) {
    double a = nowMs();
    f();
    t[i] = nowMs() - a;
  }
  std::sort(t, t + n);
  return t[0];  // best-of-N: the shared build machine is heavily loaded
}

#define ROW(name, size, expr) std::printf("| %-34s | %-9s | %8.3f |\n", name, size, med([&] { expr; }))

int main() {
  Arena a;
  if (a.init(96u << 20) != Status::Ok) return 1;
  parity::Rng rng(1);
  ImageView f = a.allocImage(1280, 720), d2 = a.allocImage(640, 360), q = a.allocImage(320, 180);
  parity::fillRandom(f, rng);
  auto* rgba = a.allocArray<uint8_t>(1280 * 720 * 4);
  parity::fillRandom(rgba, 1280 * 720 * 4, rng);
  ImageView roi = a.allocImage(256, 128), o = a.allocImage(256, 128), up = a.allocImage(512, 256);
  for (int y = 0; y < 128; ++y)
    for (int x = 0; x < 256; ++x) roi.row(y)[x] = static_cast<uint8_t>(((x / 3) & 1) ? 200 : 40) ^ (rng.u8() & 15);
  uint8_t lut[256];
  gammaLut(0.7f, lut);
  Quad qd{{{100, 100}, {400, 140}, {380, 300}, {90, 260}}};
  ImageView fr[4] = {roi, roi, roi, roi};
  PointF sh[4] = {{0, 0}, {1.5f, 0.25f}, {-0.5f, 1}, {2, -1}};
  ThresholdParams tp;
  tp.window = 15;

  std::printf("backend: %s\n\n| kernel | size | ms |\n|---|---|---|\n", simd::backend());
  ROW("rgbaToY scalar", "1280x720", rgbaToYScalar(rgba, 1280, 720, 5120, f));
  ROW("rgbaToY simd", "1280x720", rgbaToYSimd(rgba, 1280, 720, 5120, f));
  ROW("downsample2x scalar", "1280x720", downsample2xScalar(f, d2));
  ROW("downsample2x simd", "1280x720", downsample2xSimd(f, d2));
  ROW("downsampleTo 320x180", "1280x720", (void)downsampleTo(f, q));
  ROW("downsampleTo 160x120", "1280x720", (void)downsampleTo(f, a.allocImage(160, 120)));
  ROW("integral sum", "1280x720", { ArenaScope s(a); (void)computeIntegral(f, a, false); });
  ROW("integral sum+sq", "1280x720", { ArenaScope s(a); (void)computeIntegral(f, a, true); });
  ROW("computeStats", "320x180", (void)computeStats(q));
  ROW("downsampleTo+computeStats", "1280x720", { (void)downsampleTo(f, q); (void)computeStats(q); });
  ROW("cropRotated", "256x128", (void)cropRotated(f, qd, 256, 128, o));
  ROW("upsample2xBicubic scalar", "256x128", (void)upsample2xBicubicScalar(roi, up, a));
  ROW("upsample2xBicubic simd", "256x128", (void)upsample2xBicubicSimd(roi, up, a));
  ROW("percentileStretch", "256x128", percentileStretch(roi, o));
  ROW("applyLut scalar", "256x128", applyLutScalar(roi, o, lut));
  ROW("applyLut simd", "256x128", applyLutSimd(roi, o, lut));
  ROW("applyLut scalar", "1280x720", applyLutScalar(f, f, lut));
  ROW("applyLut simd", "1280x720", applyLutSimd(f, f, lut));
  ROW("claheLite 8x8", "256x128", (void)claheLite(roi, o, a));
  ROW("sauvola w15", "256x128", (void)sauvola(roi, o, tp, a));
  tp.method = ThresholdMethod::Wolf;
  ROW("wolf w15", "256x128", (void)sauvola(roi, o, tp, a));
  ROW("glareMask scalar", "256x128", (void)glareMaskScalar(roi, o, a));
  ROW("glareMask simd", "256x128", (void)glareMaskSimd(roi, o, a));
  ROW("glareMask simd", "1280x720", (void)glareMaskSimd(f, d2.data ? a.allocImage(1280, 720) : f, a));
  ROW("temporalDenoise n=4 scalar", "256x128", (void)temporalDenoiseScalar(fr, sh, 4, o, a));
  ROW("temporalDenoise n=4 simd", "256x128", (void)temporalDenoiseSimd(fr, sh, 4, o, a));
  ROW("estimateMotionPsf", "256x128", (void)estimateMotionPsf(roi, a));
  ROW("wienerDeblur1D 0 deg L=7", "256x128", (void)wienerDeblur1D(roi, o, 0.f, 7.f, 100.f, a));
  ROW("wienerDeblur1D 30 deg L=7", "256x128", (void)wienerDeblur1D(roi, o, 0.52f, 7.f, 100.f, a));
  ROW("gaussianDeblur sigma=1.5", "256x128", (void)gaussianDeblur(roi, o, 1.5f, 100.f, a));
  return 0;
}
