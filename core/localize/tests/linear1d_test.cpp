#include <cmath>
#include <cstdio>
#include <string>
#include <cstring>
#include <vector>

#include "decode1d/tests/harness.h"
#include "doctest.h"
#include "localize/linear1d.h"

using namespace se;
using namespace se::testgen;
using namespace se::testh;

TEST_CASE("cell tensors SIMD/scalar parity (bit-exact)") {
  Rng r(11);
  for (int w : {24, 37, 320, 641}) {
    const int h = 29;
    std::vector<uint8_t> img(size_t(w) * h);
    for (auto& v : img) v = uint8_t(r.next());
    ImageView iv{img.data(), w, h, w};
    const int cw = (w + 7) / 8, ch = (h + 7) / 8;
    std::vector<int32_t> a(size_t(3 * cw * ch)), b(a.size());
    detail::cellTensorsScalar(iv, a.data());
    detail::cellTensors(iv, b.data());
    CHECK(std::memcmp(a.data(), b.data(), a.size() * 4) == 0);
  }
}

static float angDiffDeg(float a, float b) {
  float d = std::fmod(std::fabs(a - b), 3.14159265f);
  if (d > 3.14159265f / 2) d = 3.14159265f - d;
  return d * 180.f / 3.14159265f;
}

TEST_CASE("localizer finds rotated codes with correct angle and extent") {
  for (float ang : {0.f, 20.f, 45.f, 90.f, 135.f}) {
    RenderParams p;
    p.angleDeg = ang;
    p.modulePx = 2.f;
    std::vector<uint8_t> codes;
    encodeCode128("LOCALIZE-ME-01", 14, false, &codes);
    std::vector<uint8_t> img(size_t(p.W) * p.H);
    RenderInfo ri;
    renderBars(codesToWidths(codes), p, img.data(), p.W, &ri);
    ImageView v{img.data(), p.W, p.H, p.W};
    Frame s;
    downsample2x(v, &s);
    ImageView sv = s.view();
    std::vector<uint8_t> scr(localizeLinearScratchBytes(sv.w, sv.h));
    Candidate c[4];
    const int n = localizeLinear(sv, 2.f, estimateNoise(sv), c, 4, scr.data(), scr.size());
    REQUIRE(n >= 1);
    CHECK(angDiffDeg(c[0].angleRad, ri.angleRad) < 3.f);
    const float len = std::hypot(c[0].quad.p[1].x - c[0].quad.p[0].x, c[0].quad.p[1].y - c[0].quad.p[0].y);
    CHECK(len > 0.85f * ri.lengthPx);
    CHECK(len < 1.3f * ri.lengthPx);
    CHECK(c[0].kind == CandidateKind::Linear1D);
  }
}

TEST_CASE("localizer: scratch too small, empty image") {
  std::vector<uint8_t> img(320 * 180, 100);
  ImageView v{img.data(), 320, 180, 320};
  Candidate c[4];
  std::vector<uint8_t> scr(localizeLinearScratchBytes(320, 180));
  CHECK(localizeLinear(v, 4.f, 1.f, c, 4, scr.data(), 10) == -1);
  CHECK(localizeLinear(v, 4.f, 1.f, c, 4, scr.data(), scr.size()) == 0);
}

TEST_CASE("localizer fixtures (core/tests/data/localize)") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/localize";
  FILE* f = std::fopen((dir + "/manifest.txt").c_str(), "r");
  REQUIRE(f);
  char line[512];
  int n = 0;
  while (std::fgets(line, sizeof line, f)) {
    if (line[0] == '#') continue;
    char file[128], text[128];
    float ang, mod, q[8];
    if (std::sscanf(line, "%127s %127s %f %f %f %f %f %f %f %f %f %f", file, text, &ang, &mod, &q[0], &q[1], &q[2],
                    &q[3], &q[4], &q[5], &q[6], &q[7]) != 12)
      continue;
    Frame fr;
    REQUIRE(readPGM((dir + "/" + file).c_str(), &fr));
    Frame s;
    downsample2x(fr.view(), &s);
    ImageView sv = s.view();
    std::vector<uint8_t> scr(localizeLinearScratchBytes(sv.w, sv.h));
    Candidate c[4];
    const int nc = localizeLinear(sv, 2.f, estimateNoise(sv), c, 4, scr.data(), scr.size());
    INFO(file);
    REQUIRE(nc >= 1);
    CHECK(angDiffDeg(c[0].angleRad, ang) < 2.f);
    // candidate center within 10 px of the true center
    float gx = 0, gy = 0, cx = 0, cy = 0;
    for (int k = 0; k < 4; ++k) gx += q[2 * k], gy += q[2 * k + 1], cx += c[0].quad.p[k].x, cy += c[0].quad.p[k].y;
    CHECK(std::hypot(gx - cx, gy - cy) / 4 < 10.f);
    ++n;
  }
  std::fclose(f);
  CHECK(n == 2);
}

// Hard_angle clip f003 (bench/web/clips/real), x 480..800, y 150..700: sheared Code 128, modules ~2 px (top)
// to ~4 px (bottom), code from crop y ~82 to ~490. Full-res localizer (pipeline fallback). The ends found
// along the bar normal stopped ~70 px short of the top end (stop pattern): only the axis-refined rect reads.
TEST_CASE("localizer: sheared code ends re-found on the fitted axis (real frame)") {
  Frame fr;
  if (!readPGM((std::string(SE_TEST_DATA_DIR) + "/localize/c128_sheared_ends_crop.pgm").c_str(), &fr)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  ImageView v = fr.view();
  std::vector<uint8_t> scr(localizeLinearScratchBytes(v.w, v.h));
  Candidate c[8];
  const int n = localizeLinear(v, 1.f, 0.5f * estimateNoise(v), c, 8, scr.data(), scr.size());  // as the fallback
  int k = -1;
  for (int i = 0; i < n && k < 0; ++i)
    if (angDiffDeg(c[i].angleRad, 1.5f) < 8.f && std::fabs(c[i].quad.p[0].y - c[i].quad.p[1].y) > 250.f) k = i;
  REQUIRE(k >= 0);
  const float y0 = std::fmin(c[k].quad.p[0].y, c[k].quad.p[1].y), y1 = std::fmax(c[k].quad.p[0].y, c[k].quad.p[1].y);
  CHECK(y0 < 92.f);   // top end (stop pattern) inside the rect
  CHECK(y1 > 480.f);  // bottom end (start pattern)
  Pipeline pl;
  pl.cascadeMax = 0;
  std::string got;
  CHECK(pl.runCandidate(v, c[k], nullptr, &got));
  CHECK(got == "LVQG42389");
}

// A code whose bars continue as sparse parallel edges beside it (rotated text, bag folds) is one connected component.
TEST_CASE("localizer keeps the dense band of a code joined to parallel edges beside its bars") {
  RenderParams p;
  p.modulePx = 2.5f;
  p.barHeightPx = 70.f;
  std::vector<uint8_t> codes;
  encodeCode128("40718293654", 11, false, &codes);
  std::vector<uint8_t> img(size_t(p.W) * p.H);
  RenderInfo ri;
  renderBars(codesToWidths(codes), p, img.data(), p.W, &ri);
  float cx = 0, y0 = 1e9f;
  for (const PointF& q : ri.quad.p) cx += 0.25f * q.x, y0 = std::fmin(y0, q.y);
  const int yIn = int(y0) + 8;
  for (int y = 0; y < yIn; ++y)  // on one side a few bars run on to the frame border
    std::memcpy(&img[size_t(y) * p.W + size_t(cx)], &img[size_t(yIn) * p.W + size_t(cx)], 40);
  const ImageView v{img.data(), p.W, p.H, p.W};
  Frame s;
  downsample2x(v, &s);
  const ImageView sv = s.view();
  std::vector<uint8_t> scr(localizeLinearScratchBytes(sv.w, sv.h));
  bool found[2] = {false, false};
  for (int band = 0; band < 2; ++band) {
    detail::g_linearBand = band;
    Candidate c[4];
    const int n = localizeLinear(sv, 2.f, estimateNoise(sv), c, 4, scr.data(), scr.size());
    for (int i = 0; i < n; ++i) {  // the code itself: its length, its height, its centre
      const PointF* q = c[i].quad.p;
      const float len = std::hypot(q[1].x - q[0].x, q[1].y - q[0].y), hgt = std::hypot(q[3].x - q[0].x, q[3].y - q[0].y);
      const float cy = 0.25f * (q[0].y + q[1].y + q[2].y + q[3].y);
      found[band] |= len > 0.85f * ri.lengthPx && hgt < 1.6f * p.barHeightPx && std::fabs(cy - y0 - 0.5f * p.barHeightPx) < 0.3f * p.barHeightPx;
    }
  }
  detail::g_linearBand = 1;
  CHECK_FALSE(found[0]);  // the scene shows the problem
  CHECK(found[1]);
}
