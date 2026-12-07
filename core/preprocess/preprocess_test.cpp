#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

#include "doctest.h"
#include "mem/malloc_counter.h"
#include "preprocess/preprocess.h"
#include "simd/parity.h"

using namespace se;
using se::parity::Rng;

namespace {
constexpr double kPi = 3.14159265358979323846;

struct Fixture {
  Arena arena;
  Fixture() { REQUIRE(arena.init(64u << 20) == Status::Ok); }
  ImageView img(int w, int h, int fill = -1) {
    ImageView v = arena.allocImage(w, h);
    REQUIRE(v.data);
    if (fill >= 0)
      for (int y = 0; y < h; ++y) std::memset(v.row(y), fill, static_cast<size_t>(w));
    return v;
  }
};

float gauss(Rng& r) {
  float u1 = (r.next() >> 8) * (1.0f / 16777216.0f) + 1e-7f, u2 = (r.next() >> 8) * (1.0f / 16777216.0f);
  return std::sqrt(-2 * std::log(u1)) * std::cos(2 * static_cast<float>(kPi) * u2);
}
uint8_t sat(double v) { return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : std::lround(v))); }

double rmse(const ImageView& a, const ImageView& b, int margin) {
  double s = 0;
  int n = 0;
  for (int y = margin; y < a.h - margin; ++y)
    for (int x = margin; x < a.w - margin; ++x) {
      double d = double(a.at(x, y)) - b.at(x, y);
      s += d * d;
      ++n;
    }
  return std::sqrt(s / n);
}

double stddev(const ImageView& a) {
  double s = 0, q = 0;
  for (int y = 0; y < a.h; ++y)
    for (int x = 0; x < a.w; ++x) {
      s += a.at(x, y);
      q += double(a.at(x, y)) * a.at(x, y);
    }
  double n = double(a.w) * a.h, m = s / n;
  return std::sqrt(q / n - m * m);
}

// Random 1D bar pattern (module 1..4 px * unit), rows identical.
void bars(const ImageView& v, uint32_t seed, int unit, uint8_t dark = 30, uint8_t light = 220) {
  Rng r(seed);
  int x = 0;
  bool black = true;
  while (x < v.w) {
    int len = unit * r.range(1, 4);
    for (int i = 0; i < len && x < v.w; ++i, ++x)
      for (int y = 0; y < v.h; ++y) v.row(y)[x] = black ? dark : light;
    black = !black;
  }
}

// Box blur of length L (odd, integer) along x, border clamped.
void boxBlurX(const ImageView& s, const ImageView& d, int L) {
  for (int y = 0; y < s.h; ++y)
    for (int x = 0; x < s.w; ++x) {
      int acc = 0;
      for (int j = -L / 2; j <= L / 2; ++j) acc += s.at(std::min(std::max(x + j, 0), s.w - 1), y);
      d.row(y)[x] = sat(double(acc) / L);
    }
}
void boxBlurY(const ImageView& s, const ImageView& d, int L) {
  for (int y = 0; y < s.h; ++y)
    for (int x = 0; x < s.w; ++x) {
      int acc = 0;
      for (int j = -L / 2; j <= L / 2; ++j) acc += s.at(x, std::min(std::max(y + j, 0), s.h - 1));
      d.row(y)[x] = sat(double(acc) / L);
    }
}
double bilinear(const ImageView& s, double x, double y) {
  x = std::min(std::max(x, 0.0), s.w - 1.0);
  y = std::min(std::max(y, 0.0), s.h - 1.0);
  int ix = int(x), iy = int(y);
  int ix1 = std::min(ix + 1, s.w - 1), iy1 = std::min(iy + 1, s.h - 1);
  double fx = x - ix, fy = y - iy;
  return (s.at(ix, iy) * (1 - fx) + s.at(ix1, iy) * fx) * (1 - fy) + (s.at(ix, iy1) * (1 - fx) + s.at(ix1, iy1) * fx) * fy;
}
// Linear motion blur of length L along angle a (sampled every 0.25 px).
void motionBlur(const ImageView& s, const ImageView& d, double L, double a) {
  const int K = int(L * 4);
  for (int y = 0; y < s.h; ++y)
    for (int x = 0; x < s.w; ++x) {
      double acc = 0;
      for (int k = 0; k < K; ++k) {
        double t = (k + 0.5) / K * L - L / 2;
        acc += bilinear(s, x + t * std::cos(a), y + t * std::sin(a));
      }
      d.row(y)[x] = sat(acc / K);
    }
}
void gaussBlur(const ImageView& s, const ImageView& d, double sigma, Fixture& f) {
  int R = int(std::ceil(3 * sigma));
  double w[64], sum = 0;
  for (int j = -R; j <= R; ++j) sum += (w[j + R] = std::exp(-0.5 * j * j / (sigma * sigma)));
  ImageView t = f.img(s.w, s.h);
  for (int y = 0; y < s.h; ++y)
    for (int x = 0; x < s.w; ++x) {
      double acc = 0;
      for (int j = -R; j <= R; ++j) acc += w[j + R] * s.at(std::min(std::max(x + j, 0), s.w - 1), y);
      t.row(y)[x] = sat(acc / sum);
    }
  for (int y = 0; y < s.h; ++y)
    for (int x = 0; x < s.w; ++x) {
      double acc = 0;
      for (int j = -R; j <= R; ++j) acc += w[j + R] * t.at(x, std::min(std::max(y + j, 0), s.h - 1));
      d.row(y)[x] = sat(acc / sum);
    }
}
void addNoise(const ImageView& v, float sigma, uint32_t seed) {
  Rng r(seed);
  for (int y = 0; y < v.h; ++y)
    for (int x = 0; x < v.w; ++x) v.row(y)[x] = sat(v.at(x, y) + sigma * gauss(r));
}
}  // namespace

// ---------------------------------------------------------------------------------------------
TEST_CASE("computeStats: constant, noise, saturation, sharpness") {
  Fixture f;
  ImageView c = f.img(320, 180, 100);
  FrameStats s = computeStats(c);
  CHECK(s.meanLuma == doctest::Approx(100));
  CHECK(s.p2 == 100);
  CHECK(s.p50 == 100);
  CHECK(s.p98 == 100);
  CHECK(s.noiseSigma < 0.5f);
  CHECK(s.sharpness == doctest::Approx(0));
  CHECK(s.saturatedRatio == 0);

  for (float sigma : {3.f, 8.f, 15.f}) {
    ImageView n = f.img(320, 180, 128);
    addNoise(n, sigma, 11);
    FrameStats sn = computeStats(n);
    CHECK(sn.noiseSigma == doctest::Approx(sigma).epsilon(0.12));
    CHECK(sn.meanLuma == doctest::Approx(128).epsilon(0.02));
  }

  ImageView half = f.img(100, 100, 50);
  for (int y = 0; y < 50; ++y) std::memset(half.row(y), 250, 100);
  FrameStats sh = computeStats(half);
  CHECK(sh.saturatedRatio == doctest::Approx(0.5));
  CHECK(sh.p2 == 50);
  CHECK(sh.p98 == 250);

  // Sharp bars have a larger Laplacian variance than blurred ones.
  ImageView b = f.img(320, 180), bb = f.img(320, 180);
  bars(b, 5, 3);
  gaussBlur(b, bb, 2.0, f);
  CHECK(computeStats(b).sharpness > 4 * computeStats(bb).sharpness);
}

TEST_CASE("percentile stretch and gamma LUT") {
  Fixture f;
  ImageView v = f.img(200, 100);
  Rng r(3);
  for (int y = 0; y < 100; ++y)
    for (int x = 0; x < 200; ++x) v.row(y)[x] = static_cast<uint8_t>(100 + r.range(0, 40));
  ImageView o = f.img(200, 100);
  uint8_t lo, hi;
  percentileStretch(v, o, 0.02f, 0.98f, &lo, &hi);
  CHECK(lo <= 102);
  CHECK(hi >= 138);
  CHECK(stddev(o) > 5 * stddev(v));
  uint32_t hist[256];
  histogram256(o, hist);
  CHECK(hist[0] > 0);
  CHECK(hist[255] > 0);
  // in place
  percentileStretch(v, v);
  CHECK(se::parity::compare(v, o).ok);

  uint8_t lut[256];
  gammaLut(1.0f, lut);
  for (int i = 0; i < 256; ++i) CHECK(lut[i] == i);
  gammaLut(0.5f, lut);
  CHECK(lut[64] == 128);
  CHECK(lut[0] == 0);
  CHECK(lut[255] == 255);
  for (int i = 1; i < 256; ++i) CHECK(lut[i] >= lut[i - 1]);
  stretchLut(10, 10, lut);
  CHECK(lut[77] == 77);
}

TEST_CASE("applyLut SIMD parity") {
  Fixture f;
  uint8_t lut[256];
  Rng r(17);
  se::parity::fillRandom(lut, 256, r);
  for (int w : {1, 15, 16, 17, 100, 1280}) {
    ImageView s = f.img(w, 5), a = f.img(w, 5), b = f.img(w, 5);
    se::parity::fillRandom(s, r);
    applyLutScalar(s, a, lut);
    applyLutSimd(s, b, lut);
    auto m = se::parity::compare(a, b);
    CHECK_MESSAGE(m.ok, se::parity::describe(m));
    CHECK(a.at(w - 1, 4) == lut[s.at(w - 1, 4)]);
  }
}

TEST_CASE("claheLite raises local contrast under uneven lighting") {
  Fixture f;
  const int w = 256, h = 128;
  ImageView v = f.img(w, h), o = f.img(w, h);
  // Low-contrast checker (amplitude 8) on a strong horizontal illumination ramp.
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      int base = 40 + x * 150 / w;
      int c = (((x / 8) + (y / 8)) & 1) ? 8 : -8;
      v.row(y)[x] = static_cast<uint8_t>(base + c);
    }
  REQUIRE(claheLite(v, o, f.arena) == Status::Ok);
  // Local contrast in each tile: mean |difference| between adjacent checker cells.
  auto localContrast = [&](const ImageView& im, int x0) {
    double s = 0;
    int n = 0;
    for (int y = 4; y < h; y += 16)
      for (int x = x0 + 4; x < x0 + 28; x += 8) {
        s += std::abs(int(im.at(x, y)) - int(im.at(x + 8, y)));
        ++n;
      }
    return s / n;
  };
  for (int x0 : {0, 96, 200}) CHECK(localContrast(o, x0) > 2.5 * localContrast(v, x0));
  // in-place matches out-of-place
  ImageView c = f.img(w, h);
  copyImage(v, c);
  REQUIRE(claheLite(c, c, f.arena) == Status::Ok);
  CHECK(se::parity::compare(c, o).ok);
  ClaheParams bad;
  bad.tilesX = 0;
  CHECK(claheLite(v, o, f.arena, bad) == Status::InvalidArgument);
  // Interpolation is continuous: no tile seams (max horizontal step on a smooth ramp is small).
  ImageView ramp = f.img(w, h), ro = f.img(w, h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) ramp.row(y)[x] = static_cast<uint8_t>(60 + (x + y) / 4);
  REQUIRE(claheLite(ramp, ro, f.arena) == Status::Ok);
  int maxStep = 0;
  for (int y = 0; y < h; ++y)
    for (int x = 1; x < w; ++x) maxStep = std::max(maxStep, std::abs(int(ro.at(x, y)) - int(ro.at(x - 1, y))));
  CHECK(maxStep <= 12);
}

TEST_CASE("sauvola / wolf binarize bars under an illumination gradient") {
  Fixture f;
  const int w = 300, h = 60;
  ImageView truth = f.img(w, h), v = f.img(w, h), o = f.img(w, h);
  bars(truth, 21, 4, 0, 255);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      double illum = 0.25 + 0.75 * x / w;  // 4x brightness change
      double refl = truth.at(x, y) ? 0.85 : 0.2;
      v.row(y)[x] = sat(255 * illum * refl);
    }
  addNoise(v, 3, 2);
  auto agreement = [&](const ImageView& b) {
    int ok = 0;
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) ok += (b.at(x, y) != 0) == (truth.at(x, y) != 0);
    return double(ok) / (w * h);
  };
  // A global threshold fails on this input.
  {
    ImageView g = f.img(w, h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) g.row(y)[x] = v.at(x, y) > 100 ? 255 : 0;
    CHECK(agreement(g) < 0.85);
  }
  ThresholdParams p;
  p.window = 25;
  for (float k : {0.2f, 0.34f}) {
    p.k = k;
    REQUIRE(sauvola(v, o, p, f.arena) == Status::Ok);
    CHECK(agreement(o) > 0.97);
  }
  p.method = ThresholdMethod::Wolf;
  p.k = 0.5f;
  REQUIRE(sauvola(v, o, p, f.arena) == Status::Ok);
  CHECK(agreement(o) > 0.97);

  // Threshold output matches a brute-force Sauvola at a few pixels.
  p.method = ThresholdMethod::Sauvola;
  p.k = 0.34f;
  p.window = 15;
  p.outputThreshold = true;
  REQUIRE(sauvola(v, o, p, f.arena) == Status::Ok);
  for (auto [x, y] : {std::pair{0, 0}, {150, 30}, {299, 59}, {7, 50}}) {
    double s = 0, q = 0;
    int n = 0;
    for (int j = std::max(0, y - 7); j <= std::min(h - 1, y + 7); ++j)
      for (int i = std::max(0, x - 7); i <= std::min(w - 1, x + 7); ++i) {
        s += v.at(i, j);
        q += double(v.at(i, j)) * v.at(i, j);
        ++n;
      }
    double m = s / n, sd = std::sqrt(std::max(0.0, q / n - m * m));
    double T = m * (1 + 0.34 * (sd / 128 - 1));
    CHECK(std::abs(o.at(x, y) - T) <= 1.0);
  }
  // Reusing the integral image gives identical output.
  IntegralImage ii = computeIntegral(v, f.arena, true);
  ImageView o2 = f.img(w, h);
  REQUIRE(sauvolaWithIntegral(v, ii, o2, p) == Status::Ok);
  CHECK(se::parity::compare(o, o2).ok);
}

TEST_CASE("glareMask: saturated disk, dilation, bloom ring, SIMD parity") {
  Fixture f;
  const int w = 120, h = 90;
  ImageView v = f.img(w, h, 120), m = f.img(w, h);
  const int cx = 60, cy = 45, R = 10;
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      double d = std::hypot(x - cx, y - cy);
      if (d <= R) v.row(y)[x] = 252;
      else if (d <= R + 5) v.row(y)[x] = static_cast<uint8_t>(252 - (d - R) * 26);  // blooming falloff
    }
  GlareParams p;
  // Mechanics only (threshold, dilation, bloom). A lone saturated disk on a flat field is locally the
  // same as a white dot on overexposed gray print, so the paper rule is off here; it is covered by
  // the fixture test below.
  p.structureDark = 0;
  float ratio = glareMask(v, m, f.arena, p);
  CHECK(ratio > 0);
  CHECK(m.at(cx, cy) == 255);
  CHECK(m.at(cx + R + 2, cy) == 255);  // dilated by 2
  CHECK(m.at(cx + R + 4, cy) == 0);
  CHECK(m.at(5, 5) == 0);
  p.bloomGrad = 40;
  p.bloomRadius = 3;
  float ratio2 = glareMask(v, m, f.arena, p);
  CHECK(ratio2 > ratio);
  CHECK(m.at(cx + R + 4, cy) == 255);  // bloom ring pixel with a strong gradient
  CHECK(m.at(cx + R + 9, cy) == 0);

  Rng r(4);
  for (int ww : {7, 16, 33, 200}) {
    ImageView s = f.img(ww, 23), a = f.img(ww, 23), b = f.img(ww, 23);
    se::parity::fillRandom(s, r);
    GlareParams q;
    q.threshold = 230;
    q.dilate = 3;
    q.bloomGrad = 100;
    float ra = glareMaskScalar(s, a, f.arena, q), rb = glareMaskSimd(s, b, f.arena, q);
    CHECK(ra == rb);
    auto mm = se::parity::compare(a, b);
    CHECK_MESSAGE(mm.ok, se::parity::describe(mm));
  }
}

TEST_CASE("temporalDenoise: registered average reduces noise; SIMD parity") {
  Fixture f;
  const int w = 128, h = 64, n = 4;
  ImageView P = f.img(w, h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) P.row(y)[x] = sat(128 + 60 * std::sin(x * 0.2) * std::cos(y * 0.15));
  const PointF shifts[n] = {{0, 0}, {3, -2}, {-1, 4}, {2, 1}};
  ImageView frames[n];
  for (int i = 0; i < n; ++i) {
    frames[i] = f.img(w, h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) frames[i].row(y)[x] = sat(bilinear(P, x - shifts[i].x, y - shifts[i].y));
    addNoise(frames[i], 10, 100 + i);
  }
  ImageView o = f.img(w, h);
  REQUIRE(temporalDenoise(frames, shifts, n, o, f.arena) == Status::Ok);
  const double e1 = rmse(frames[0], P, 6), e4 = rmse(o, P, 6);
  CHECK(e4 < 0.62 * e1);  // ~1/sqrt(4) plus rounding

  // Sub-pixel shifts on a smooth image.
  const PointF sub[3] = {{0.5f, 0}, {-0.25f, 0.75f}, {1.3f, -0.6f}};
  ImageView fr[3];
  for (int i = 0; i < 3; ++i) {
    fr[i] = f.img(w, h);
    for (int y = 0; y < h; ++y)
      for (int x = 0; x < w; ++x) fr[i].row(y)[x] = sat(bilinear(P, x - sub[i].x, y - sub[i].y));
  }
  REQUIRE(temporalDenoise(fr, sub, 3, o, f.arena) == Status::Ok);
  CHECK(rmse(o, P, 4) < 2.5);

  Rng r(8);
  for (int ww : {5, 16, 37, 130}) {
    ImageView fs[3];
    for (auto& x : fs) {
      x = f.img(ww, 17);
      se::parity::fillRandom(x, r);
    }
    const PointF sh[3] = {{0.3f, -1.7f}, {-2.5f, 0.1f}, {4.f, 2.f}};
    ImageView a = f.img(ww, 17), b = f.img(ww, 17);
    REQUIRE(temporalDenoiseScalar(fs, sh, 3, a, f.arena) == Status::Ok);
    REQUIRE(temporalDenoiseSimd(fs, sh, 3, b, f.arena) == Status::Ok);
    auto mm = se::parity::compare(a, b);
    CHECK_MESSAGE(mm.ok, se::parity::describe(mm));
  }
  CHECK(temporalDenoise(frames, shifts, 0, o, f.arena) == Status::InvalidArgument);
}

TEST_CASE("FFT matches a direct DFT and round-trips") {
  Fixture f;
  Fft fft;
  REQUIRE(fft.init(16, f.arena) == Status::Ok);
  float re[16], im[16], r0[16], i0[16];
  Rng r(1);
  for (int i = 0; i < 16; ++i) {
    re[i] = r0[i] = r.uniform() - 0.5f;
    im[i] = i0[i] = r.uniform() - 0.5f;
  }
  fft.run(re, im, false);
  for (int k = 0; k < 16; ++k) {
    double sr = 0, si = 0;
    for (int t = 0; t < 16; ++t) {
      double a = -2 * kPi * k * t / 16;
      sr += r0[t] * std::cos(a) - i0[t] * std::sin(a);
      si += r0[t] * std::sin(a) + i0[t] * std::cos(a);
    }
    CHECK(re[k] == doctest::Approx(sr).epsilon(1e-4));
    CHECK(im[k] == doctest::Approx(si).epsilon(1e-4));
  }
  fft.run(re, im, true);
  for (int i = 0; i < 16; ++i) CHECK(re[i] / 16 == doctest::Approx(r0[i]).epsilon(1e-4));
  CHECK(fft.init(12, f.arena) == Status::InvalidArgument);
}

TEST_CASE("estimateMotionPsf: direction and length of a box blur") {
  Fixture f;
  ImageView tex = f.img(256, 256), bl = f.img(256, 256);
  Rng r(77);
  se::parity::fillRandom(tex, r);
  for (int L : {5, 9, 15}) {
    boxBlurX(tex, bl, L);
    MotionPsf m = estimateMotionPsf(bl, f.arena);
    double ang = std::min<double>(m.angleRad, kPi - m.angleRad);
    CHECK_MESSAGE(ang < 10 * kPi / 180, "L=" << L << " angle=" << m.angleRad);
    CHECK_MESSAGE(std::abs(m.lengthPx - L) < 1.5, "L=" << L << " est=" << m.lengthPx);
    CHECK(m.confidence > 0.5f);
  }
  boxBlurY(tex, bl, 7);
  MotionPsf mv = estimateMotionPsf(bl, f.arena);
  CHECK(std::abs(mv.angleRad - kPi / 2) < 10 * kPi / 180);
  CHECK(std::abs(mv.lengthPx - 7) < 1.5);
  // Oblique motion
  // (pre-smoothed texture so the bilinear sampling of the synthetic blur stays isotropic)
  ImageView smooth = f.img(256, 256), ob = f.img(256, 256);
  gaussBlur(tex, smooth, 1.0, f);
  motionBlur(smooth, ob, 9, 30 * kPi / 180);
  MotionPsf mo = estimateMotionPsf(ob, f.arena);
  CHECK_MESSAGE(std::abs(mo.angleRad - 30 * kPi / 180) < 12 * kPi / 180, "angle=" << mo.angleRad);
  CHECK_MESSAGE(std::abs(mo.lengthPx - 9) < 2.0, "len=" << mo.lengthPx);
  // Hint overrides the direction.
  MotionPsf mh = estimateMotionPsf(bl, f.arena, static_cast<float>(kPi / 2));
  CHECK(mh.angleRad == doctest::Approx(kPi / 2));
  // Unblurred noise: no confident dip
  MotionPsf m0 = estimateMotionPsf(tex, f.arena);
  CHECK(m0.lengthPx == 0);
}

TEST_CASE("wienerDeblur1D restores box-blurred bars (horizontal, vertical, oblique)") {
  Fixture f;
  const int w = 256, h = 64;
  ImageView truth = f.img(w, h), b = f.img(w, h), o = f.img(w, h);
  bars(truth, 9, 3);
  boxBlurX(truth, b, 7);
  addNoise(b, 1.5f, 3);
  REQUIRE(wienerDeblur1D(b, o, 0.f, 7.f, 300.f, f.arena) == Status::Ok);
  const double eb = rmse(b, truth, 8), eo = rmse(o, truth, 8);
  CHECK_MESSAGE(eo < 0.6 * eb, "blurred " << eb << " deblurred " << eo);

  // Vertical: transpose the problem.
  ImageView tt = f.img(h, w), tb = f.img(h, w), to = f.img(h, w);
  for (int y = 0; y < w; ++y)
    for (int x = 0; x < h; ++x) tt.row(y)[x] = truth.at(y, x);
  boxBlurY(tt, tb, 7);
  REQUIRE(wienerDeblur1D(tb, to, static_cast<float>(kPi / 2), 7.f, 300.f, f.arena) == Status::Ok);
  CHECK(rmse(to, tt, 8) < 0.6 * rmse(tb, tt, 8));

  // Oblique (30 deg) on a 2D texture.
  ImageView tex = f.img(160, 160), tb2 = f.img(160, 160), to2 = f.img(160, 160);
  for (int y = 0; y < 160; ++y)
    for (int x = 0; x < 160; ++x) tex.row(y)[x] = (((x / 6) ^ (y / 6)) & 1) ? 220 : 40;
  motionBlur(tex, tb2, 7, 30 * kPi / 180);
  REQUIRE(wienerDeblur1D(tb2, to2, static_cast<float>(30 * kPi / 180), 7.f, 200.f, f.arena) == Status::Ok);
  const double e2b = rmse(tb2, tex, 20), e2o = rmse(to2, tex, 20);
  CHECK_MESSAGE(e2o < 0.8 * e2b, "oblique blurred " << e2b << " deblurred " << e2o);
  CHECK(wienerDeblur1D(b, b, 0, 7, 100, f.arena) == Status::InvalidArgument);
}

TEST_CASE("gaussianDeblur sharpens defocused bars") {
  Fixture f;
  const int w = 200, h = 80;
  ImageView truth = f.img(w, h), b = f.img(w, h), o = f.img(w, h);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) truth.row(y)[x] = (((x / 5) ^ (y / 7)) & 1) ? 210 : 50;
  gaussBlur(truth, b, 1.5, f);
  addNoise(b, 1.0f, 5);
  REQUIRE(gaussianDeblur(b, o, 1.5f, 300.f, f.arena) == Status::Ok);
  const double eb = rmse(b, truth, 8), eo = rmse(o, truth, 8);
  // 0.8 (was 0.75 before the gradient-regularized Wiener gain, agent L): the extra damping costs a
  // little RMSE on this noise-light pattern but reads more on synth defocus-2/3 (status/L.md).
  CHECK_MESSAGE(eo < 0.8 * eb, "blurred " << eb << " deblurred " << eo);
  CHECK(computeStats(o).sharpness > 1.5 * computeStats(b).sharpness);
}

namespace {
// Binary PGM (P5, maxval 255) into the fixture arena.
ImageView loadPgm(Fixture& f, const char* name) {
  const std::string path = std::string(SE_TEST_DATA_DIR) + "/preprocess/" + name;
  FILE* fp = std::fopen(path.c_str(), "rb");
  REQUIRE(fp != nullptr);
  int w = 0, h = 0, mx = 0;
  REQUIRE(std::fscanf(fp, "P5 %d %d %d", &w, &h, &mx) == 3);
  std::fgetc(fp);
  ImageView v = f.img(w, h);
  for (int y = 0; y < h; ++y) REQUIRE(std::fread(v.row(y), 1, static_cast<size_t>(w), fp) == static_cast<size_t>(w));
  std::fclose(fp);
  return v;
}
}  // namespace

namespace {
// Masked fraction of dst inside [x0, x1) x [y0, y1).
double maskedIn(const ImageView& m, int x0, int y0, int x1, int y1) {
  int n = 0, k = 0;
  for (int y = y0; y < y1; ++y)
    for (int x = x0; x < x1; ++x, ++n) k += m.at(x, y) ? 1 : 0;
  return n ? static_cast<double>(k) / n : 0;
}
}  // namespace

// Fixtures: core/tests/data/preprocess/gen_glare_fixtures.py (240x180; geometry printed by the script).
TEST_CASE("glareMask: overexposed paper is not glare, specular blobs and stripes are") {
  Fixture f;
  for (bool simd : {false, true}) {
    auto run = [&](const ImageView& v, const ImageView& m) {
      return simd ? glareMaskSimd(v, m, f.arena) : glareMaskScalar(v, m, f.arena);
    };
    {  // QR (21 modules x 6 px at 57,27) on paper clipped at 255, ink lifted to ~90
      const ImageView v = loadPgm(f, "glare_overexp_qr.pgm");
      ImageView m = f.img(v.w, v.h);
      REQUIRE(run(v, m) >= 0);
      const double in = maskedIn(m, 57, 27, 57 + 126, 27 + 126);
      CHECK_MESSAGE(in < 0.03, "overexposed QR masked " << in);
    }
    {  // Code 128-like bars (2 px modules, x 20..206, y 50..130), blurred, paper clipped
      const ImageView v = loadPgm(f, "glare_overexp_c128.pgm");
      ImageView m = f.img(v.w, v.h);
      REQUIRE(run(v, m) >= 0);
      const double in = maskedIn(m, 20, 50, 206, 130);
      CHECK_MESSAGE(in < 0.03, "overexposed Code 128 masked " << in);
    }
    {  // specular blob (centre 114,90, saturated core r ~14) over a normally exposed QR
      const ImageView v = loadPgm(f, "glare_blob_qr.pgm");
      ImageView m = f.img(v.w, v.h);
      REQUIRE(run(v, m) >= 0);
      int n = 0, k = 0;
      for (int y = 90 - 12; y <= 90 + 12; ++y)
        for (int x = 114 - 12; x <= 114 + 12; ++x)
          if (std::hypot(x - 114, y - 90) <= 12) ++n, k += m.at(x, y) ? 1 : 0;
      CHECK_MESSAGE(k >= 0.95 * n, "blob core masked " << k << "/" << n);
      CHECK(maskedIn(m, 0, 0, 40, 40) == 0);
    }
    {  // narrow diagonal stripe x = 97 + 0.6 (y - 27), core half-width ~4.5 px, across the QR.
       // Spec: stripe-core pixels in 8x8 blocks whose ink is washed out (no pixel < 185) are masked;
       // blocks that still show ink are left to the decoders (they read partly washed modules better
       // than erasures: synth glare-large / glare-stripe A/B, status/R.md).
      const ImageView v = loadPgm(f, "glare_stripe_qr.pgm");
      ImageView m = f.img(v.w, v.h);
      REQUIRE(run(v, m) >= 0);
      auto washed = [&](int x, int y) {
        for (int yy = y / 8 * 8; yy < y / 8 * 8 + 8 && yy < v.h; ++yy)
          for (int xx = x / 8 * 8; xx < x / 8 * 8 + 8 && xx < v.w; ++xx)
            if (v.at(xx, yy) < 185) return false;
        return true;
      };
      int n = 0, k = 0;
      for (int y = 27; y < 27 + 126; ++y)
        for (int dx = -2; dx <= 2; ++dx) {
          const int x = static_cast<int>(std::lround(97 + 0.6 * (y - 27))) + dx;
          if (!washed(x, y)) continue;
          ++n;
          k += m.at(x, y) ? 1 : 0;
        }
      CHECK(n >= 100);
      CHECK_MESSAGE(k >= 0.95 * n, "stripe core (washed blocks) masked " << k << "/" << n);
    }
  }
  // scalar / SIMD parity of the paper rule on every fixture, also at odd widths (block tails)
  for (const char* name : {"glare_overexp_qr.pgm", "glare_overexp_c128.pgm", "glare_blob_qr.pgm", "glare_stripe_qr.pgm"}) {
    const ImageView full = loadPgm(f, name);
    for (int w : {full.w, 203, 37}) {
      const ImageView v{full.data, w, full.h - 11, full.stride};
      ImageView a = f.img(w, v.h), b = f.img(w, v.h);
      const float ra = glareMaskScalar(v, a, f.arena), rb = glareMaskSimd(v, b, f.arena);
      CHECK(ra == rb);
      auto mm = se::parity::compare(a, b);
      CHECK_MESSAGE(mm.ok, name << " w " << w << ": " << se::parity::describe(mm));
    }
  }
}

TEST_CASE("estimateBlurLength1D: blind along-scan length of a motion-blurred Code 128 crop") {
  Fixture f;
  // blur-motion-8px code128_0010: 8 px at 81 deg to the scan -> 5.9 px along the scan (bars vertical).
  const ImageView v = loadPgm(f, "c128_motion_lx5.9.pgm");
  float gain = 0;
  const float L = estimateBlurLength1D(v, 1000.f, f.arena, 16.f, &gain);
  CHECK(L >= 5.0f);
  CHECK(L <= 7.0f);
  CHECK(gain > 0.02f);
  // estimateMotionPsf with the scan as hint takes the same route.
  const MotionPsf p = estimateMotionPsf(v, f.arena, 0.f);
  CHECK(p.lengthPx == doctest::Approx(L));
  CHECK(p.confidence > 0.2f);
  // A sharp synthetic code: no length beats the raw profile by much.
  ImageView s = f.img(400, 32, 200);
  Rng r(5);
  for (int x = 40; x < 360;) {
    const int bw = 3 * (1 + static_cast<int>(r.next() % 4));
    for (int y = 0; y < 32; ++y)
      for (int k = 0; k < bw && x + k < 360; ++k) s.row(y)[x + k] = 40;
    x += bw + 3 * (1 + static_cast<int>(r.next() % 4));
  }
  float g2 = 1;
  const float L2 = estimateBlurLength1D(s, 1000.f, f.arena, 16.f, &g2);
  CHECK(g2 < 0.02f);
  CHECK(L2 <= 2.0f);
}

TEST_CASE("estimateMotionPsf: binarity sweep on a motion-blurred QR crop") {
  Fixture f;
  // blur-motion-8px qr_0008: 8 px at 20.2 deg.
  const ImageView v = loadPgm(f, "qr_motion8_a20.pgm");
  const MotionPsf p = estimateMotionPsf(v, f.arena);
  double da = std::fabs(p.angleRad * 180.0 / kPi - 20.2);
  if (da > 90) da = 180 - da;
  CHECK(da < 10.0);
  CHECK(p.lengthPx >= 6.5f);
  CHECK(p.lengthPx <= 9.5f);
  CHECK(p.confidence > 0.2f);
}

TEST_CASE("smoothAlongBars: columns kept, noise along the bars averaged") {
  Fixture f;
  ImageView a = f.img(64, 40), b = f.img(64, 40);
  for (int y = 0; y < 40; ++y)
    for (int x = 0; x < 64; ++x) a.row(y)[x] = static_cast<uint8_t>((x / 4) % 2 ? 200 : 50);
  REQUIRE(smoothAlongBars(a, b, 5, f.arena) == Status::Ok);
  for (int y = 0; y < 40; ++y) CHECK(std::memcmp(a.row(y), b.row(y), 64) == 0);
  Rng r(11);
  double e0 = 0, e1 = 0;
  for (int y = 0; y < 40; ++y)
    for (int x = 0; x < 64; ++x) {
      const int base = (x / 4) % 2 ? 150 : 110;
      int v = base + static_cast<int>(std::lround(8 * gauss(r)));
      a.row(y)[x] = static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
  REQUIRE(smoothAlongBars(a, b, 5, f.arena) == Status::Ok);
  for (int y = 5; y < 35; ++y)
    for (int x = 0; x < 64; ++x) {
      const int base = (x / 4) % 2 ? 150 : 110;
      e0 += (a.row(y)[x] - base) * (a.row(y)[x] - base);
      e1 += (b.row(y)[x] - base) * (b.row(y)[x] - base);
    }
  CHECK(e1 < 0.2 * e0);  // 11 taps: noise power / 11 (+ rounding)
  CHECK(smoothAlongBars(a, a, 2, f.arena) == Status::InvalidArgument);
}

TEST_CASE("preprocess kernels do not allocate") {
  Fixture f;
  ImageView v = f.img(256, 128), o = f.img(256, 128);
  Rng r(2);
  se::parity::fillRandom(v, r);
  uint8_t lut[256];
  gammaLut(0.7f, lut);
  ImageView fr[2] = {v, v};
  PointF sh[2] = {{0, 0}, {0.5f, 0.5f}};
  ThresholdParams tp;
  AllocCounter c;
  (void)computeStats(v);
  percentileStretch(v, o);
  applyLut(v, o, lut);
  (void)claheLite(v, o, f.arena);
  (void)sauvola(v, o, tp, f.arena);
  (void)glareMask(v, o, f.arena);
  (void)temporalDenoise(fr, sh, 2, o, f.arena);
  (void)estimateMotionPsf(v, f.arena);
  (void)wienerDeblur1D(v, o, 0.3f, 5.f, 100.f, f.arena);
  (void)gaussianDeblur(v, o, 1.2f, 100.f, f.arena);
  (void)estimateBlurLength1D(v, 1000.f, f.arena);
  (void)estimateMotionPsf(v, f.arena, 0.f);
  (void)smoothAlongBars(v, o, 5, f.arena);
  CHECK(c.delta() == 0);
}
