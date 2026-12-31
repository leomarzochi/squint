#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <random>
#include <string>
#include <vector>

#include "doctest.h"
#include "decode2d/qr_decode.h"
#include "decode2d/qr_finder.h"
#include "decode2d/qr_tables.h"
#include "frame/frame_ops.h"
#include "decode2d/tests/qr_scene.h"
#include "decode2d/tests/qr_synth.h"
#include "decode2d/tests/zx_ref.h"

using namespace se;
using namespace se::qrtest;
namespace se::qr { extern int g_meshFallback; extern int g_debug; extern int g_rowMode; extern int g_fill2; extern int g_noTimingMaxVersion; extern int g_logoErasure; }
int dbgOn() { return std::getenv("QRDBG") != nullptr; }

namespace {
struct Frame {
  int w = 640, h = 360;
  std::vector<uint8_t> y8;
  ImageView view() { return {y8.data(), w, h, w}; }
};

Frame renderScene(const QrSymbol& sym, float modPx, float angle, float tx, float ty, uint32_t seed) {
  Frame f;
  std::mt19937 rng(seed);
  Img img{f.w, f.h, std::vector<float>(static_cast<size_t>(f.w) * f.h)};
  fillBackground(img, rng, 60, 200, 30);
  RenderParams rp;
  rp.modToPix = placeSymbol(sym.dim, modPx, f.w * 0.5f, f.h * 0.5f, angle, tx, ty);
  renderQR(sym, rp, img);
  addNoise(img, rng, 2.0f);
  toY8(img, f.y8);
  return f;
}

std::vector<uint8_t>& scratch() {
  static std::vector<uint8_t> s(std::max(localizeQRScratchBytes(1280, 720), decodeQRScratchBytes(40)));
  return s;
}

bool localizeAndDecode(Frame& f, const QrOptions& opt, std::string* text, int* nCand = nullptr) {
  Candidate c[8];
  const int n = localizeQR(f.view(), 1.0f, c, 8, scratch().data(), scratch().size());
  if (nCand) *nCand = n;
  for (int i = 0; i < n; ++i) {
    DecodeResult r = decodeQR(f.view(), c[i], opt, nullptr, scratch().data(), scratch().size());
    if (r.status == Status::Ok) {
      text->assign(r.text, r.textLen);
      return true;
    }
  }
  return false;
}
}  // namespace

TEST_CASE("qr: clean synthetic codes v1-v10 localize + decode") {
  int ok = 0, total = 0;
  for (int v = 1; v <= 10; ++v)
    for (int ec = 0; ec < 4; ec += 3) {
      QrSymbol sym;
      std::string text = "https://example.com/v" + std::to_string(v) + "?ec=" + std::to_string(ec);
      while (!encodeQR(text, ec, v, -1, &sym)) text.pop_back();
      const float mod = std::min(5.0f, 300.0f / (sym.dim + 8));
      Frame f = renderScene(sym, mod, 0.3f * v, 0, 0, 100 + v);
      std::string got;
      int nc = 0;
      ++total;
      if (localizeAndDecode(f, QrOptions{}, &got, &nc) && got == text) ++ok;
      else {
        MESSAGE("v" << v << " ec" << ec << " failed, candidates=" << nc);
        namespace sq = se::qr;
        extern int dbgOn();
        if (dbgOn()) {
          Candidate c[8];
          const int n = localizeQR(f.view(), 1.0f, c, 8, scratch().data(), scratch().size());
          for (int i = 0; i < n; ++i) {
            std::printf(" cand %d score %.2f mod %.2f quad (%.0f,%.0f) (%.0f,%.0f) (%.0f,%.0f) (%.0f,%.0f)\n", i, c[i].score, c[i].moduleEstimatePx,
              c[i].quad.p[0].x, c[i].quad.p[0].y, c[i].quad.p[1].x, c[i].quad.p[1].y, c[i].quad.p[2].x, c[i].quad.p[2].y, c[i].quad.p[3].x, c[i].quad.p[3].y);
            sq::g_debug = 1;
            decodeQR(f.view(), c[i], QrOptions{}, nullptr, scratch().data(), scratch().size());
            sq::g_debug = 0;
          }
          char fn[256];
          std::snprintf(fn, sizeof fn, "/tmp/claude-501/qr_v%d_ec%d.pgm", v, ec);
          writePgm(fn, f.y8, f.w, f.h);
        }
      }
    }
  CHECK(ok == total);
}

TEST_CASE("qr: multi-frame fusion decodes when no single glared frame does") {
  SceneParams p;
  p.minVersion = p.maxVersion = 5;
  p.ecLevel = 0;  // L: 26 EC codewords per 134-codeword block
  p.modPx = 5;
  p.maxAngle = 0.3f;
  p.glare = 2;
  p.glareFrac = 0.18f;
  const float spots[3][2] = {{11, 27}, {27, 11}, {27, 27}};  // module coords, no point is glared in all 3
  static QrSoftCodewords soft;
  static QrFusionAccumulator acc;
  acc.reset();
  std::string truth;
  int singleOk = 0;
  for (int fidx = 0; fidx < 3; ++fidx) {
    std::mt19937 rng(4242);  // same scene, only the glare spot moves
    Scene s;
    float at[2] = {spots[fidx][0], spots[fidx][1]};
    makeScene(p, rng, &s, at);
    truth = s.text;
    // candidate as a tracker would supply it (quad + module size)
    Candidate c;
    const float d = static_cast<float>(s.sym.dim);
    c.quad.p[0] = s.modToPix.mapF(0, 0);
    c.quad.p[1] = s.modToPix.mapF(d, 0);
    c.quad.p[2] = s.modToPix.mapF(d, d);
    c.quad.p[3] = s.modToPix.mapF(0, d);
    c.kind = CandidateKind::Matrix2D;
    c.moduleEstimatePx = 5;
    ImageView v{s.y8.data(), s.w, s.h, s.w};
    QrOptions opt;
    opt.effort = 1;
    DecodeResult r = decodeQR(v, c, opt, s.glare.data(), scratch().data(), scratch().size(), &soft);
    if (r.status == Status::Ok) ++singleOk;
    REQUIRE(soft.version == 5);
    CHECK(acc.add(soft));
    // zxing on the same frame
    std::string zt;
    CHECK(zxingReadQR(s.y8.data(), s.w, s.h, &zt) == 0);
  }
  CHECK(singleOk == 0);
  CHECK(acc.frames() == 3);
  DecodeResult fused = acc.tryDecode(QrOptions{});
  REQUIRE(fused.status == Status::Ok);
  CHECK(std::string(fused.text, fused.textLen) == truth);
}

TEST_CASE("qr: golden fixed images in core/tests/data/decode2d decode to the expected text") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode2d";
  FILE* f = std::fopen((dir + "/expected.tsv").c_str(), "r");
  REQUIRE(f != nullptr);
  char line[8192];
  int total = 0, ok = 0;
  while (std::fgets(line, sizeof line, f)) {
    char name[128], hex[8000];
    int glare = 0;
    if (std::sscanf(line, "%127s %d %7999s", name, &glare, hex) != 3) continue;
    std::string truth;
    for (size_t i = 0; hex[i] && hex[i + 1]; i += 2) {
      const char b[3] = {hex[i], hex[i + 1], 0};
      truth.push_back(static_cast<char>(std::strtol(b, nullptr, 16)));
    }
    std::vector<uint8_t> y8, mask;
    int w = 0, h = 0;
    REQUIRE(readPgm((dir + "/" + name).c_str(), y8, &w, &h));
    if (glare) glareMask(y8, w, h, mask);
    ImageView v{y8.data(), w, h, w};
    Candidate c[8];
    const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
    QrOptions opt;
    opt.effort = 1;
    bool hit = false;
    for (int i = 0; i < n && !hit; ++i) {
      DecodeResult r = decodeQR(v, c[i], opt, glare ? mask.data() : nullptr, scratch().data(), scratch().size());
      if (r.status == Status::Ok) {
        CHECK(std::string(r.text, r.textLen) == truth);  // never a wrong read
        hit = true;
      }
    }
    ++total;
    if (hit) ++ok;
    else MESSAGE("golden image not decoded: " << name);
  }
  std::fclose(f);
  CHECK(total >= 15);
  CHECK(ok == total);
}

// Default finder scan (agent N): rows step 2 + two-sided fill-in. Must find what the every-row scan
// finds: the golden images, and small modules (1.5-2.5 px, where one-sided fill-in lost ~10 pts).
TEST_CASE("qr finder: 2-row scan with two-sided fill-in reads what the every-row scan reads") {
  REQUIRE(se::qr::g_rowMode == 1);
  REQUIRE(se::qr::g_fill2 == 1);
  int okAll = 0, okStep = 0, total = 0;
  for (int i = 0; i < 30; ++i) {
    QrSymbol sym;
    const int ver = 1 + i % 4;
    std::string text = "N-FILL2-" + std::to_string(i);
    while (!encodeQR(text, 1, ver, -1, &sym)) text.pop_back();
    const float mod = 1.5f + 0.5f * static_cast<float>(i % 3);
    Frame f = renderScene(sym, mod, 0.2f * i, 0, 0, 700 + i);
    std::string got;
    se::qr::g_rowMode = 0;
    const bool a = localizeAndDecode(f, QrOptions{}, &got) && got == text;
    se::qr::g_rowMode = 1;
    const bool b = localizeAndDecode(f, QrOptions{}, &got) && got == text;
    okAll += a;
    okStep += b;
    ++total;
  }
  MESSAGE("small modules: every-row " << okAll << "/" << total << ", 2-row + fill-in " << okStep << "/" << total);
  CHECK(okStep >= okAll - 1);
  se::qr::g_fill2 = 0;  // one-sided fill-in (old rowMode 1) for reference
  int okOne = 0;
  for (int i = 0; i < 30; ++i) {
    QrSymbol sym;
    const int ver = 1 + i % 4;
    std::string text = "N-FILL2-" + std::to_string(i);
    while (!encodeQR(text, 1, ver, -1, &sym)) text.pop_back();
    Frame f = renderScene(sym, 1.5f + 0.5f * static_cast<float>(i % 3), 0.2f * i, 0, 0, 700 + i);
    std::string got;
    okOne += localizeAndDecode(f, QrOptions{}, &got) && got == text;
  }
  se::qr::g_fill2 = 1;
  MESSAGE("small modules: one-sided fill-in " << okOne << "/" << total);
}

// Guard (agent N): a candidate estimated at v >= 20 with neither timing pattern found is skipped
// (bogus glare / texture triples cost ~50 ms in still mode). Real large codes keep their timing.
TEST_CASE("qr: large versions (v20-v25) still decode with the no-timing guard") {
  int ok = 0, total = 0;
  for (int v : {20, 22, 25}) {
    QrSymbol sym;
    std::string text = "https://example.com/large-version-guard/" + std::to_string(v) + "/";
    while (text.size() < 300) text += "0123456789";
    while (!encodeQR(text, 0, v, -1, &sym)) text.pop_back();
    Frame f = renderScene(sym, 320.0f / (sym.dim + 8), 0.02f * (v - 21), 0, 0, 900 + v);
    std::string got;
    ++total;
    QrOptions o;
    o.effort = 1;
    int nc = 0;
    if (localizeAndDecode(f, o, &got, &nc) && got == text) ++ok;
    else {
      se::qr::g_noTimingMaxVersion = 99;
      const bool noGuard = localizeAndDecode(f, o, &got) && got == text;
      se::qr::g_noTimingMaxVersion = 20;
      MESSAGE("v" << v << " not read, candidates " << nc << ", without guard: " << noGuard);
    }
  }
  CHECK(ok == total);
}

TEST_CASE("qr finder binarizer: SIMD path is bit-exact with its scalar reference") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode2d";
  std::mt19937 rng(7);
  std::vector<uint8_t> a, b;
  for (int t = 0; t < 26; ++t) {
    std::vector<uint8_t> y8;
    int w = 0, h = 0;
    if (t < 22) {
      char name[64];
      std::snprintf(name, sizeof name, "/qr_%02d.pgm", t);
      if (!readPgm((dir + name).c_str(), y8, &w, &h)) continue;
    } else {  // odd sizes, random content, flat + noise patches
      w = 97 + t * 13, h = 61 + t * 7;
      y8.resize(static_cast<size_t>(w) * h);
      for (size_t i = 0; i < y8.size(); ++i) y8[i] = (i / w) % 40 < 20 ? 128 + rng() % 5 : rng() & 255;
    }
    ImageView v{y8.data(), w, h, w};
    a.assign(y8.size(), 7);
    b.assign(y8.size(), 9);
    qr::binarizeForTest(v, scratch().data(), scratch().size(), a.data(), 0);
    qr::binarizeForTest(v, scratch().data(), scratch().size(), b.data(), 1);
    CHECK(a == b);
  }
}

TEST_CASE("qr: localizeQRInRois finds the code inside an ML-style ROI") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode2d";
  std::vector<uint8_t> y8;
  int w = 0, h = 0;
  REQUIRE(readPgm((dir + "/qr_00.pgm").c_str(), y8, &w, &h));
  ImageView v{y8.data(), w, h, w};
  Candidate full[8];
  const int nf = localizeQR(v, 1.0f, full, 8, scratch().data(), scratch().size());
  REQUIRE(nf > 0);
  // ROI = the true quad in full-res coords of a 2x frame (scaleToFull 2), jittered like an ML box
  Candidate roi = full[0];
  for (PointF& p : roi.quad.p) { p.x = p.x * 2 + 6; p.y = p.y * 2 - 4; }
  Candidate c[8];
  const int n = localizeQRInRois(v, 2.0f, &roi, 1, c, 8, scratch().data(), scratch().size());
  REQUIRE(n > 0);
  for (int k = 0; k < 4; ++k) {
    CHECK(std::fabs(c[0].quad.p[k].x - 2 * full[0].quad.p[k].x) < 3.0f);
    CHECK(std::fabs(c[0].quad.p[k].y - 2 * full[0].quad.p[k].y) < 3.0f);
  }
  // decode from the ROI candidate mapped back to img coords
  Candidate back = c[0];
  for (PointF& p : back.quad.p) { p.x *= 0.5f; p.y *= 0.5f; }
  back.moduleEstimatePx *= 0.5f;
  QrOptions opt;
  CHECK(decodeQR(v, back, opt, nullptr, scratch().data(), scratch().size()).status == Status::Ok);
}

TEST_CASE("qr: inverted (light-on-dark) code reads after invertImage") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode2d";
  std::vector<uint8_t> y8;
  int w = 0, h = 0;
  REQUIRE(readPgm((dir + "/qr_00.pgm").c_str(), y8, &w, &h));
  for (auto& p : y8) p = static_cast<uint8_t>(255 - p);  // light-on-dark scene
  ImageView v{y8.data(), w, h, w};
  Candidate c[8];
  QrOptions opt;
  int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
  bool direct = false;
  for (int i = 0; i < n; ++i) direct |= decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size()).status == Status::Ok;
  CHECK_FALSE(direct);
  invertImage(v, v);  // the cascade's inverted-polarity step
  n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
  bool ok = false;
  for (int i = 0; i < n && !ok; ++i) ok = decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size()).status == Status::Ok;
  CHECK(ok);
}

// Real label (iPhone clip Qr_glare-23-57-04, 160x160 crop): a scratch crosses the bottom-left finder's
// ring exactly on its centre row and column, so both centre-line cross-checks fail. findFinderNear
// retries them 0.6 / 1.1 module off the centre line (status/T.md).
TEST_CASE("findFinderNear: ring cut on the centre lines (real frame)") {
  FILE* f = std::fopen(SE_TEST_DATA_DIR "/real/qr_finder_scratch.pgm", "rb");
  if (!f) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  int w = 0, h = 0, mx = 0;
  REQUIRE(std::fscanf(f, "P5 %d %d %d", &w, &h, &mx) == 3);
  std::fgetc(f);
  std::vector<uint8_t> px(static_cast<size_t>(w) * h);
  REQUIRE(std::fread(px.data(), 1, px.size(), f) == px.size());
  std::fclose(f);
  const se::ImageView v{px.data(), w, h, w};
  se::qr::FinderHit hit;
  REQUIRE(se::qr::findFinderNear(v, 78.f, 82.f, 8.4f, 2.f, &hit));
  CHECK(std::fabs(hit.x - 80.f) < 3.f);
  CHECK(std::fabs(hit.y - 80.f) < 3.f);
  CHECK(hit.module > 7.f);
  CHECK(hit.module < 10.f);
}

// Real foil label (clip Foil-wrinkle-qr-02-15, frame 32, 300x300 crop, v4-H mask 3): a centre logo plus a
// wrinkle leave 9-10 wrong codewords per block (16 EC). Only the centre-logo erasure retry reads it (S6).
TEST_CASE("qr logo erasure: foil label with a centre logo reads only with the logo erasures") {
  std::vector<uint8_t> y8;
  int w = 0, h = 0;
  if (!readPgm(SE_TEST_DATA_DIR "/real/qr_foil_logo_crop.pgm", y8, &w, &h)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  ImageView v{y8.data(), w, h, w};
  auto run = [&](int logo) {
    se::qr::g_logoErasure = logo;
    Candidate c[8];
    const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size(), 0);
    QrOptions opt;
    opt.effort = 2;
    std::string text;
    for (int i = 0; i < n && text.empty(); ++i) {
      DecodeResult r = decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size());
      if (r.status == Status::Ok) text.assign(r.text, r.textLen);
    }
    se::qr::g_logoErasure = 1;
    return text;
  };
  CHECK(run(0).empty());
  const std::string text = run(1);  // the number stays private
  CHECK(text.rfind("https://wa.me/", 0) == 0);
  CHECK(text.size() == 26);
}

// Logo erasures keep minSlack: random soft codewords (v2-v6, ec Q/H, every mask) never decode.
TEST_CASE("qr logo erasure: no decode from random codewords") {
  std::mt19937 rng(11);
  static QrSoftCodewords f;
  QrFusionAccumulator acc;
  int ok = 0;
  for (int it = 0; it < 3000; ++it) {
    f.version = 2 + it % 5;
    f.ecLevel = 2 + (it / 5) % 2;
    f.mask = (it / 10) % 8;
    f.numCodewords = qr::totalCodewords(f.version);
    for (int k = 0; k < f.numCodewords; ++k) {
      f.erased[k] = 0;
      for (int b = 0; b < 8; ++b) f.bits[k * 8 + b] = static_cast<int8_t>(static_cast<int>(rng() % 255) - 127);
    }
    acc.reset();
    acc.add(f);
    QrOptions o;
    ok += acc.tryDecode(o).status == Status::Ok;
  }
  CHECK(ok == 0);
}

// Label cut right at a finder (clip Glare_on_parte_of_the_qr, frame 30, 140x140 crop): the outer dark
// ring merges with the dark background, no quiet zone. findFinderNear's open-ended pass finds it (S6).
TEST_CASE("findFinderNear: finder without quiet zone on one side (real frame)") {
  std::vector<uint8_t> y8;
  int w = 0, h = 0;
  if (!readPgm(SE_TEST_DATA_DIR "/real/qr_open_finder_crop.pgm", y8, &w, &h)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  const se::ImageView v{y8.data(), w, h, w};
  se::qr::FinderHit hit;
  REQUIRE(se::qr::findFinderNear(v, 66.f, 66.f, 10.f, 3.f, &hit));
  CHECK(std::fabs(hit.x - 62.5f) < 3.f);
  CHECK(std::fabs(hit.y - 65.5f) < 3.f);
  CHECK(hit.module > 8.f);
  CHECK(hit.module < 12.f);
}

// Real bent label (iPhone clip Bent-01-05-53, frame 10, 300x250 crop, v2-L): the cylinder bend puts
// the far corner ~1.25 modules off the finder + alignment homography. Only the non-planar mesh
// fallback reads it (status/Y.md).
TEST_CASE("qr mesh: bent real label reads only with the warp mesh fallback") {
  std::vector<uint8_t> y8;
  int w = 0, h = 0;
  if (!readPgm(SE_TEST_DATA_DIR "/real/qr_bent_crop.pgm", y8, &w, &h)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  ImageView v{y8.data(), w, h, w};
  auto run = [&](int mesh) {
    se::qr::g_meshFallback = mesh;
    Candidate c[8];
    const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
    QrOptions opt;
    opt.effort = 1;
    std::string text;
    for (int i = 0; i < n && text.empty(); ++i) {
      DecodeResult r = decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size());
      if (r.status == Status::Ok) text.assign(r.text, r.textLen);
    }
    se::qr::g_meshFallback = 1;
    return text;
  };
  CHECK(run(0).empty());
  const std::string text = run(1);  // the parcel number stays private
  CHECK(text.rfind("{\"id\":\"", 0) == 0);
  CHECK(text.size() == 29);
}

// Synthetic cylinder bend + tilt (qr_bench "curvature + tilt": 48 -> 66 % with the mesh): the mesh
// must not lose codes the homography reads, and must never return a wrong text.
TEST_CASE("qr mesh: synthetic curvature reads at least as well with the mesh, no wrong reads") {
  SceneParams p;
  p.curvature = 1.0f / 18;
  p.tilt = 0.25f;
  p.maxAngle = 0.5f;
  p.modPx = 5;
  p.maxVersion = 4;
  int ok[2] = {0, 0};
  for (int mesh = 0; mesh < 2; ++mesh) {
    se::qr::g_meshFallback = mesh;
    std::mt19937 rng(1234);
    for (int k = 0; k < 30; ++k) {
      Scene sc;
      makeScene(p, rng, &sc);
      ImageView v{sc.y8.data(), sc.w, sc.h, sc.w};
      Candidate c[8];
      const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
      QrOptions opt;
      opt.effort = 1;
      for (int i = 0; i < n; ++i) {
        DecodeResult r = decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size());
        if (r.status != Status::Ok) continue;
        CHECK(std::string(r.text, r.textLen) == sc.text);
        ++ok[mesh];
        break;
      }
    }
  }
  se::qr::g_meshFallback = 1;
  MESSAGE("curvature+tilt reads: homography " << ok[0] << "/30, mesh " << ok[1] << "/30");
  CHECK(ok[1] >= ok[0]);
  CHECK(ok[1] > ok[0]);
}

// A crease beside the top-right finder swallows paper there: the grid jumps by over a module next to a finder that is
// itself flat. The mesh must hold on to the finder instead of smearing the jump over it (real wrinkled label).
namespace {
// Reads out of 24. rubbed: the ink is also rubbed off along thin curved lines, brighter than the paper.
int creasedReads(bool rubbed) {
  int ok = 0, total = 0;
  for (int k = 0; k < 24; ++k) {
    QrSymbol sym;
    const std::string text = "{\"id\":\"1234567890" + std::to_string(k % 10) + "\",\"t\":\"lm\"}";
    REQUIRE(encodeQR(text, 0, 2, -1, &sym));
    const float m = 8.0f, lost = 0.8f + 0.1f * (k / 4), at = sym.dim - 8.5f;  // modules swallowed, crease column
    const int W = 320, H = 300;
    std::vector<uint8_t> y8(W * H);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        float s = 0;
        for (int q = 0; q < 4; ++q) {
          const float v = (y + 0.25f + 0.5f * (q >> 1) - 50) / m;
          float u = (x + 0.25f + 0.5f * (q & 1) - 50) / m;
          const float a = std::clamp(1.0f - v / sym.dim, 0.0f, 1.0f);  // deepest at the top edge, gone at the bottom
          if (u > at - 0.5f * lost * a) u += lost * a;
          const int c = static_cast<int>(std::floor(u)), r = static_cast<int>(std::floor(v));
          s += r >= 0 && c >= 0 && r < sym.dim && c < sym.dim && sym.dark(r, c) ? 50.f : 200.f;
        }
        s /= 4;
        if (rubbed)
          for (int l = 0; l < 2; ++l) {
            const float at2 = 90.f + 55.f * l + 2.f * k + 25.f * std::sin(0.02f * x + l);
            s += (250.f - s) * std::clamp(2.6f - std::fabs(y - at2), 0.0f, 1.0f);
          }
        y8[static_cast<size_t>(y) * W + x] = static_cast<uint8_t>(s);
      }
    const ImageView v{y8.data(), W, H, W};
    Candidate c[8];
    const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size());
    QrOptions opt;
    opt.effort = 1;
    ++total;
    for (int i = 0; i < n; ++i) {
      const DecodeResult r = decodeQR(v, c[i], opt, nullptr, scratch().data(), scratch().size());
      if (r.status != Status::Ok) continue;
      CHECK(std::string(r.text, r.textLen) == text);
      ++ok;
      break;
    }
  }
  MESSAGE("creased reads " << ok << "/" << total);
  return ok;
}
}  // namespace

TEST_CASE("qr mesh: crease beside a finder") { CHECK(creasedReads(false) >= 18); }  // free finder nodes: 16

TEST_CASE("qr mesh: ink rubbed off along creases") { CHECK(creasedReads(true) >= 5); }  // centre sampling only: 0

// A flat grid of a bent code has the right format but noise as data; the mesh grid of a frame is mostly right.
TEST_CASE("qr fusion: good grids outweigh noise, a wrong format does not lock the track") {
  QrSymbol sym;
  REQUIRE(encodeQR("fusion test", 0, 2, -1, &sym));
  std::vector<uint8_t> y8(300 * 300, 200);
  for (int y = 0; y < 200; ++y)
    for (int x = 0; x < 200; ++x)
      if (sym.dark(y / 8, x / 8)) y8[(y + 50) * 300 + x + 50] = 50;
  const ImageView v{y8.data(), 300, 300, 300};
  Candidate c[4];
  REQUIRE(localizeQR(v, 1.0f, c, 4, scratch().data(), scratch().size()) > 0);
  static QrSoftCodewords good, noise;
  REQUIRE(decodeQR(v, c[0], QrOptions{}, nullptr, scratch().data(), scratch().size(), &good).status == Status::Ok);
  REQUIRE(good.quality > 0.5f);
  static QrFusionAccumulator acc;
  acc.reset();
  std::mt19937 rng(3);
  auto randomBits = [&] {
    noise = good;
    noise.quality = 0.15f;
    for (int k = 0; k < noise.numCodewords * 8; ++k) noise.bits[k] = static_cast<int8_t>(static_cast<int>(rng() % 255) - 127);
  };
  for (int f = 0; f < 6; ++f) {
    randomBits();
    CHECK(acc.add(noise));
  }
  CHECK(acc.tryDecode(QrOptions{}).status != Status::Ok);
  CHECK(acc.add(good, false));  // better grid of the same frame
  CHECK(acc.frames() == 6);
  CHECK(acc.tryDecode(QrOptions{}).status == Status::Ok);
  // three frames of a wrong mask, then the right one
  acc.reset();
  for (int f = 0; f < 3; ++f) {
    randomBits();
    noise.mask = (good.mask + 1) % 8;
    CHECK(acc.add(noise));
  }
  CHECK_FALSE(acc.add(good));
  CHECK_FALSE(acc.add(good));
  CHECK(acc.add(good));
  CHECK(acc.tryDecode(QrOptions{}).status == Status::Ok);
}

// ---- live QR speed-ups (agent Q, status/Q.md) ----
namespace {
bool neverUp(void*) { return false; }  // a live deadline that never fires
}

// Live effort 2 on a box with no finder at any corner (ML-only box on texture) returns before any
// grid sampling; still images (no deadline hook) keep the full search.
TEST_CASE("qr live: effort-2 decode without any finder skips the search") {
  QrSymbol sym;
  REQUIRE(encodeQR("https://example.com/live", 1, 2, -1, &sym));
  Frame f = renderScene(sym, 4.0f, 0.2f, 0, 0, 7);
  Candidate c;
  c.kind = CandidateKind::Matrix2D;
  c.quad = Quad{{{20, 20}, {120, 20}, {120, 120}, {20, 120}}};  // background corner, no code
  c.moduleEstimatePx = 4.0f;
  QrOptions opt;
  opt.effort = 2;
  opt.timeUp = &neverUp;
  CHECK(decodeQR(f.view(), c, opt, nullptr, scratch().data(), scratch().size()).status == Status::NotFound);
#if !defined(__EMSCRIPTEN__)
  const long s0 = se::qr::g_stats.samples[0];
  decodeQR(f.view(), c, opt, nullptr, scratch().data(), scratch().size());
  CHECK(se::qr::g_stats.samples[0] == s0);  // live: no sampling
  opt.timeUp = nullptr;
  decodeQR(f.view(), c, opt, nullptr, scratch().data(), scratch().size());
  CHECK(se::qr::g_stats.samples[0] > s0);  // still: full search
#endif
}

// Live effort 1 on a candidate whose corner order is off by 180 deg: the TL finder sits at the BR
// slot, which plain effort 1 never searches (it would use the predicted centre, ~2.5 modules off).
// The missing-corner search finds it.
TEST_CASE("qr live: effort 1 searches the missing corners of a 2-finder candidate") {
  QrSymbol sym;
  const std::string text = "https://example.com/bent";
  REQUIRE(encodeQR(text, 1, 3, -1, &sym));
  Frame f = renderScene(sym, 4.0f, 0.1f, 0, 0, 11);
  Candidate c[8];
  REQUIRE(localizeQR(f.view(), 1.0f, c, 8, scratch().data(), scratch().size()) > 0);
  Candidate rot = c[0];
  for (int k = 0; k < 4; ++k) rot.quad.p[k] = c[0].quad.p[(k + 2) & 3];
  // and the corner at the true TL off by ~2.5 modules: its predicted finder centre alone is wrong
  const float d = 2.5f * c[0].moduleEstimatePx;
  rot.quad.p[2].x -= d;
  rot.quad.p[2].y -= d;
  QrOptions opt;
  opt.effort = 1;
  opt.timeUp = &neverUp;
  const DecodeResult r = decodeQR(f.view(), rot, opt, nullptr, scratch().data(), scratch().size());
  REQUIRE(r.status == Status::Ok);
  CHECK(std::string(r.text, r.textLen) == text);
}

// A timing-verified 2-finder candidate (third finder erased) scores high enough to compete with
// Code 128 candidates (was 0.3 * timing score), but below every triple of the same image.
TEST_CASE("qr finder: 2-finder candidates score 0.6-0.8, below triples") {
  QrSymbol sym;
  REQUIRE(encodeQR("https://example.com/two-finders", 1, 3, -1, &sym));
  Frame f = renderScene(sym, 4.0f, 0.15f, 0, 0, 13);
  Candidate c[8];
  const int n = localizeQR(f.view(), 1.0f, c, 8, scratch().data(), scratch().size());
  REQUIRE(n > 0);
  for (int i = 1; i < n; ++i) CHECK(c[i].score < c[0].score);  // the triple ranks first
  // erase the BL finder (7x7 modules + separator) with the light background
  const Quad& q = c[0].quad;
  const float dim = static_cast<float>(sym.dim), k = 3.5f / dim;
  const PointF bl{q.p[3].x + (q.p[0].x - q.p[3].x) * k + (q.p[2].x - q.p[3].x) * k,
                  q.p[3].y + (q.p[0].y - q.p[3].y) * k + (q.p[2].y - q.p[3].y) * k};
  const float rad = 5.0f * c[0].moduleEstimatePx;
  for (int y = 0; y < f.h; ++y)
    for (int x = 0; x < f.w; ++x)
      if (std::fabs(x - bl.x) < rad && std::fabs(y - bl.y) < rad) f.y8[static_cast<size_t>(y) * f.w + x] = 200;
  const int n2 = localizeQR(f.view(), 1.0f, c, 8, scratch().data(), scratch().size());
  REQUIRE(n2 > 0);
  float best = 0;
  for (int i = 0; i < n2; ++i) best = std::max(best, c[i].score);
  CHECK(best >= 0.6f);
  CHECK(best <= 0.8f);
}

// QR printed on foil: rings of ~0.55 module, gaps of ~1.45, and a label cut at two finders, whose outer rings run into
// the dark background. `cut`: no quiet zone on the left.
namespace {
int thinInkReads(bool cut) {
  int ok = 0;
  for (int k = 0; k < 12; ++k) {
    QrSymbol sym;
    const std::string text = "https://example.com/foil" + std::to_string(k);
    REQUIRE(encodeQR(text, 3, 4, -1, &sym));
    const float m = 3.6f + 0.1f * k, bias = 0.22f, ang = 0.01f * (k - 6), ca = std::cos(ang) / m, sa = std::sin(ang) / m;
    const int W = 260, H = 240, ss = 4;
    std::vector<uint8_t> y8(W * H);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        float s = 0;
        for (int q = 0; q < ss * ss; ++q) {
          const float px = x + (q % ss + 0.5f) / ss - 40, py = y + (q / ss + 0.5f) / ss - 40;
          const float u = ca * px + sa * py, v = ca * py - sa * px;
          auto dark = [&](float a, float b) {
            const int c = static_cast<int>(std::floor(a)), r = static_cast<int>(std::floor(b));
            return r >= 0 && c >= 0 && r < sym.dim && c < sym.dim && sym.dark(r, c);
          };
          const bool ink = dark(u - bias, v - bias) && dark(u + bias, v - bias) && dark(u - bias, v + bias) && dark(u + bias, v + bias);
          const bool label = u > (cut ? bias : -3) && v > -3 && u < sym.dim + 3 && v < sym.dim + 3;
          s += ink || !label ? 50.f : 180.f;
        }
        y8[static_cast<size_t>(y) * W + x] = static_cast<uint8_t>(s / (ss * ss));
      }
    const ImageView v{y8.data(), W, H, W};
    QrOptions o;
    o.thinInk = true;
    Candidate c[8];
    const int n = localizeQR(v, 1.0f, c, 8, scratch().data(), scratch().size(), -1, true);
    for (int i = 0; i < n; ++i) {
      const DecodeResult r = decodeQR(v, c[i], o, nullptr, scratch().data(), scratch().size());
      if (r.status != Status::Ok) continue;
      CHECK(std::string(r.text, r.textLen) == text);
      ++ok;
      break;
    }
  }
  MESSAGE("thin ink reads " << ok << "/12, cut " << cut);
  return ok;
}
}  // namespace

TEST_CASE("qr finder: thin ink rings (foil)") { CHECK(thinInkReads(false) >= 11); }

TEST_CASE("qr finder: thin ink rings, label cut at the finders") { CHECK(thinInkReads(true) >= 8); }
