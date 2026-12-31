#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "decode1d/code128.h"
#include "decode1d/code128_tables.h"
#include "decode1d/tests/harness.h"
#include "localize/linear1d.h"
#include "doctest.h"

using namespace se;
using namespace se::testgen;
using namespace se::testh;

TEST_CASE("code128 encoder roundtrip through codesToText") {
  const char* samples[] = {"HELLO-123", "0123456789", "abc", "A1b2C3d4e5", "12345678901234567890X", "x"};
  for (const char* s : samples) {
    std::vector<uint8_t> codes;
    REQUIRE(encodeCode128(s, int(std::strlen(s)), false, &codes));
    char txt[256];
    int len;
    bool gs1, ri;
    REQUIRE(detail::code128CodesToText(codes.data(), int(codes.size()), true, txt, 256, &len, &gs1, &ri));
    CHECK(std::string(txt, size_t(len)) == s);
    CHECK(!gs1);
  }
  // GS1: FNC1 first -> "]C1" prefix, later FNC1 -> GS
  const char g[] = "0109501101530003\x1d" "10ABC";
  std::vector<uint8_t> codes;
  REQUIRE(encodeCode128(g, int(sizeof(g) - 1), true, &codes));
  char txt[256];
  int len;
  bool gs1, ri;
  REQUIRE(detail::code128CodesToText(codes.data(), int(codes.size()), true, txt, 256, &len, &gs1, &ri));
  CHECK(gs1);
  CHECK(std::string(txt, size_t(len)) == std::string("]C1") + g);
}

TEST_CASE("code128 shift and code set A control chars") {
  // start B, 'a', SHIFT, A-set control (code 64+1 = SOH), 'b', checksum computed here
  std::vector<uint8_t> codes = {c128::kStartB, uint8_t('a' - 32), c128::kShift, 65, uint8_t('b' - 32)};
  int sum = codes[0];
  for (size_t i = 1; i < codes.size(); ++i) sum += int(i) * codes[i];
  codes.push_back(uint8_t(sum % 103));
  char txt[64];
  int len;
  bool gs1, ri;
  REQUIRE(detail::code128CodesToText(codes.data(), int(codes.size()), true, txt, 64, &len, &gs1, &ri));
  CHECK(std::string(txt, size_t(len)) == std::string("a\x01" "b"));
}

TEST_CASE("DoG filter SIMD/scalar parity (bit-exact)") {
  Rng r(3);
  std::vector<float> in(1031), a(1031), b(1031);
  for (auto& v : in) v = r.uni(0, 255);
  for (float sigma : {0.5f, 1.0f, 2.3f, 4.f}) {
    float k[25];
    const int R = detail::makeDogKernel(sigma, k);
    for (int n : {7, 30, 1031}) {
      detail::dogFilterScalar(in.data(), n, k, R, a.data());
      detail::dogFilter(in.data(), n, k, R, b.data());
      CHECK(std::memcmp(a.data(), b.data(), sizeof(float) * size_t(n)) == 0);
    }
  }
}

static bool decodeRendered(RenderParams p, const char* text, Code128Info* info = nullptr, bool mask = false,
                           bool invertImg = false, bool invertOpt = false) {
  std::vector<uint8_t> codes;
  encodeCode128(text, int(std::strlen(text)), false, &codes);
  std::vector<uint8_t> img(size_t(p.W) * p.H);
  RenderInfo ri;
  renderBars(codesToWidths(codes), p, img.data(), p.W, &ri);
  if (invertImg)
    for (auto& px : img) px = uint8_t(255 - px);
  ImageView v{img.data(), p.W, p.H, p.W};
  std::vector<uint8_t> m;
  if (mask) makeGlareMask(v, &m);
  Pipeline pl;
  pl.opt.level = 0;
  pl.opt.invertPolarity = invertOpt;
  std::string got;
  return pl.runCandidate(v, candidateFromRender(ri, p.modulePx), mask ? m.data() : nullptr, &got, info) &&
         got == text;
}

TEST_CASE("code128 clean decode, both directions") {
  RenderParams p;
  Code128Info info;
  CHECK(decodeRendered(p, "SCAN-ENGINE-42", &info));
  CHECK(info.strict);
  p.angleDeg = 180;
  CHECK(decodeRendered(p, "SCAN-ENGINE-42"));
  p.angleDeg = 33;
  CHECK(decodeRendered(p, "0123456789012"));
}

TEST_CASE("code128 inverted (light bars on dark): fails as-is, reads with invertPolarity") {
  RenderParams p;
  CHECK(!decodeRendered(p, "INVERTED-128", nullptr, false, true, false));
  CHECK(decodeRendered(p, "INVERTED-128", nullptr, false, true, true));
  p.angleDeg = 180;
  CHECK(decodeRendered(p, "INVERTED-128", nullptr, false, true, true));
  p.angleDeg = 20;
  p.defocusSigma = 1.2f;
  p.noiseSigma = 4.f;
  CHECK(decodeRendered(p, "0123456789", nullptr, false, true, true));
  // normal polarity must not read with the option set
  p = RenderParams{};
  CHECK(!decodeRendered(p, "INVERTED-128", nullptr, false, false, true));
}

TEST_CASE("code128 deadline hook") {
  RenderParams p;
  std::vector<uint8_t> img(size_t(p.W) * p.H, 128);  // blank: nothing to read
  ImageView v{img.data(), p.W, p.H, p.W};
  Candidate c;
  c.quad.p[0] = {400, 300};
  c.quad.p[1] = {800, 300};
  c.quad.p[2] = {800, 400};
  c.quad.p[3] = {400, 400};
  Code128Options opt;
  opt.timeUp = [](void*) { return true; };
  std::vector<uint8_t> scr(decodeCode128ScratchBytes(opt));
  DecodeResult r = decodeCode128(v, c, opt, nullptr, scr.data(), scr.size());
  CHECK(r.status == Status::OutOfBudget);
  std::vector<uint8_t> tiny(16);
  r = decodeCode128(v, c, opt, nullptr, tiny.data(), tiny.size());
  CHECK(r.status == Status::OutOfMemory);
}

// ---------------------------------------------------------------------------------------------
// Fixed fixtures (core/tests/data/decode1d, written by `bench_decode1d fixtures`)
// ---------------------------------------------------------------------------------------------
struct FixtureRow {
  std::string file, text;
  float angle = 0, module = 0;
  Quad quad;
};

static std::vector<FixtureRow> loadManifest(const std::string& dir) {
  std::vector<FixtureRow> rows;
  FILE* f = std::fopen((dir + "/manifest.txt").c_str(), "r");
  if (!f) return rows;
  char line[512];
  while (std::fgets(line, sizeof line, f)) {
    if (line[0] == '#') continue;
    char file[128], text[128];
    FixtureRow r;
    float q[8];
    if (std::sscanf(line, "%127s %127s %f %f %f %f %f %f %f %f %f %f", file, text, &r.angle, &r.module, &q[0], &q[1],
                    &q[2], &q[3], &q[4], &q[5], &q[6], &q[7]) != 12)
      continue;
    r.file = file;
    r.text = text;
    for (int k = 0; k < 4; ++k) r.quad.p[k] = {q[2 * k], q[2 * k + 1]};
    rows.push_back(r);
  }
  std::fclose(f);
  return rows;
}

TEST_CASE("code128 fixtures: GT candidate and localizer+reader") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d";
  const auto rows = loadManifest(dir);
  REQUIRE(rows.size() >= 10);
  for (const auto& r : rows) {
    Frame fr;
    REQUIRE(readPGM((dir + "/" + r.file).c_str(), &fr));
    ImageView v = fr.view();
    std::vector<uint8_t> mask;
    makeGlareMask(v, &mask);
    Candidate c;
    c.quad = r.quad;
    c.angleRad = r.angle;
    c.moduleEstimatePx = r.module;
    c.kind = CandidateKind::Linear1D;
    Pipeline pl;
    std::string got;
    const bool ok = pl.runCandidate(v, c, mask.data(), &got);
    std::string gotE;
    const bool okE = pl.runE2E(v, mask.data(), &gotE);
    INFO(r.file);
    if (r.text == "-") {
      CHECK(!ok);
      CHECK(!okE);
    } else {
      CHECK(ok);
      CHECK(got == r.text);
      CHECK(okE);
      CHECK(gotE == r.text);
    }
  }
}

TEST_CASE("code128 module estimate from element edges") {
  std::vector<uint8_t> codes;
  REQUIRE(encodeCode128("FIXTURE-01", 10, false, &codes));
  const std::vector<uint8_t> w = codesToWidths(codes);
  for (const float m : {1.2f, 2.f, 3.5f}) {
    std::vector<float> e(1, 0.f), tmp(w.size() + 1);
    for (const uint8_t k : w) e.push_back(e.back() + m * k);
    CHECK(detail::moduleFromEdges(e.data(), int(e.size()), tmp.data()) == doctest::Approx(m));
  }
  // under 24 edges: no estimate
  const float few[4] = {0, 2, 4, 8};
  float tmp[4];
  CHECK(detail::moduleFromEdges(few, 4, tmp) == 0.f);
}

// Measured module (Code128Info::moduleMeasuredPx) on the fixed fixtures, with no module hint. Sharp: within
// -10%..+40% (1.2 px reads 1.66); blur merges narrow elements, so it reads high (3 px -> 4.4 / 5.8).
TEST_CASE("code128 fixtures: measured module") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d";
  const auto rows = loadManifest(dir);
  REQUIRE(rows.size() >= 10);
  Code128Options opt;
  std::vector<uint8_t> scratch(decodeCode128ScratchBytes(opt));
  for (const auto& r : rows) {
    if (r.module <= 0) continue;
    Frame fr;
    REQUIRE(readPGM((dir + "/" + r.file).c_str(), &fr));
    Candidate c;
    c.quad = r.quad;
    c.angleRad = r.angle;
    c.kind = CandidateKind::Linear1D;
    Code128Info info;
    decodeCode128(fr.view(), c, opt, nullptr, scratch.data(), scratch.size(), &info);
    INFO(r.file << " truth " << r.module << " measured " << info.moduleMeasuredPx);
    const bool blurred = r.file.rfind("defocus", 0) == 0 || r.file.rfind("motion", 0) == 0;
    CHECK(info.moduleMeasuredPx >= 0.9f * r.module);
    CHECK(info.moduleMeasuredPx <= (blurred ? 2.f : 1.4f) * r.module);
  }
}

// Level-1 chunking (Code128Resume): fixtures that level 0 misses (core/tests/data/decode1d/l1chunk,
// written by `bench_decode1d l1fixtures`). timeUp fires after `allow` polls in every call.
namespace {
struct ChunkGate {
  int polls = 0, allow = 1;
  static bool hook(void* p) {
    ChunkGate* g = static_cast<ChunkGate*>(p);
    return g->polls++ >= g->allow;
  }
};
bool sameResult(const DecodeResult& a, const DecodeResult& b) {
  if (a.status != b.status) return false;
  if (a.status != Status::Ok) return true;
  return a.textLen == b.textLen && !std::memcmp(a.text, b.text, size_t(a.textLen)) && a.confidence == b.confidence &&
         !std::memcmp(&a.quad, &b.quad, sizeof(Quad));
}
}  // namespace

TEST_CASE("code128 level-1 chunking: chunked == one call; resumes on a shifted frame") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d/l1chunk";
  const auto rows = loadManifest(dir);
  REQUIRE(rows.size() == 4);
  for (const auto& row : rows) {
    INFO(row.file);
    Frame fr;
    REQUIRE(readPGM((dir + "/" + row.file).c_str(), &fr));
    const ImageView v = fr.view();
    Candidate c;
    c.quad = row.quad;
    c.angleRad = row.angle;
    c.moduleEstimatePx = row.module;
    c.kind = CandidateKind::Linear1D;
    Code128Options o;
    std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
    REQUIRE(decodeCode128(v, c, o, nullptr, scr.data(), scr.size()).status != Status::Ok);  // level 0 misses
    o.level = 1;
    const DecodeResult ref = decodeCode128(v, c, o, nullptr, scr.data(), scr.size());
    const bool wantRead = row.text != "-";
    CHECK((ref.status == Status::Ok) == wantRead);
    if (wantRead) CHECK(std::string(ref.text, size_t(ref.textLen)) == row.text);
    for (int allow : {1, 2, 3, 5, 9, 17}) {
      INFO("allow " << allow);
      Code128Resume rs;
      ChunkGate g;
      g.allow = allow;
      Code128Options oc = o;
      oc.timeUp = &ChunkGate::hook;
      oc.timeUpCtx = &g;
      oc.resume = &rs;
      DecodeResult r;
      int calls = 0;
      for (; calls < 4000; ++calls) {
        g.polls = 0;
        Code128Info inf;
        r = decodeCode128(v, c, oc, nullptr, scr.data(), scr.size(), &inf);
        if (r.status != Status::OutOfBudget) break;
        REQUIRE(inf.suspended);  // every call makes progress and saves it
        REQUIRE(rs.pending());
      }
      CHECK(calls >= (allow <= 3 ? 3 : 1));
      CHECK(sameResult(ref, r));
      CHECK(!rs.pending());  // reset after the final call
    }
    if (!wantRead) continue;
    // resume on the next "frame": code and candidate moved by (+3, +2) px
    std::vector<uint8_t> moved(size_t(v.w) * v.h);
    for (int y = 0; y < v.h; ++y)
      for (int x = 0; x < v.w; ++x)
        moved[size_t(y) * v.w + x] = v.data[size_t(std::max(0, y - 2)) * v.stride + std::max(0, x - 3)];
    const ImageView v2{moved.data(), v.w, v.h, v.w};
    Candidate c2 = c;
    for (auto& p : c2.quad.p) p.x += 3, p.y += 2;
    for (int split : {2, 6, 12}) {  // calls on frame 1 before moving on
      INFO("split " << split);
      Code128Resume rs;
      ChunkGate g;
      Code128Options oc = o;
      oc.timeUp = &ChunkGate::hook;
      oc.timeUpCtx = &g;
      oc.resume = &rs;
      DecodeResult r;
      bool resumedOn2 = false, reached = false;
      for (int call = 0; call < 4000; ++call) {
        g.polls = 0;
        Code128Info inf;
        const bool second = call >= split;
        r = decodeCode128(second ? v2 : v, second ? c2 : c, oc, nullptr, scr.data(), scr.size(), &inf);
        if (call == split) reached = true, resumedOn2 = inf.resumedFrom > 0;
        if (r.status != Status::OutOfBudget) break;
      }
      CHECK(reached);
      CHECK(resumedOn2);
      REQUIRE(r.status == Status::Ok);
      CHECK(std::string(r.text, size_t(r.textLen)) == row.text);
    }
    // frames alternate between the original and the moved code while the candidate stays put (localizer
    // jitter): a run in progress is re-aligned on the edges of its scanline
    for (int allow : {2, 5}) {
      INFO("alternating, allow " << allow);
      Code128Resume rs;
      ChunkGate g;
      g.allow = allow;
      Code128Options oc = o;
      oc.timeUp = &ChunkGate::hook;
      oc.timeUpCtx = &g;
      oc.resume = &rs;
      DecodeResult r;
      int realigned = 0, restarted = 0;
      for (int call = 0; call < 4000; ++call) {
        g.polls = 0;
        Code128Info inf;
        r = decodeCode128((call & 1) ? v2 : v, c, oc, nullptr, scr.data(), scr.size(), &inf);
        realigned += inf.realigned > 0;
        restarted += inf.realigned < 0;
        if (r.status != Status::OutOfBudget) break;
      }
      MESSAGE(row.file << " alternating frames, allow " << allow << ": realigned " << realigned << " restarted " << restarted);
      CHECK(realigned >= 3);
      CHECK(restarted <= realigned / 4);
      REQUIRE(r.status == Status::Ok);
      CHECK(std::string(r.text, size_t(r.textLen)) == row.text);
    }
    // direction changed (other candidate): saved progress is dropped, the run starts over
    {
      Code128Resume rs;
      ChunkGate g;
      Code128Options oc = o;
      oc.timeUp = &ChunkGate::hook;
      oc.timeUpCtx = &g;
      oc.resume = &rs;
      for (int call = 0; call < 6; ++call) {
        g.polls = 0;
        decodeCode128(v, c, oc, nullptr, scr.data(), scr.size());
      }
      REQUIRE(rs.pending());
      Candidate cr = c;
      cr.angleRad += 0.4f;
      g.polls = 0;
      Code128Info inf;
      decodeCode128(v, cr, oc, nullptr, scr.data(), scr.size(), &inf);
      CHECK(inf.resumedFrom == 0);
    }
  }
}

TEST_CASE("code128 read-rate regression on generated hard conditions (no wrong reads)") {
  Pipeline pl;
  struct Want {
    const char* name;
    int minPct;
  };
  const Want wants[] = {{"clean", 100}, {"module_1.2", 70}, {"motion_6", 70}, {"defocus_2", 70},
                        {"contrast_10", 90}, {"dark_noise", 90}, {"glare_20", 80}, {"angle_60", 90}};
  int idx = 0;
  for (const auto& c : conditions()) {
    ++idx;
    for (const Want& w : wants) {
      if (std::strcmp(c.name, w.name)) continue;
      RateRow r = runCondition(c, 10, 1000u * idx, pl, false);
      INFO(c.name);
      CHECK(r.wrong == 0);
      CHECK(r.okGT * 100 >= w.minPct * r.n);
    }
  }
}

TEST_CASE("code128 zero false reads on negatives (quick set; 2000 in bench_decode1d neg)") {
  Pipeline pl;
  const int W = 1280, H = 720;
  std::vector<uint8_t> img(size_t(W) * H);
  int falseReads = 0;
  for (int i = 0; i < 200; ++i) {
    const int kind = i % 4;
    Quad q = renderNegative(kind, uint32_t(50000 + i), W, H, img.data(), W);
    ImageView v{img.data(), W, H, W};
    std::string got;
    if (pl.runE2E(v, nullptr, &got)) ++falseReads;
    if (kind >= 2) {
      Candidate c;
      c.quad = q;
      c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
      if (pl.runCandidate(v, c, nullptr, &got)) ++falseReads;
    }
  }
  CHECK(falseReads == 0);
}

// Soak false reads (status/I.md, clips 613 / 685): stop-less fake Code 128 (start + data + random last
// symbol, no stop) read through per-position stitching, with spurious stop anchors at a ~35% smaller unit.
TEST_CASE("code128 soak repro: no read without a stop pattern (stitch stop-anchor unit check)") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d/soak";
  const char* files[] = {"c613_seed20261127_f02.pgm", "c685_seed20261128_f00.pgm"};
  for (const char* fn : files) {
    Frame fr;
    REQUIRE(readPGM((dir + "/" + fn).c_str(), &fr));
    ImageView v = fr.view();
    INFO(fn);
    Pipeline pl;
    pl.minLocalizeWidth = 480;
    std::string got;
    detail::g_stitchStopCheck = 0;  // the old behaviour reproduces the false read
    detail::g_c128Notch = 0;        // notch pruning (agent W) also removes it
    CHECK(pl.runE2E(v, nullptr, &got));
    detail::g_stitchStopCheck = 1;
    detail::g_c128Notch = 0;
    got.clear();
    CHECK(!pl.runE2E(v, nullptr, &got));
    std::vector<uint8_t> mask;
    makeGlareMask(v, &mask);
    CHECK(!pl.runE2E(v, mask.data(), &got));
  }
}

// Cross-frame accumulation (agent W): a glare blob hides a different part of the code in alternating
// frames. No single frame reads (in-frame stitching misses the hidden symbols); the per-track votes do.
TEST_CASE("code128 cross-frame accumulator reads what no single frame can") {
  const char* txt = "W128-ACCUM-42";
  std::vector<uint8_t> codes;
  REQUIRE(encodeCode128(txt, int(std::strlen(txt)), false, &codes));
  const float pos[2] = {0.35f, 0.65f};
  std::vector<uint8_t> img[2], mask[2];
  Candidate cand[2];
  for (int k = 0; k < 2; ++k) {
    RenderParams p;
    p.modulePx = 3.f;
    p.angleDeg = 4.f;
    p.glare = true;
    p.glareFrac = 0.2f;
    p.barHeightPx = 30.f;
    p.glarePos = pos[k];
    p.seed = 77 + k;
    img[k].assign(size_t(p.W) * p.H, 0);
    RenderInfo ri;
    renderBars(codesToWidths(codes), p, img[k].data(), p.W, &ri);
    cand[k] = candidateFromRender(ri, p.modulePx);
    ImageView v{img[k].data(), p.W, p.H, p.W};
    makeGlareMask(v, &mask[k]);
  }
  Code128Options o;
  std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
  for (int k = 0; k < 2; ++k) {  // alone: nothing
    ImageView v{img[k].data(), 1280, 720, 1280};
    CHECK(decodeCode128(v, cand[k], o, mask[k].data(), scr.data(), scr.size()).status != Status::Ok);
  }
  Code128Accum acc;
  o.accum = &acc;
  int firstRead = -1;
  for (int f = 0; f < 8 && firstRead < 0; ++f) {
    o.accumFrame = uint32_t(f + 1);
    ImageView v{img[f & 1].data(), 1280, 720, 1280};
    Code128Info info;
    const DecodeResult r = decodeCode128(v, cand[f & 1], o, mask[f & 1].data(), scr.data(), scr.size(), &info);
    if (r.status == Status::Ok) {
      CHECK(std::string(r.text, size_t(r.textLen)) == txt);
      CHECK(info.acceptPath == 4);
      CHECK(r.confidence < 0.7f);  // weak: the live pipeline still asks for a 2nd frame
      firstRead = f;
    }
  }
  CHECK(firstRead >= 2);
  // the same frame id twice adds nothing
  Code128Accum a2;
  o.accum = &a2;
  for (int f = 0; f < 8; ++f) {
    o.accumFrame = 5;
    ImageView v{img[f & 1].data(), 1280, 720, 1280};
    CHECK(decodeCode128(v, cand[f & 1], o, mask[f & 1].data(), scr.data(), scr.size()).status != Status::Ok);
  }
}

// Real frames (iPhone, agent W). Steep angle: the bars are sheared against the code axis, so the scan
// direction along the bar normal drifts off the short bars; the localizer's axis fit turns it onto the
// axis (core/localize refineAxis) and the code reads.
TEST_CASE("real frame: sheared Code 128 at a steep angle (localizer axis fit)") {
  Frame fr;
  if (!readPGM((std::string(SE_TEST_DATA_DIR) + "/real/c128_hard_angle_crop.pgm").c_str(), &fr)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  ImageView v = fr.view();
  std::vector<uint8_t> scr(localizeLinearScratchBytes(v.w, v.h));
  int reads[2] = {0, 0};
  for (int axis = 0; axis < 2; ++axis) {
    detail::g_linearAxis = axis;
    Candidate c[8];
    const int n = localizeLinear(v, 1.f, 1.f, c, 8, scr.data(), scr.size());
    Pipeline pl;
    for (int i = 0; i < n; ++i) {
      std::string got;
      if (pl.runCandidate(v, c[i], nullptr, &got)) {
        CHECK(got == "LVQG42389");
        ++reads[axis];
      }
    }
  }
  detail::g_linearAxis = 1;
  CHECK(reads[0] == 0);
  CHECK(reads[1] >= 1);
}

// Glare polarity flip: metallic ink is brighter than the paper on the left of the code and textured
// ("notches" inside bars). Notch pruning gives the stop-anchored pass 6+ correct symbols (was 3).
TEST_CASE("real frame: glare-textured Code 128, notch pruning lengthens the anchored read") {
  Frame fr;
  if (!readPGM((std::string(SE_TEST_DATA_DIR) + "/real/c128_glare_flip_crop.pgm").c_str(), &fr)) {
    MESSAGE("private photo not in the repo: skipped");
    return;
  }
  ImageView v = fr.view();
  Candidate c;
  c.quad.p[0] = {48, 110}, c.quad.p[1] = {558, 82}, c.quad.p[2] = {558, 92}, c.quad.p[3] = {48, 120};
  c.angleRad = -0.055f;
  c.moduleEstimatePx = 4.1f;
  Code128Options o;
  std::vector<uint8_t> s(decodeCode128ScratchBytes(o));
  int anchored[2];
  for (int notch = 0; notch < 2; ++notch) {
    detail::g_c128Notch = notch;
    Code128Info info;
    const DecodeResult r = decodeCode128(v, c, o, nullptr, s.data(), s.size(), &info);
    CHECK(r.status != Status::Ok);  // one symbol in the washed-out transition is unreadable
    // correct symbols from the stop side: 81 25 24 19 18 20 39 49 54 44 (LVQG42389 read backwards)
    const uint8_t want[] = {81, 25, 24, 19, 18, 20, 39, 49, 54, 44};
    int k = 0;
    while (k < info.nBestStop && k < 10 && info.bestStop[k] == want[k]) ++k;
    anchored[notch] = k;
  }
  detail::g_c128Notch = 0;
  CHECK(anchored[0] <= 4);
  CHECK(anchored[1] >= 6);
}

// Soak seed 20261208 (2 of 100k frames): stop-less fake Code 128 whose stop side is one lone partial
// read; the stitch used it as the stop anchor. A stop anchor now needs >= 2 symbols on >= 2 scanlines.
TEST_CASE("code128 soak repro seed20261208: no read from a lone stop anchor") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d/soak";
  const char* files[] = {"c1101_seed20261208_f03.pgm", "c2549_seed20261208_f05.pgm"};
  for (const char* fn : files) {
    Frame fr;
    REQUIRE(readPGM((dir + "/" + fn).c_str(), &fr));
    ImageView v = fr.view();
    INFO(fn);
    Pipeline pl;
    pl.minLocalizeWidth = 480;
    std::string got;
    CHECK(!pl.runE2E(v, nullptr, &got));
  }
}

// Soak seed 20261208 clip 2549 (live, acceptPath 4): stop-less fake whose first symbols end in a valid
// checksum; one scanline per frame anchored a "stop" on the extra symbol + quiet zone and the cross-frame
// accumulator took N from it. Accumulator stop anchors now need the start unit and >= 2 scanlines.
TEST_CASE("code128 accumulator: no read from a stop-less pattern") {
  std::vector<uint8_t> codes;
  REQUIRE(encodeCode128("WM%Z@ZR8", 8, false, &codes));
  int reads[2] = {0, 0};
  for (int chk = 0; chk < 2; ++chk) {
    detail::g_stitchStopCheck = chk;
    for (int extra = 0; extra < 103; extra += 3) {
      std::vector<uint8_t> w = codesToWidths(codes);
      w.resize(w.size() - 7);  // drop the stop: one extra symbol instead
      std::vector<uint8_t> x = codesToWidths({uint8_t(extra)});
      w.insert(w.end(), x.begin(), x.begin() + 6);
      Code128Options o;
      std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
      Code128Accum acc;
      o.accum = &acc;
      for (int f = 0; f < 8; ++f) {
        RenderParams p;
        p.modulePx = 3.5f;
        p.angleDeg = 3.f;
        p.barHeightPx = 40.f;
        p.paper = 150.f, p.ink = 90.f;
        p.noiseSigma = 3.f;
        p.seed = uint32_t(100 + f + 13 * extra);
        std::vector<uint8_t> img(size_t(p.W) * p.H, 0);
        RenderInfo ri;
        renderBars(w, p, img.data(), p.W, &ri);
        const Candidate cand = candidateFromRender(ri, p.modulePx);
        o.accumFrame = uint32_t(f + 1);
        ImageView v{img.data(), p.W, p.H, p.W};
        if (decodeCode128(v, cand, o, nullptr, scr.data(), scr.size()).status == Status::Ok) {
          ++reads[chk];
          break;
        }
      }
    }
  }
  detail::g_stitchStopCheck = 1;
  MESSAGE("stop-less reads, old ", reads[0], " new ", reads[1]);
  CHECK(reads[0] > 0);  // the old checks reproduce it
  CHECK(reads[1] == 0);
}

// Soak seed 20261208 clip 2549 with the polarity-flip rectify path on (agent C's soak: wrong read, path 4):
// the accumulator took N from a checksum-failed structure seen on ONE scanline per frame (last symbol +
// quiet zone read as a stop). That N vote now needs >= 2 scanlines; before, frame 3 of these read
// "\xb8WM%Z@ZR". Candidate = the live pipeline's on this clip.
TEST_CASE("code128 accumulator, rectify on: no N vote from a one-line checksum-failed structure") {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d/soak";
  Candidate c;
  const float cx = 270.1f, cy = 140.8f, a = -0.363f, hu = 250.5f, hv = 78.f;
  const float dx = std::cos(a), dy = std::sin(a);
  const float us[4] = {-hu, hu, hu, -hu}, vs[4] = {-hv, -hv, hv, hv};
  for (int k = 0; k < 4; ++k) c.quad.p[k] = {cx + dx * us[k] - dy * vs[k], cy + dy * us[k] + dx * vs[k]};
  c.angleRad = a;
  c.moduleEstimatePx = 3.64f;
  Code128Options o;
  std::vector<uint8_t> s(decodeCode128ScratchBytes(o));
  Code128Accum acc;
  o.accum = &acc;
  detail::g_c128Rectify = 1;
  int reads = 0;
  const char* files[] = {"c2549_seed20261208_f03.pgm", "c2549_seed20261208_f18.pgm", "c2549_seed20261208_f20.pgm"};
  for (int f = 0; f < 3; ++f) {
    Frame fr;
    REQUIRE(readPGM((dir + "/" + files[f]).c_str(), &fr));
    o.accumFrame = uint32_t(f + 1);
    reads += decodeCode128(fr.view(), c, o, nullptr, s.data(), s.size()).status == Status::Ok;
  }
  detail::g_c128Rectify = 0;
  CHECK(reads == 0);
}

// Accumulator erasure (acceptPath 5): one position never decided across frames (glare polarity flip on
// real foil labels). The checksum solves it when the solved symbol was that position's best in >= 2
// frames. Bad-check variant: the solved symbol was never seen there -> no read.
TEST_CASE("code128 accumulator: one undecided position solved by the checksum") {
  const char* txt = "W128-ERASE-7";
  std::vector<uint8_t> good;
  REQUIRE(encodeCode128(txt, int(std::strlen(txt)), false, &good));
  const int p = 2;  // position (1-based after start) never decided
  for (int badCheck = 0; badCheck < 2; ++badCheck) {
    std::vector<uint8_t> base = good;
    if (badCheck) base.back() = uint8_t((base.back() + 7) % 103);
    Code128Options o;
    std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
    Code128Accum acc;
    o.accum = &acc;
    int path = -1;
    std::string got;
    for (int f = 0; f < 10 && path < 0; ++f) {
      std::vector<uint8_t> codes = base;
      // frames 0, 3, 6, 9 show the true symbol at p, the others a different junk symbol each
      if (f % 3 != 0) codes[p] = uint8_t((good[p] + 11 * f + 1) % 103);
      RenderParams rp;
      rp.modulePx = 3.f;
      rp.angleDeg = 4.f;
      rp.barHeightPx = 30.f;
      rp.glare = true;  // hides other symbols, alternating sides: no frame reads alone
      rp.glareFrac = 0.12f;
      rp.glarePos = (f & 1) ? 0.5f : 0.85f;
      rp.seed = uint32_t(300 + f);
      std::vector<uint8_t> img(size_t(rp.W) * rp.H, 0), mask;
      RenderInfo ri;
      renderBars(codesToWidths(codes), rp, img.data(), rp.W, &ri);
      const Candidate cand = candidateFromRender(ri, rp.modulePx);
      o.accumFrame = uint32_t(f + 1);
      ImageView v{img.data(), rp.W, rp.H, rp.W};
      makeGlareMask(v, &mask);
      Code128Info info;
      const DecodeResult r = decodeCode128(v, cand, o, mask.data(), scr.data(), scr.size(), &info);
      // a junk frame may itself verify only if the junk symbol happens to satisfy the checksum: skip
      if (r.status == Status::Ok && info.acceptPath >= 4) path = info.acceptPath, got.assign(r.text, size_t(r.textLen));
    }
    INFO("badCheck ", badCheck);
    if (badCheck) {
      CHECK(path < 0);
    } else {
      CHECK(path == 5);
      CHECK(got == txt);
    }
  }
}

// Glare polarity flip (agent C): glossy ink brighter than the paper on the start-side part of the code,
// and the localizer's candidate covering only the dark part. The folded profile (g_c128Rectify) reads it.
TEST_CASE("code128 glare polarity flip: light bars on part of the code (rectified profile)") {
  const char* txt = "LVQG42389";
  std::vector<uint8_t> codes;
  REQUIRE(encodeCode128(txt, int(std::strlen(txt)), false, &codes));
  RenderParams p;
  p.modulePx = 3.5f;
  p.paper = 180.f, p.ink = 45.f, p.background = 180.f;
  p.barHeightPx = 60.f;
  p.noiseSigma = 1.5f;
  std::vector<uint8_t> img(size_t(p.W) * p.H, 0);
  RenderInfo ri;
  renderBars(codesToWidths(codes), p, img.data(), p.W, &ri);
  float x0 = 1e9f, x1 = -1e9f;
  for (int k = 0; k < 4; ++k) x0 = std::min(x0, ri.quad.p[k].x), x1 = std::max(x1, ri.quad.p[k].x);
  const float flip = x0 + 0.4f * (x1 - x0);  // inside a symbol: some bars are half light, half dark
  for (int y = 0; y < p.H; ++y)
    for (int x = 0; x < int(flip); ++x) {
      uint8_t& v = img[size_t(y) * p.W + x];
      v = uint8_t(std::lround(180.f + (180.f - v) * (50.f / 135.f)));  // ink 45 -> 230, paper stays 180
    }
  Candidate c = candidateFromRender(ri, p.modulePx);
  const float cut = x0 + 0.4f * (x1 - x0);  // localizer saw the dark part only (~60% of the code)
  for (int k = 0; k < 4; ++k) c.quad.p[k].x = std::max(c.quad.p[k].x, cut);
  Code128Options o;
  std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
  ImageView v{img.data(), p.W, p.H, p.W};
  CHECK(decodeCode128(v, c, o, nullptr, scr.data(), scr.size()).status != Status::Ok);
  detail::g_c128Rectify = 1;
  Code128Info info;
  const DecodeResult r = decodeCode128(v, c, o, nullptr, scr.data(), scr.size(), &info);
  detail::g_c128Rectify = 0;
  REQUIRE(r.status == Status::Ok);
  CHECK(std::string(r.text, size_t(r.textLen)) == txt);
}

// Soak default seed clip 1295 frame 13 (mixed defocus1, live): the stitch read "\x10" (codes 103 80 80)
// from a texture: N = 2 (one data symbol) where the checksum is trivial (start A: check == data). The vote
// paths now need N >= 3. Fixture = the live pipeline's crop + candidate at that frame.
TEST_CASE("code128 soak repro default seed: no stitched read of a 1-data-symbol code") {
  Frame fr;
  REQUIRE(readPGM((std::string(SE_TEST_DATA_DIR) + "/decode1d/soak/c1295_seeddef_f13_crop.pgm").c_str(), &fr));
  Candidate c;
  c.quad.p[0] = {52.5f, 7.846f}, c.quad.p[1] = {227.5f, 7.846f}, c.quad.p[2] = {227.5f, 60.154f}, c.quad.p[3] = {52.5f, 60.154f};
  c.angleRad = 0.f;
  c.moduleEstimatePx = 2.9469f;
  Code128Options o;
  std::vector<uint8_t> s(decodeCode128ScratchBytes(o));
  Code128Info info;
  const DecodeResult r = decodeCode128(fr.view(), c, o, nullptr, s.data(), s.size(), &info);
  INFO("path ", info.acceptPath, " nCodes ", info.nCodes);
  CHECK(r.status != Status::Ok);
}

// Soak seed 20261208 at 1280x720, clip 341 frame 5 (fake-code128 with a bad checksum, defocus2 + glare,
// live level 0): path 1 (edge estimators agree) read "Z{u". Fixture = the frame cropped at (320, 200).
TEST_CASE("code128 soak repro 720p seed20261208: no edge-agree read of a bad-checksum fake") {
  Frame fr;
  REQUIRE(readPGM((std::string(SE_TEST_DATA_DIR) + "/decode1d/soak/c341_seed20261208_720p_f05_crop.pgm").c_str(), &fr));
  Candidate c;
  c.quad.p[0] = {72.107f, 195.207f}, c.quad.p[1] = {317.583f, 59.294f}, c.quad.p[2] = {491.961f, 374.242f}, c.quad.p[3] = {246.485f, 510.155f};
  c.angleRad = -0.50566f;
  c.moduleEstimatePx = 4.9371f;
  Code128Options o;
  o.noiseSigma = 8.495f;
  std::vector<uint8_t> s(decodeCode128ScratchBytes(o));
  Code128Info info;
  const DecodeResult r = decodeCode128(fr.view(), c, o, nullptr, s.data(), s.size(), &info);
  INFO("path ", info.acceptPath, " text ", std::string(r.text, size_t(r.textLen)));
  CHECK(r.status != Status::Ok);
}

// Soak seed 1, clip 1597 frame 16 (10 symbols, bad checksum, live level 0): the stitch counted the stop pattern as an
// 11th symbol and that code passed the checksum, although 4 scanlines saw the complete 10-symbol code fail it.
// Fixture = the frame cropped at (40, 0).
TEST_CASE("code128 soak repro seed1: no stitched read longer than the structure that failed its checksum") {
  Frame fr;
  REQUIRE(readPGM((std::string(SE_TEST_DATA_DIR) + "/decode1d/soak/c1597_seed1_f16_crop.pgm").c_str(), &fr));
  Candidate c;
  c.quad.p[0] = {27.f, 192.f}, c.quad.p[1] = {503.f, -20.f}, c.quad.p[2] = {522.f, 22.f}, c.quad.p[3] = {46.f, 234.f};
  c.angleRad = -0.419f;
  c.moduleEstimatePx = 3.84f;
  Code128Options o;
  o.noiseSigma = 4.8f;
  std::vector<uint8_t> s(decodeCode128ScratchBytes(o));
  Code128Info info;
  const DecodeResult r = decodeCode128(fr.view(), c, o, nullptr, s.data(), s.size(), &info);
  INFO("path ", info.acceptPath, " text ", std::string(r.text, size_t(r.textLen)));
  CHECK(r.status != Status::Ok);
}

// Worn, creased label: the bars lean left at one end and right at the other, and light scratches cross every thin
// scanline. Only the mean of the whole bar height along each bar's own lean (g_c128Wide) reads it.
TEST_CASE("code128 worn creased label: full-height lines along the leaning bars") {
  int nThin = 0, nWide = 0;
  for (const char* txt : {"40718293654", "12345678901", "98765432109", "55501234567"}) {
    std::vector<uint8_t> codes;
    REQUIRE(encodeCode128(txt, int(std::strlen(txt)), false, &codes));
    RenderParams p;
    p.modulePx = 3.f;
    p.barHeightPx = 110.f;
    p.noiseSigma = 2.f;
    std::vector<uint8_t> flat(size_t(p.W) * p.H);
    RenderInfo ri;
    renderBars(codesToWidths(codes), p, flat.data(), p.W, &ri);
    float cx = 0, cy = 0;
    for (const PointF& q : ri.quad.p) cx += 0.25f * q.x, cy += 0.25f * q.y;
    for (uint32_t seed = 1; seed <= 8; ++seed) {
      Rng r(seed);
      std::vector<uint8_t> img(flat.size());
      for (int y = 0; y < p.H; ++y)
        for (int x = 0; x < p.W; ++x) {
          const float lean = 0.12f * (float(x) - cx) / (0.5f * ri.lengthPx);
          const int sx = std::clamp(int(std::lround(float(x) - lean * (float(y) - cy))), 0, p.W - 1);
          img[size_t(y) * p.W + x] = flat[size_t(y) * p.W + sx];
        }
      for (int k = 0; k < 90; ++k) {
        const float x0 = cx + r.uni(-0.5f, 0.5f) * ri.lengthPx, y0 = cy + r.uni(-55, 55), a = r.uni(-0.9f, 0.9f), l = r.uni(20, 60);
        for (float t = 0; t < l; t += 0.5f)
          for (int w = 0; w < 3; ++w) {
            const int x = int(x0 + t * std::cos(a)), y = int(y0 + t * std::sin(a)) + w;
            if (x >= 0 && y >= 0 && x < p.W && y < p.H) img[size_t(y) * p.W + x] = 185;
          }
      }
      const Candidate c = candidateFromRender(ri, p.modulePx);
      Code128Options o;
      std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
      const ImageView v{img.data(), p.W, p.H, p.W};
      for (int wide = 0; wide < 2; ++wide) {
        detail::g_c128Wide = wide;
        const DecodeResult d = decodeCode128(v, c, o, nullptr, scr.data(), scr.size());
        if (d.status != Status::Ok) continue;
        CHECK(std::string(d.text, size_t(d.textLen)) == txt);
        ++(wide ? nWide : nThin);
      }
    }
  }
  detail::g_c128Wide = 1;
  CAPTURE(nThin);
  CAPTURE(nWide);
  CHECK(nWide >= 22);  // of 32 (26 when written)
  CHECK(nThin <= 6);   // the scene needs the wide lines (2 when written)
}
