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
  REQUIRE(readPGM((std::string(SE_TEST_DATA_DIR) + "/real/c128_hard_angle_crop.pgm").c_str(), &fr));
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
  REQUIRE(readPGM((std::string(SE_TEST_DATA_DIR) + "/real/c128_glare_flip_crop.pgm").c_str(), &fr));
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
