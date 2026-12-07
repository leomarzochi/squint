// Tests for core/ml: kernel semantics vs naive canonical convolutions, scalar <-> SIMD bit parity,
// graph parity vs ml/localizer/reference_infer.py (bit-exact), post-processing, resize, no-heap.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <vector>

#include "doctest.h"
#include "ml/kernels.h"
#include "ml/localizer.h"
#include "ml/model.h"

namespace {

// ---- allocation counter (operator new only; the runtime never calls malloc directly)
int g_newCount = 0;

struct Rng {
  uint32_t s;
  explicit Rng(uint32_t seed) : s(seed ? seed : 1u) {}
  uint32_t next() { s ^= s << 13; s ^= s >> 17; s ^= s << 5; return s; }
  int range(int lo, int hi) { return lo + static_cast<int>(next() % static_cast<uint32_t>(hi - lo + 1)); }
};

template <class T>
std::vector<T> randVec(Rng& r, size_t n, int lo, int hi) {
  std::vector<T> v(n + 64);
  for (auto& x : v) x = static_cast<T>(r.range(lo, hi));
  return v;
}

struct Requant {
  std::vector<int32_t> bias, mult;
  int shift;
};

Requant randRequant(Rng& r, int coutPad, int accScale) {
  Requant q;
  q.shift = r.range(20, 34);
  q.bias = randVec<int32_t>(r, coutPad, -accScale, accScale);
  // multiplier so that typical acc maps into ~0..255
  const double target = 300.0 / accScale;
  q.mult.resize(coutPad + 64);
  for (auto& m : q.mult) m = static_cast<int32_t>(target * (0.25 + (r.next() % 1000) / 600.0) * (double)(1ll << q.shift));
  return q;
}

}  // namespace

void* operator new(size_t n) {
  ++g_newCount;
  void* p = std::malloc(n ? n : 1);
  if (!p) std::abort();
  return p;
}
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, size_t) noexcept { std::free(p); }

using namespace se::ml;

TEST_CASE("requantize rounding and clamp") {
  CHECK(requantize(100, 1 << 20, 21) == 50);
  CHECK(requantize(101, 1 << 20, 21) == 51);  // 50.5 rounds half up
  CHECK(requantize(-5, 1 << 20, 20) == 0);
  CHECK(requantize(1000, 1 << 20, 20) == 255);
}

TEST_CASE("stem conv3x3 s2 c1: packed layout vs naive") {
  Rng r(7);
  for (int trial = 0; trial < 4; ++trial) {
    const int H = 9 + trial * 3, W = 11 + trial * 5, cp = 8 * (1 + trial % 2), stride = W + trial;
    auto img = randVec<uint8_t>(r, static_cast<size_t>(H) * stride, 0, 255);
    auto wc = randVec<int8_t>(r, static_cast<size_t>(cp) * 9, -127, 127);  // canonical [oc][9]
    std::vector<int8_t> wp(5 * cp * 2 + 16, 0);
    for (int oc = 0; oc < cp; ++oc)
      for (int t = 0; t < 9; ++t) wp[((t / 2) * cp + oc) * 2 + (t % 2)] = wc[oc * 9 + t];
    Requant q = randRequant(r, cp, 30000);
    const int OH = (H - 1) / 2 + 1, OW = (W - 1) / 2 + 1;
    std::vector<uint8_t> out(static_cast<size_t>(OH) * OW * cp + 64), ref(out.size());
    conv3x3s2c1_scalar(img.data(), stride, H, W, wp.data(), q.bias.data(), q.mult.data(), q.shift, cp, out.data());
    for (int oy = 0; oy < OH; ++oy)
      for (int ox = 0; ox < OW; ++ox)
        for (int oc = 0; oc < cp; ++oc) {
          int32_t acc = q.bias[oc];
          for (int t = 0; t < 9; ++t) {
            const int iy = oy * 2 + t / 3 - 1, ix = ox * 2 + t % 3 - 1;
            if (iy >= 0 && iy < H && ix >= 0 && ix < W) acc += (img[iy * stride + ix] - 128) * wc[oc * 9 + t];
          }
          ref[(oy * OW + ox) * cp + oc] = requantize(acc, q.mult[oc], q.shift);
        }
    CHECK(std::memcmp(out.data(), ref.data(), static_cast<size_t>(OH) * OW * cp) == 0);
#if SE_ML_HAVE_SIMD
    std::vector<uint8_t> outS(out.size());
    conv3x3s2c1_simd(img.data(), stride, H, W, wp.data(), q.bias.data(), q.mult.data(), q.shift, cp, outS.data());
    CHECK(std::memcmp(outS.data(), ref.data(), static_cast<size_t>(OH) * OW * cp) == 0);
#endif
  }
}

TEST_CASE("dwconv3x3 stride/dilation: scalar vs naive vs SIMD") {
  Rng r(11);
  const int cfg[][4] = {{1, 1, 8, 0}, {2, 1, 16, 0}, {1, 2, 24, 0}, {2, 2, 8, 0}, {1, 1, 32, 1}, {2, 1, 24, 1}};
  for (auto& c : cfg) {
    const int stride = c[0], dil = c[1], C = c[2];
    const int H = c[3] ? 15 : 7, W = c[3] ? 20 : 9;
    auto x = randVec<uint8_t>(r, static_cast<size_t>(H) * W * C, 0, 255);
    auto w = randVec<int8_t>(r, static_cast<size_t>(9) * C, -127, 127);  // canonical [9][C]
    std::vector<int8_t> wp(static_cast<size_t>(10) * C + 16, 0);         // packed [5][C][2]
    for (int k = 0; k < 9; ++k)
      for (int ch = 0; ch < C; ++ch) wp[((k / 2) * C + ch) * 2 + k % 2] = w[k * C + ch];
    Requant q = randRequant(r, C, 60000);
    const int OH = (H - 1) / stride + 1, OW = (W - 1) / stride + 1;
    const size_t n = static_cast<size_t>(OH) * OW * C;
    std::vector<uint8_t> out(n + 64), ref(n + 64);
    dwconv3x3_scalar(x.data(), H, W, C, stride, dil, wp.data(), q.bias.data(), q.mult.data(), q.shift, out.data());
    for (int oy = 0; oy < OH; ++oy)
      for (int ox = 0; ox < OW; ++ox)
        for (int ch = 0; ch < C; ++ch) {
          int32_t acc = q.bias[ch];
          for (int ky = 0; ky < 3; ++ky)
            for (int kx = 0; kx < 3; ++kx) {
              const int iy = oy * stride + (ky - 1) * dil, ix = ox * stride + (kx - 1) * dil;
              if (iy >= 0 && iy < H && ix >= 0 && ix < W) acc += x[(iy * W + ix) * C + ch] * w[(ky * 3 + kx) * C + ch];
            }
          ref[(oy * OW + ox) * C + ch] = requantize(acc, q.mult[ch], q.shift);
        }
    CHECK(std::memcmp(out.data(), ref.data(), n) == 0);
#if SE_ML_HAVE_SIMD
    std::vector<uint8_t> outS(n + 64);
    dwconv3x3_simd(x.data(), H, W, C, stride, dil, wp.data(), q.bias.data(), q.mult.data(), q.shift, outS.data());
    CHECK(std::memcmp(outS.data(), ref.data(), n) == 0);
#endif
  }
}

TEST_CASE("conv1x1 GEMM (uint8 and int32 out): scalar vs naive vs SIMD") {
  Rng r(5);
  const int cfg[][3] = {{16, 24, 37}, {24, 32, 40}, {96, 96, 13}, {64, 8, 7}, {96, 8, 300}, {8, 16, 3}};
  for (auto& c : cfg) {
    const int cin = c[0], cp = c[1], npix = c[2];
    auto x = randVec<uint8_t>(r, static_cast<size_t>(npix) * cin, 0, 255);
    auto wc = randVec<int8_t>(r, static_cast<size_t>(cp) * cin, -127, 127);  // canonical [oc][ic]
    std::vector<int8_t> wp(static_cast<size_t>(cp) * cin + 16);
    for (int oc = 0; oc < cp; ++oc)
      for (int ic = 0; ic < cin; ++ic)
        wp[((oc / 8) * (cin / 2) + ic / 2) * 16 + (oc % 8) * 2 + ic % 2] = wc[oc * cin + ic];
    Requant q = randRequant(r, cp, 20000 * cin / 16);
    const size_t n = static_cast<size_t>(npix) * cp;
    std::vector<uint8_t> out(n + 64), ref(n + 64);
    std::vector<int32_t> out32(n + 64), ref32(n + 64);
    conv1x1_scalar(x.data(), npix, cin, wp.data(), cp, q.bias.data(), q.mult.data(), q.shift, out.data());
    conv1x1_i32_scalar(x.data(), npix, cin, wp.data(), cp, q.bias.data(), out32.data());
    for (int p = 0; p < npix; ++p)
      for (int oc = 0; oc < cp; ++oc) {
        int32_t acc = q.bias[oc];
        for (int ic = 0; ic < cin; ++ic) acc += x[p * cin + ic] * wc[oc * cin + ic];
        ref32[p * cp + oc] = acc;
        ref[p * cp + oc] = requantize(acc, q.mult[oc], q.shift);
      }
    CHECK(std::memcmp(out.data(), ref.data(), n) == 0);
    CHECK(std::memcmp(out32.data(), ref32.data(), n * 4) == 0);
#if SE_ML_HAVE_SIMD
    std::vector<uint8_t> outS(n + 64);
    std::vector<int32_t> outS32(n + 64);
    conv1x1_simd(x.data(), npix, cin, wp.data(), cp, q.bias.data(), q.mult.data(), q.shift, outS.data());
    conv1x1_i32_simd(x.data(), npix, cin, wp.data(), cp, q.bias.data(), outS32.data());
    CHECK(std::memcmp(outS.data(), ref.data(), n) == 0);
    CHECK(std::memcmp(outS32.data(), ref32.data(), n * 4) == 0);
#endif
  }
}

TEST_CASE("residual add: scalar vs SIMD, in place") {
  Rng r(3);
  for (size_t n : {size_t(1), size_t(15), size_t(16), size_t(77), size_t(4800 * 24)}) {
    auto a = randVec<uint8_t>(r, n, 0, 255);
    auto b = randVec<uint8_t>(r, n, 0, 255);
    const int32_t ma = r.range(1 << 18, (1 << 21) - 1), mb = r.range(1 << 18, (1 << 21) - 1);
    const int shift = 21;
    std::vector<uint8_t> ref(n);
    for (size_t i = 0; i < n; ++i) {
      int32_t v = (a[i] * ma + b[i] * mb + (1 << (shift - 1))) >> shift;
      ref[i] = static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
    }
    std::vector<uint8_t> o = b;
    residualAdd_scalar(a.data(), o.data(), o.data(), n, ma, mb, shift);
    CHECK(std::memcmp(o.data(), ref.data(), n) == 0);
#if SE_ML_HAVE_SIMD
    std::vector<uint8_t> o2 = b;
    residualAdd_simd(a.data(), o2.data(), o2.data(), n, ma, mb, shift);
    CHECK(std::memcmp(o2.data(), ref.data(), n) == 0);
#endif
  }
}

namespace {
bool readFile(const char* path, std::vector<uint8_t>& out) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  std::fseek(f, 0, SEEK_END);
  const long n = std::ftell(f);
  std::fseek(f, 0, SEEK_SET);
  out.resize(static_cast<size_t>(n));
  const size_t got = std::fread(out.data(), 1, out.size(), f);
  std::fclose(f);
  return got == out.size();
}
}  // namespace

TEST_CASE("graph parity vs reference_infer.py (bit-exact, saved vectors)") {
  std::vector<uint8_t> in, exp;
  REQUIRE(readFile(SE_TEST_DATA_DIR SE_ML_PARITY_INPUTS, in));
  REQUIRE(readFile(SE_TEST_DATA_DIR SE_ML_PARITY_EXPECTED, exp));
  const size_t inBytes = kInW * kInH, outN = kGridW * kGridH * kHeadC;
  const size_t count = in.size() / inBytes;
  REQUIRE(count >= 20);
  REQUIRE(exp.size() == count * outN * 4);
  std::vector<uint8_t> scratch(localizerScratchBytes());
  std::vector<int32_t> head(outN), headScalar(outN);
  int exact = 0, exactScalar = 0;
  for (size_t i = 0; i < count; ++i) {
    se::ImageView v{in.data() + i * inBytes, kInW, kInH, kInW};
    REQUIRE(runLocalizerGraph(v, head.data(), scratch.data(), scratch.size()) == se::Status::Ok);
    REQUIRE(runLocalizerGraph(v, headScalar.data(), scratch.data(), scratch.size(), true) == se::Status::Ok);
    const int32_t* e = reinterpret_cast<const int32_t*>(exp.data() + i * outN * 4);
    exact += std::memcmp(head.data(), e, outN * 4) == 0;
    exactScalar += std::memcmp(headScalar.data(), e, outN * 4) == 0;
  }
  MESSAGE("parity: " << exact << "/" << count << " bit-exact (default path, SIMD=" << SE_ML_HAVE_SIMD << "), "
                     << exactScalar << "/" << count << " (scalar)");
  CHECK(exact == static_cast<int>(count));
  CHECK(exactScalar == static_cast<int>(count));
}

TEST_CASE("runLocalizer: arguments, no heap, candidates") {
  std::vector<uint8_t> in;
  REQUIRE(readFile(SE_TEST_DATA_DIR SE_ML_PARITY_INPUTS, in));
  std::vector<uint8_t> scratch(localizerScratchBytes() + 1);
  se::Candidate cands[8];
  se::ImageView bad{in.data(), 100, 120, 160};
  CHECK(runLocalizer(bad, 4, 4, cands, 8, scratch.data(), scratch.size()) == -1);
  se::ImageView v0{in.data(), kInW, kInH, kInW};
  CHECK(runLocalizer(v0, 4, 4, cands, 8, scratch.data(), 1000) == -1);
  // misaligned scratch must work
  const size_t count = in.size() / (kInW * kInH);
  int total = 0;
  const int before = g_newCount;
  for (size_t i = 0; i < count; ++i) {
    se::ImageView v{in.data() + i * kInW * kInH, kInW, kInH, kInW};
    const int n = runLocalizer(v, 4.0f, 4.0f, cands, 8, scratch.data() + 1, localizerScratchBytes());
    REQUIRE(n >= 0);
    for (int k = 0; k < n; ++k) {
      CHECK(cands[k].score > 0.0f);
      CHECK(cands[k].score <= 1.0f);
      CHECK((cands[k].kind == se::CandidateKind::Linear1D || cands[k].kind == se::CandidateKind::Matrix2D));
      if (k) CHECK(cands[k].score <= cands[k - 1].score);
    }
    total += n;
  }
  CHECK(g_newCount == before);  // no heap allocation in inference
  MESSAGE("candidates over " << count << " parity frames: " << total);
  CHECK(total > 0);
}

TEST_CASE("post-processing: synthetic heatmap -> oriented 1D box") {
  // A 1D blob of 6x2 cells, scan direction along x.
  std::vector<int32_t> head(kGridW * kGridH * kHeadC, 0);
  // logits: none strongly negative inside the blob; we need the dequantized values, so use raw ints
  // scaled by the model head scales: set "none" = -big, "1D" = +big inside, "none" = +big outside.
  for (int y = 0; y < kGridH; ++y)
    for (int x = 0; x < kGridW; ++x) {
      int32_t* h = &head[(y * kGridW + x) * kHeadC];
      const bool in = y >= 5 && y < 7 && x >= 4 && x < 10;
      h[0] = in ? -1 : 1;
      h[1] = in ? 1 : -1;
      h[2] = -1;
      h[3] = 0;   // sin2θ = 0
      h[4] = 1;   // cos2θ > 0 -> θ = 0
    }
  // scale the raw ints so the logits are large regardless of the head scale
  // (kHeadScale > 0 for channels 0..4); 1e6 counts is plenty.
  for (auto& v : head) v *= 1000000;
  se::Candidate c[4];
  LocalizerParams p;
  const int n = localizerPostprocess(head.data(), 2.0f, 2.0f, c, 4, p);
  REQUIRE(n == 1);
  CHECK(c[0].kind == se::CandidateKind::Linear1D);
  CHECK(std::abs(c[0].angleRad) < 1e-3f);
  // cells x 4..9, y 5..6 -> 32..80 x 40..56 at 160x120 -> x2 at full res
  CHECK(c[0].quad.p[0].x == doctest::Approx(64).epsilon(0.02));
  CHECK(c[0].quad.p[2].x == doctest::Approx(160).epsilon(0.02));
  CHECK(c[0].quad.p[0].y == doctest::Approx(80).epsilon(0.02));
  CHECK(c[0].quad.p[2].y == doctest::Approx(112).epsilon(0.02));
}

TEST_CASE("resizeTo160x120: box filter") {
  std::vector<uint8_t> src(320 * 240), dst(160 * 120);
  for (int y = 0; y < 240; ++y)
    for (int x = 0; x < 320; ++x) src[y * 320 + x] = static_cast<uint8_t>((x * 7 + y * 13) & 255);
  resizeTo160x120({src.data(), 320, 240, 320}, {dst.data(), 160, 120, 160});
  for (int y = 0; y < 120; y += 7)
    for (int x = 0; x < 160; x += 9) {
      const int s = src[(2 * y) * 320 + 2 * x] + src[(2 * y) * 320 + 2 * x + 1] + src[(2 * y + 1) * 320 + 2 * x] +
                    src[(2 * y + 1) * 320 + 2 * x + 1];
      CHECK(std::abs(dst[y * 160 + x] - (s + 2) / 4) <= 1);
    }
  std::vector<uint8_t> big(1280 * 720, 77);
  resizeTo160x120({big.data(), 1280, 720, 1280}, {dst.data(), 160, 120, 160});
  CHECK(dst[0] == 77);
  CHECK(dst[160 * 120 - 1] == 77);
}

TEST_CASE("calibrated FP filter: strong code components pass, weak clutter blobs do not") {
  // typical true 2D code (val_syn medians) vs typical false positive (small, weak, mixed kind)
  const float tp = se::ml::calibratedCodeProb(0.80f, 0.98f, 51, 0.97f, 0.77f, 1.2f, 0.87f, 0.98f, true);
  const float fp = se::ml::calibratedCodeProb(0.34f, 0.42f, 4, 0.90f, 0.28f, 1.4f, 0.62f, 0.99f, true);
  CHECK(tp > 0.5f);
  CHECK(fp < se::ml::defaultLocalizerParams().minCalibrated);
  // monotone: non-decreasing in mean / peak code probability (calibrate.py pins negative fits to 0),
  // strictly increasing in the mean probability of the component's kind
  CHECK(se::ml::calibratedCodeProb(0.6f, 0.8f, 20, 0.9f, 0.6f, 1.5f, 0.8f, 0.9f, false) >=
        se::ml::calibratedCodeProb(0.4f, 0.8f, 20, 0.9f, 0.6f, 1.5f, 0.8f, 0.9f, false));
  CHECK(se::ml::calibratedCodeProb(0.6f, 0.9f, 20, 0.9f, 0.6f, 1.5f, 0.8f, 0.9f, false) >=
        se::ml::calibratedCodeProb(0.6f, 0.7f, 20, 0.9f, 0.6f, 1.5f, 0.8f, 0.9f, false));
  CHECK(se::ml::calibratedCodeProb(0.6f, 0.8f, 20, 0.9f, 0.7f, 1.5f, 0.8f, 0.9f, false) >
        se::ml::calibratedCodeProb(0.6f, 0.8f, 20, 0.9f, 0.5f, 1.5f, 0.8f, 0.9f, false));
  // off by default for plain-constructed params (old behaviour)
  CHECK(se::ml::LocalizerParams{}.minCalibrated == 0.f);
}
