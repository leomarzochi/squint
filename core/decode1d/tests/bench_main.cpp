// bench_decode1d: read-rate tables vs zxing, false reads on negatives, timings, synth-quick driver,
// and fixture writer.
//   bench_decode1d rates [n] [zx=1] [cond-substring]
//   bench_decode1d neg [n]
//   bench_decode1d timing
//   bench_decode1d synth [dir]
//   bench_decode1d fixtures
//   bench_decode1d l1fixtures    writes core/tests/data/decode1d/l1chunk
//   bench_decode1d l1chunk [n]   level-1 chunked vs one call: equality + per-chunk cost
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <string>
#include <vector>

#include "decode1d/tests/harness.h"

using namespace se;
using namespace se::testh;
using namespace se::testgen;

static int cmdRates(int n, bool zx, const char* filter, int level) {
  Pipeline pl;
  pl.opt.level = 0;
  pl.cascadeMax = level;
  if (getenv("TL")) pl.opt.templateLines = atoi(getenv("TL"));
  if (getenv("NLINES")) pl.opt.numScanlines = atoi(getenv("NLINES"));
  std::printf("| condition | n | GT-cand | e2e (loc+dec) | zxing | wrong | loc ms | dec ms |\n");
  std::printf("|---|---|---|---|---|---|---|---|\n");
  int idx = 0;
  for (const auto& c : conditions()) {
    ++idx;
    if (filter && !std::strstr(c.name, filter)) continue;
    RateRow r = runCondition(c, n, 1000u * idx, pl, zx);
    std::printf("| %s%s | %d | %.0f%% | %.0f%% | %s | %d | %.2f | %.2f |\n", r.name.c_str(), r.hard ? " *" : "", r.n,
                100.0 * r.okGT / r.n, 100.0 * r.okE2E / r.n,
                zx ? (std::to_string(int(std::lround(100.0 * r.okZX / r.n))) + "%").c_str() : "-", r.wrong,
                r.msLoc, r.msDec);
    std::fflush(stdout);
  }
  return 0;
}

static int cmdNeg(int n, int level) {
  Pipeline pl;
  pl.opt.level = 0;
  pl.cascadeMax = level;
  const int W = 1280, H = 720;
  std::vector<uint8_t> img(size_t(W) * H);
  int falseE2E[4] = {}, falseGT[4] = {}, falseZX[4] = {}, cnt[4] = {};
  long cands = 0;
  for (int i = 0; i < n; ++i) {
    const int kind = i % 4;
    Quad q = renderNegative(kind, uint32_t(i + 1), W, H, img.data(), W);
    ImageView v{img.data(), W, H, W};
    std::string got;
    ++cnt[kind];
    if (pl.runE2E(v, nullptr, &got)) {
      ++falseE2E[kind];
      std::printf("FALSE e2e kind=%d seed=%d text=%s\n", kind, i + 1, got.c_str());
    }
    cands += pl.lastCandidates;
    if (kind >= 2) {
      Candidate c;
      c.quad = q;
      const float ddx = q.p[1].x - q.p[0].x, ddy = q.p[1].y - q.p[0].y;
      c.angleRad = std::atan2(ddy, ddx);
      c.moduleEstimatePx = 0;
      if (pl.runCandidate(v, c, nullptr, &got)) {
        ++falseGT[kind];
        std::printf("FALSE forced kind=%d seed=%d text=%s\n", kind, i + 1, got.c_str());
      }
    }
    if (zxingRead(v, &got)) ++falseZX[kind];
  }
  const char* names[4] = {"noise/blobs", "text-like strokes", "random bar patterns", "gratings"};
  std::printf("| negatives | n | false e2e | false forced-candidate | zxing false |\n|---|---|---|---|---|\n");
  for (int k = 0; k < 4; ++k)
    std::printf("| %s | %d | %d | %s | %d |\n", names[k], cnt[k], falseE2E[k],
                k >= 2 ? std::to_string(falseGT[k]).c_str() : "-", falseZX[k]);
  std::printf("candidates/frame: %.2f\n", double(cands) / n);
  return 0;
}

static int cmdTiming() {
  std::printf("scratch: localize 640x360 %zu B, 320x180 %zu B; decodeCode128 (defaults) %zu B\n",
              localizeLinearScratchBytes(640, 360), localizeLinearScratchBytes(320, 180),
              decodeCode128ScratchBytes(Code128Options{}));
  Rng r(5);
  const int W = 1280, H = 720;
  std::vector<uint8_t> img(size_t(W) * H);
  RenderParams p;
  p.modulePx = 2.f;
  p.angleDeg = 7.f;
  auto txt = randomText(77, 12, 12);
  std::vector<uint8_t> codes;
  encodeCode128(txt.data(), int(txt.size()), false, &codes);
  RenderInfo ri;
  renderBars(codesToWidths(codes), p, img.data(), W, &ri);
  ImageView full{img.data(), W, H, W};
  Frame s640, s320;
  downsample2x(full, &s640);
  ImageView v640 = s640.view();
  downsample2x(v640, &s320);
  ImageView v320 = s320.view();
  for (ImageView* v : {&v320, &v640}) {
    std::vector<uint8_t> scr(localizeLinearScratchBytes(v->w, v->h));
    Candidate c[8];
    const float sg = estimateNoise(*v);
    int nc = 0;
    for (int i = 0; i < 20; ++i) nc = localizeLinear(*v, 1280.f / v->w, sg, c, 8, scr.data(), scr.size());
    const int iters = 200;
    const double t0 = nowMs();
    for (int i = 0; i < iters; ++i) nc = localizeLinear(*v, 1280.f / v->w, sg, c, 8, scr.data(), scr.size());
    std::printf("localizeLinear %dx%d: %.3f ms (cands %d)\n", v->w, v->h, (nowMs() - t0) / iters, nc);
  }
  // decode per candidate, level 0 and 1, clean and blurred, plus a negative candidate
  for (int cond = 0; cond < 3; ++cond) {
    RenderParams q = p;
    if (cond == 1) q.modulePx = 3.f, q.defocusSigma = 2.f;
    if (cond == 2) q.glare = true;
    renderBars(codesToWidths(codes), q, img.data(), W, &ri);
    std::vector<uint8_t> mask;
    if (q.glare) makeGlareMask(full, &mask);
    for (int level = 0; level <= 1; ++level) {
      Pipeline pl;
      pl.opt.level = level;
      pl.cascadeMax = level;
      Candidate c = candidateFromRender(ri, q.modulePx);
      std::string got;
      bool ok = false;
      Code128Info inf;
      if (getenv("TDBG") && cond == atoi(getenv("TDBG")) && level == 0) {
        detail::g_code128Debug = 1;
        pl.runCandidate(full, c, q.glare ? mask.data() : nullptr, &got, &inf);
        detail::g_code128Debug = 0;
      }
      for (int i = 0; i < 5; ++i) ok = pl.runCandidate(full, c, q.glare ? mask.data() : nullptr, &got, &inf);
      const int iters = 100;
      const double t0 = nowMs();
      for (int i = 0; i < iters; ++i) pl.runCandidate(full, c, q.glare ? mask.data() : nullptr, &got);
      const char* nm[3] = {"clean m=2", "defocus s=2 m=3", "glare m=2"};
      std::printf("decodeCode128 %s level %d: %.3f ms (ok=%d, lines %d)\n", nm[cond], level, (nowMs() - t0) / iters, ok,
                  inf.linesTried);
    }
  }
  {
    Quad q = renderNegative(2, 3, W, H, img.data(), W);
    Candidate c;
    c.quad = q;
    c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
    Pipeline pl;
    std::string got;
    const int iters = 100;
    const double t0 = nowMs();
    for (int i = 0; i < iters; ++i) pl.runCandidate(full, c, nullptr, &got);
    std::printf("decodeCode128 negative candidate, cascade levels 0+1: %.3f ms\n", (nowMs() - t0) / iters);
  }
  return 0;
}

static int cmdLocDiag(const char* cname, int n) {
  int idx = 0;
  for (const auto& c : conditions()) {
    ++idx;
    if (std::strcmp(c.name, cname)) continue;
    Pipeline pl;
    pl.opt.level = 1;
    std::vector<uint8_t> img(1280 * 720);
    for (int i = 0; i < n; ++i) {
      const uint32_t seed = 1000u * idx + uint32_t(i) * 7919u;
      Rng r(seed);
      RenderParams p;
      p.seed = seed;
      c.apply(p, r);
      const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
      std::vector<uint8_t> codes;
      encodeCode128(txt.data(), int(txt.size()), false, &codes);
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
      ImageView v{img.data(), 1280, 720, 1280};
      Frame s;
      downsample2x(v, &s);
      ImageView sv = s.view();
      std::vector<uint8_t> scr(localizeLinearScratchBytes(sv.w, sv.h));
      Candidate cs[4];
      const int nc = localizeLinear(sv, 2.f, estimateNoise(sv), cs, 4, scr.data(), scr.size());
      std::string got;
      if (getenv("DBGI") && atoi(getenv("DBGI")) == i) detail::g_code128Debug = 1;
      const bool ok = pl.runE2E(v, nullptr, &got);
      detail::g_code128Debug = 0;
      std::printf("i=%d ok=%d GT ang=%.2f len=%.0f h=%.0f c=(%.0f,%.0f) | n=%d", i, ok, ri.angleRad * 57.3f, ri.lengthPx,
                  ri.heightPx, 0.25f * (ri.quad.p[0].x + ri.quad.p[1].x + ri.quad.p[2].x + ri.quad.p[3].x),
                  0.25f * (ri.quad.p[0].y + ri.quad.p[1].y + ri.quad.p[2].y + ri.quad.p[3].y), nc);
      for (int k = 0; k < nc && k < 2; ++k) {
        const Quad& q = cs[k].quad;
        std::printf(" [ang=%.2f len=%.0f h=%.0f c=(%.0f,%.0f) m=%.2f s=%.2f]", cs[k].angleRad * 57.3f,
                    std::hypot(q.p[1].x - q.p[0].x, q.p[1].y - q.p[0].y), std::hypot(q.p[3].x - q.p[0].x, q.p[3].y - q.p[0].y),
                    0.25f * (q.p[0].x + q.p[1].x + q.p[2].x + q.p[3].x), 0.25f * (q.p[0].y + q.p[1].y + q.p[2].y + q.p[3].y),
                    cs[k].moduleEstimatePx, cs[k].score);
      }
      std::printf("\n");
    }
  }
  return 0;
}

// Writes the fixed unit-test fixtures (small 480x240 frames) and their manifests.
static int cmdFixtures() {
  struct F {
    const char* dir;
    const char* name;
    const char* text;  // "" = negative
    float m, ang, defocus, motion, noise, paper, ink;
    bool glare;
  };
  const F fx[] = {
      {"decode1d", "clean_m2", "FIXTURE-01", 2.f, 2.f, 0, 0, 1.5f, 205, 35, false},
      {"decode1d", "defocus2_m3", "BLUR-123", 3.f, -3.f, 2.f, 0, 1.5f, 205, 35, false},
      {"decode1d", "motion6_m3", "MOTION6", 3.f, 1.f, 0, 6.f, 1.5f, 205, 35, false},
      {"decode1d", "glare_m2", "GLARE-42", 2.f, 0.f, 0, 0, 1.5f, 205, 35, true},
      {"decode1d", "angle30_m2", "ANGLE30x", 2.f, 30.f, 0, 0, 1.5f, 205, 35, false},
      {"decode1d", "dark_noise_m25", "DARK-77", 2.5f, 4.f, 0, 0, 5.f, 45, 20, false},
      {"decode1d", "small_m12", "TINY12345", 1.2f, -2.f, 0, 0, 1.5f, 205, 35, false},
      {"decode1d", "lowcontrast10_m2", "LOWC-10", 2.f, 3.f, 0, 0, 2.f, 152.75f, 127.25f, false},
      {"decode1d", "upside_down_m2", "FLIP-180", 2.f, 180.f, 0, 0, 1.5f, 205, 35, false},
      {"localize", "loc_a0_m2", "LOCALIZE-0", 2.f, 0.f, 0, 0, 1.5f, 205, 35, false},
      {"localize", "loc_a60_m25", "LOC-60", 2.5f, 60.f, 0, 0, 1.5f, 205, 35, false},
  };
  const int W = 480, H = 240;
  std::vector<uint8_t> img(size_t(W) * H);
  for (const char* dir : {"decode1d", "localize"}) {
    std::string mpath = std::string(SE_TEST_DATA_DIR) + "/" + dir + "/manifest.txt";
    FILE* man = std::fopen(mpath.c_str(), "w");
    std::fprintf(man, "# file text angleRad modulePx quad(8 floats, full-res: p0..p3)\n");
    for (const F& f : fx) {
      if (std::strcmp(f.dir, dir)) continue;
      RenderParams p;
      p.W = W, p.H = H, p.cx = W / 2.f, p.cy = H / 2.f;
      p.modulePx = f.m, p.angleDeg = f.ang, p.defocusSigma = f.defocus, p.motionLen = f.motion;
      p.noiseSigma = f.noise, p.paper = f.paper, p.ink = f.ink, p.background = f.ink < 30 ? 25.f : 110.f;
      p.glare = f.glare, p.glareV = 0.1f;
      p.barHeightPx = 50.f;
      p.seed = 4242;
      std::vector<uint8_t> codes;
      encodeCode128(f.text, int(std::strlen(f.text)), false, &codes);
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), W, &ri);
      std::string path = std::string(SE_TEST_DATA_DIR) + "/" + dir + "/" + f.name + ".pgm";
      writePGM(path.c_str(), img.data(), W, H, W);
      std::fprintf(man, "%s.pgm %s %.5f %.2f", f.name, f.text, ri.angleRad, f.m);
      for (int k = 0; k < 4; ++k) std::fprintf(man, " %.2f %.2f", ri.quad.p[k].x, ri.quad.p[k].y);
      std::fprintf(man, "\n");
    }
    if (!std::strcmp(dir, "decode1d")) {
      Quad q = renderNegative(2, 99, W, H, img.data(), W);
      writePGM((std::string(SE_TEST_DATA_DIR) + "/decode1d/negative_bars.pgm").c_str(), img.data(), W, H, W);
      std::fprintf(man, "negative_bars.pgm - %.5f 0", std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x));
      for (int k = 0; k < 4; ++k) std::fprintf(man, " %.2f %.2f", q.p[k].x, q.p[k].y);
      std::fprintf(man, "\n");
    }
    std::fclose(man);
  }
  return 0;
}

// Agent C's synthetic bench set (converted by synth_to_pgm.py): per-bucket rates vs zxing.
static std::string normText(std::string s) {
  if (s.rfind("]C1", 0) == 0) s = s.substr(3);
  std::string o;
  for (char ch : s)
    if (ch != 29) o.push_back(ch);
  return o;
}

static int cmdSynth(const char* listPath) {
  FILE* f = std::fopen(listPath, "r");
  if (!f) return 1;
  struct Row {
    int n = 0, gt = 0, e2e = 0, zx = 0, wrong = 0, falseE2E = 0, falseZX = 0;
  };
  std::vector<std::pair<std::string, Row>> rows;
  auto rowFor = [&](const std::string& b) -> Row& {
    for (auto& r : rows)
      if (r.first == b) return r.second;
    rows.push_back({b, Row{}});
    return rows.back().second;
  };
  Pipeline pl;
  if (getenv("LOCW")) pl.minLocalizeWidth = atoi(getenv("LOCW"));
  if (getenv("STOPCHK")) detail::g_stitchStopCheck = atoi(getenv("STOPCHK"));
  char line[2048];
  while (std::fgets(line, sizeof line, f)) {
    char bucket[128], path[1024], hex[512];
    int gs1;
    float mod, ang, q[8];
    if (std::sscanf(line, "%127s %1023s %511s %d %f %f %f %f %f %f %f %f %f %f", bucket, path, hex, &gs1, &mod, &ang,
                    &q[0], &q[1], &q[2], &q[3], &q[4], &q[5], &q[6], &q[7]) != 14)
      continue;
    Frame fr;
    if (!readPGM(path, &fr)) continue;
    ImageView v = fr.view();
    std::vector<uint8_t> mask;
    makeGlareMask(v, &mask);
    Row& r = rowFor(bucket);
    ++r.n;
    std::string got, gotZ;
    const bool neg = !std::strcmp(hex, "-");
    if (neg) {
      if (pl.runE2E(v, mask.data(), &got)) ++r.falseE2E;
      if (zxingRead(v, &gotZ)) ++r.falseZX;
      continue;
    }
    std::string want;
    for (size_t i = 0; i + 1 < std::strlen(hex); i += 2) {
      unsigned c;
      std::sscanf(hex + i, "%2x", &c);
      want.push_back(char(c));
    }
    want = normText(want);
    Candidate c;
    for (int k = 0; k < 4; ++k) c.quad.p[k] = {q[2 * k], q[2 * k + 1]};
    c.angleRad = ang;
    c.moduleEstimatePx = mod;
    c.kind = CandidateKind::Linear1D;
    const bool logImg = getenv("SYNTHLOG") != nullptr;
    if (pl.runCandidate(v, c, mask.data(), &got)) {
      if (normText(got) == want) ++r.gt, logImg && std::printf("IMG GT %s\n", path);
      else ++r.wrong, std::printf("WRONG GT %s %s\n", bucket, path);
    }
    if (pl.runE2E(v, mask.data(), &got)) {
      if (normText(got) == want) ++r.e2e, logImg && std::printf("IMG E2E %s\n", path);
      else ++r.wrong, std::printf("WRONG E2E %s %s\n", bucket, path);
    }
    if (!getenv("NOZX") && zxingRead(v, &gotZ) && normText(gotZ) == want) ++r.zx;
  }
  std::fclose(f);
  std::printf("| bucket | n | GT-cand | e2e (loc+dec) | zxing | wrong |\n|---|---|---|---|---|---|\n");
  Row tot;
  for (auto& [b, r] : rows) {
    if (b == "negatives") {
      std::printf("| negatives | %d | false e2e: %d | | false zxing: %d | |\n", r.n, r.falseE2E, r.falseZX);
      continue;
    }
    std::printf("| %s | %d | %.0f%% | %.0f%% | %.0f%% | %d |\n", b.c_str(), r.n, 100.0 * r.gt / r.n, 100.0 * r.e2e / r.n,
                100.0 * r.zx / r.n, r.wrong);
    tot.n += r.n, tot.gt += r.gt, tot.e2e += r.e2e, tot.zx += r.zx, tot.wrong += r.wrong;
  }
  std::printf("| **all Code128** | %d | %.1f%% | %.1f%% | %.1f%% | %d |\n", tot.n, 100.0 * tot.gt / tot.n,
              100.0 * tot.e2e / tot.n, 100.0 * tot.zx / tot.n, tot.wrong);
  return 0;
}

// Level-1 chunking (Code128Resume): for every GT candidate (and bar-pattern negatives) that level 0
// misses, level 1 in one call vs one model-based scanline per call (timeUp fires after each line).
// Prints mismatches (must be 0), the one-call cost and the per-chunk cost distribution.
static int cmdL1Chunk(int N) {
  struct Gate { int polls = 0, allow = 1; double tLast = 0; };
  auto hook = [](void* p) {
    Gate* g = static_cast<Gate*>(p);
    return g->polls++ >= g->allow;
  };
  int cases = 0, mismatch = 0, readsOne = 0, readsChunk = 0, suspends = 0;
  std::vector<double> oneMs, chunkMs, edgeMs;
  auto run = [&](const ImageView& v, const Candidate& c, const uint8_t* mask) {
    Code128Options o;
    std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
    o.level = 0;
    DecodeResult r0 = decodeCode128(v, c, o, mask, scr.data(), scr.size());
    if (r0.status == Status::Ok) return;
    ++cases;
    o.level = 1;
    double t0 = nowMs();
    DecodeResult a = decodeCode128(v, c, o, mask, scr.data(), scr.size());
    oneMs.push_back(nowMs() - t0);
    {  // edge line only (timeUp before the first model-based line)
      Code128Options oe = o;
      oe.timeUp = [](void*) { return true; };
      t0 = nowMs();
      decodeCode128(v, c, oe, mask, scr.data(), scr.size());
      edgeMs.push_back(nowMs() - t0);
    }
    DecodeResult b;
    for (int allow : {1, 2, 5}) {
      Code128Resume rs;
      Gate g;
      g.allow = allow;
      Code128Options oc = o;
      oc.timeUp = hook;
      oc.timeUpCtx = &g;
      oc.resume = &rs;
      for (int call = 0; call < 5000; ++call) {
        g.polls = 0;
        Code128Info inf;
        t0 = nowMs();
        b = decodeCode128(v, c, oc, mask, scr.data(), scr.size(), &inf);
        if (allow == 1) chunkMs.push_back(nowMs() - t0);
        if (b.status != Status::OutOfBudget || !inf.suspended) break;
        ++suspends;
      }
      const bool same = a.status == b.status && (a.status != Status::Ok ||
                        (a.textLen == b.textLen && !std::memcmp(a.text, b.text, size_t(a.textLen)) &&
                         a.confidence == b.confidence));
      if (!same) {
        ++mismatch;
        std::printf("mismatch (allow %d): one %d '%.*s' chunked %d '%.*s'\n", allow, int(a.status), a.textLen, a.text,
                    int(b.status), b.textLen, b.text);
      }
    }
    readsOne += a.status == Status::Ok;
    readsChunk += b.status == Status::Ok;
  };
  int idx = 0;
  for (const auto& c : conditions()) {
    ++idx;
    for (int i = 0; i < N; ++i) {
      const uint32_t seed = 1000u * idx + uint32_t(i) * 7919u;
      Rng r(seed);
      RenderParams p;
      p.seed = seed;
      c.apply(p, r);
      const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
      std::vector<uint8_t> codes;
      encodeCode128(txt.data(), int(txt.size()), false, &codes);
      std::vector<uint8_t> img(1280 * 720), mask;
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
      ImageView v{img.data(), 1280, 720, 1280};
      if (p.glare) makeGlareMask(v, &mask);
      run(v, candidateFromRender(ri, p.modulePx), p.glare ? mask.data() : nullptr);
    }
  }
  std::vector<uint8_t> img(1280 * 720);
  for (int i = 0; i < 100; ++i) {
    const Quad q = renderNegative(2 + (i & 1), 77 + i, 1280, 720, img.data(), 1280);
    Candidate c;
    c.quad = q;
    c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
    ImageView v{img.data(), 1280, 720, 1280};
    run(v, c, nullptr);
  }
  auto pct = [](std::vector<double> v, double q) {
    if (v.empty()) return 0.0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, size_t(q * double(v.size())))];
  };
  double sumOne = 0, sumChunk = 0;
  for (double d : oneMs) sumOne += d;
  for (double d : chunkMs) sumChunk += d;
  std::printf("level-0 misses %d: reads one-call %d chunked %d, mismatches %d, suspends %d\n", cases, readsOne, readsChunk,
              mismatch, suspends);
  std::printf("one call ms: med %.2f p90 %.2f max %.2f total %.0f\n", pct(oneMs, 0.5), pct(oneMs, 0.9), pct(oneMs, 1.0), sumOne);
  std::printf("edge line ms: med %.2f p90 %.2f max %.2f\n", pct(edgeMs, 0.5), pct(edgeMs, 0.9), pct(edgeMs, 1.0));
  std::printf("chunk ms:    med %.2f p90 %.2f max %.2f total %.0f (%zu calls)\n", pct(chunkMs, 0.5), pct(chunkMs, 0.9),
              pct(chunkMs, 1.0), sumChunk, chunkMs.size());
  return mismatch == 0 ? 0 : 1;
}

// Writes the level-1 chunking fixtures (core/tests/data/decode1d/l1chunk): 640x200 renders that level
// 0 misses (heavy defocus / motion / negative bars) + manifest (text, angle, module, quad).
static int cmdL1Fixtures() {
  const std::string dir = std::string(SE_TEST_DATA_DIR) + "/decode1d/l1chunk";
  FILE* man = std::fopen((dir + "/manifest.txt").c_str(), "w");
  if (!man) return 1;
  std::fprintf(man, "# file text angle module q0x q0y q1x q1y q2x q2y q3x q3y  (text '-' = must not read)\n");
  struct Spec { const char* name; float defocus, motion, module, angle; bool wantRead; };
  const Spec specs[] = {{"defocus", 3.2f, 0.f, 3.f, 4.f, true}, {"motion", 0.f, 9.f, 3.f, -3.f, true},
                        {"defocus_long", 2.2f, 0.f, 2.f, 1.f, true}, {"defocus_fail", 5.5f, 0.f, 2.f, 0.f, false}};
  for (const Spec& sp : specs) {
    bool done = false;
    for (uint32_t seed = 1; seed < 200 && !done; ++seed) {
      const auto txt = randomText(seed * 31u, sp.module >= 3.f ? 8 : 14, sp.module >= 3.f ? 10 : 16);
      if (std::find(txt.begin(), txt.end(), ' ') != txt.end()) continue;  // manifest is space-separated
      std::vector<uint8_t> codes;
      encodeCode128(txt.data(), int(txt.size()), false, &codes);
      RenderParams p;
      p.W = 640, p.H = 200, p.cx = 320, p.cy = 100;
      p.modulePx = sp.module, p.angleDeg = sp.angle, p.defocusSigma = sp.defocus, p.motionLen = sp.motion;
      p.noiseSigma = 2.f, p.seed = seed;
      std::vector<uint8_t> img(640 * 200);
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), 640, &ri);
      ImageView v{img.data(), 640, 200, 640};
      Candidate c = candidateFromRender(ri, p.modulePx);
      Code128Options o;
      std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
      if (decodeCode128(v, c, o, nullptr, scr.data(), scr.size()).status == Status::Ok) continue;
      o.level = 1;
      Code128Info inf;
      const DecodeResult r = decodeCode128(v, c, o, nullptr, scr.data(), scr.size(), &inf);
      const bool read = r.status == Status::Ok && std::string(r.text, size_t(r.textLen)) == std::string(txt.begin(), txt.end());
      if (read != sp.wantRead || (read && inf.acceptPath != 3)) continue;
      const std::string file = std::string("l1_") + sp.name + ".pgm";
      writePGM((dir + "/" + file).c_str(), img.data(), 640, 200, 640);
      std::fprintf(man, "%s %s %.5f %.3f", file.c_str(), sp.wantRead ? std::string(txt.begin(), txt.end()).c_str() : "-",
                   c.angleRad, c.moduleEstimatePx);
      for (int k = 0; k < 4; ++k) std::fprintf(man, " %.2f %.2f", c.quad.p[k].x, c.quad.p[k].y);
      std::fprintf(man, "\n");
      std::printf("%s: seed %u text %s\n", file.c_str(), seed, std::string(txt.begin(), txt.end()).c_str());
      done = true;
    }
    if (!done) std::printf("%s: no seed found\n", sp.name);
  }
  std::fclose(man);
  return 0;
}

int main(int argc, char** argv) {
  const char* cmd = argc > 1 ? argv[1] : "rates";
  if (getenv("NOTCH")) detail::g_c128Notch = atoi(getenv("NOTCH"));
  if (getenv("AXIS")) detail::g_linearAxis = atoi(getenv("AXIS"));
  if (getenv("STOPCHECK")) detail::g_stitchStopCheck = atoi(getenv("STOPCHECK"));
  if (getenv("RECT")) detail::g_c128Rectify = atoi(getenv("RECT"));
  if (!std::strcmp(cmd, "rates"))
    return cmdRates(argc > 2 ? std::atoi(argv[2]) : 100, argc > 3 ? std::atoi(argv[3]) != 0 : true,
                    argc > 4 ? argv[4] : nullptr, argc > 5 ? std::atoi(argv[5]) : 1);
  if (!std::strcmp(cmd, "neg")) return cmdNeg(argc > 2 ? std::atoi(argv[2]) : 2000, argc > 3 ? std::atoi(argv[3]) : 1);
  if (!std::strcmp(cmd, "negq")) {  // negq [n] [seed0]: the unit test's negative set, prints false reads
    Pipeline pl;
    const int W = 1280, H = 720;
    std::vector<uint8_t> img(size_t(W) * H);
    const int N = argc > 2 ? atoi(argv[2]) : 200;
    const uint32_t s0 = argc > 3 ? uint32_t(atoi(argv[3])) : 50000u;
    int fr = 0;
    for (int i = 0; i < N; ++i) {
      const int kind = i % 4;
      Quad q = renderNegative(kind, s0 + uint32_t(i), W, H, img.data(), W);
      ImageView v{img.data(), W, H, W};
      std::string got;
      Code128Info inf;
      if (pl.runE2E(v, nullptr, &got, &inf)) ++fr, std::printf("FALSE e2e i=%d kind=%d got=%s path=%d\n", i, kind, got.c_str(), inf.acceptPath);
      if (kind >= 2) {
        Candidate c;
        c.quad = q;
        c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
        if (pl.runCandidate(v, c, nullptr, &got, &inf)) ++fr, std::printf("FALSE cand i=%d kind=%d got=%s path=%d\n", i, kind, got.c_str(), inf.acceptPath);
      }
    }
    std::printf("false %d\n", fr);
    return 0;
  }
  if (!std::strcmp(cmd, "timing")) return cmdTiming();
  if (!std::strcmp(cmd, "l1fixtures")) return cmdL1Fixtures();
  if (!std::strcmp(cmd, "l1chunk")) return cmdL1Chunk(argc > 2 ? std::atoi(argv[2]) : 10);
  if (!std::strcmp(cmd, "fixtures")) return cmdFixtures();
  if (!std::strcmp(cmd, "synth")) return cmdSynth(argv[2]);
  if (!std::strcmp(cmd, "locfile")) {  // locfile <pgm> [energyK] [minCoh]: localizer diagnostics
    Frame fr;
    if (!readPGM(argv[2], &fr)) return 1;
    Frame s;
    downsample2x(fr.view(), &s);
    const bool fullRes = getenv("FULL") != nullptr;
    ImageView sv = fullRes ? fr.view() : s.view();
    detail::g_linearDebug = getenv("LDBG") ? atoi(getenv("LDBG")) : 0;
    LinearLocalizerParams lp;
    if (argc > 3) lp.energyNoiseK = float(atof(argv[3]));
    if (argc > 4) lp.minCoherence = float(atof(argv[4]));
    std::vector<uint8_t> scr(localizeLinearScratchBytes(sv.w, sv.h));
    Candidate c[8];
    const float sg = getenv("NOISE") ? float(atof(getenv("NOISE"))) : estimateNoise(sv);
    const int n = localizeLinear(sv, fullRes ? 1.f : 2.f, sg, c, 8, scr.data(), scr.size(), &lp);
    std::printf("noise %.2f cands %d\n", sg, n);
    for (int i = 0; i < n; ++i)
      std::printf("  ang %.1f len %.0f m %.2f s %.2f c=(%.0f,%.0f)\n", c[i].angleRad * 57.3f,
                  std::hypot(c[i].quad.p[1].x - c[i].quad.p[0].x, c[i].quad.p[1].y - c[i].quad.p[0].y),
                  c[i].moduleEstimatePx, c[i].score, 0.5f * (c[i].quad.p[0].x + c[i].quad.p[2].x),
                  0.5f * (c[i].quad.p[0].y + c[i].quad.p[2].y));
    return 0;
  }
  if (!std::strcmp(cmd, "l1worth")) {  // l1worth [n]: estimateLevel1Worth vs level-1 outcome (GT candidates)
    const int N = argc > 2 ? std::atoi(argv[2]) : 30;
    int hist[2][5] = {};  // [level-1 read?][worth bucket 0-0.2,..]
    double msSkip = 0, msAll = 0;
    int lostByGate = 0;
    auto run = [&](const ImageView& v, const Candidate& c, const uint8_t* mask, const std::string* truth) {
      Code128Options o;
      std::vector<uint8_t> scr(decodeCode128ScratchBytes(o));
      Code128Info inf;
      o.level = 0;
      DecodeResult r = decodeCode128(v, c, o, mask, scr.data(), scr.size(), &inf);
      if (r.status == Status::Ok) return;
      const float w = estimateLevel1Worth(inf);
      o.level = 1;
      const double t0 = nowMs();
      Code128Info inf1;
      r = decodeCode128(v, c, o, mask, scr.data(), scr.size(), &inf1);
      const double dt = nowMs() - t0;
      const bool ok = r.status == Status::Ok && truth && std::string(r.text, r.textLen) == *truth;
      ++hist[ok][std::min(4, int(w * 5))];
      if (getenv("L1CSV"))
        std::printf("csv,%s,%d,%.2f,%d,%d,%d,%d,%d,%.2f,%.2f\n", truth ? "pos" : "neg", ok, w, inf.linesTried, inf.bestAnchored,
                    inf.softFull, int(inf.checksumFailed), inf.glareLines, inf.edgeDensity, dt);
      msAll += dt;
      if (w >= 0.25f) msSkip += dt;
      else if (ok) ++lostByGate;
    };
    int idx = 0;
    for (const auto& c : conditions()) {
      ++idx;
      for (int i = 0; i < N; ++i) {
        const uint32_t seed = 1000u * idx + uint32_t(i) * 7919u;
        Rng r(seed);
        RenderParams p;
        p.seed = seed;
        c.apply(p, r);
        const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
        std::vector<uint8_t> codes;
        encodeCode128(txt.data(), int(txt.size()), false, &codes);
        std::vector<uint8_t> img(1280 * 720), mask;
        RenderInfo ri;
        renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
        ImageView v{img.data(), 1280, 720, 1280};
        if (p.glare) makeGlareMask(v, &mask);
        const std::string truth(txt.begin(), txt.end());
        run(v, candidateFromRender(ri, p.modulePx), p.glare ? mask.data() : nullptr, &truth);
      }
    }
    std::vector<uint8_t> img(1280 * 720);
    for (int i = 0; i < 200; ++i) {
      const Quad q = renderNegative(2 + (i & 1), 77 + i, 1280, 720, img.data(), 1280);
      Candidate c;
      c.quad = q;
      c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
      ImageView v{img.data(), 1280, 720, 1280};
      run(v, c, nullptr, nullptr);
    }
    std::printf("level-0 failures by estimateLevel1Worth bucket (0-.2 .. .8-1): level 1 reads / no read\n");
    for (int b = 0; b < 5; ++b) std::printf("  bucket %d: %d / %d\n", b, hist[1][b], hist[0][b]);
    std::printf("gate w>=0.25: level-1 time %.1f of %.1f ms, reads lost %d\n", msSkip, msAll, lostByGate);
    return 0;
  }
  if (!std::strcmp(cmd, "loop")) {  // loop <cond> <i> <level> <iters>: profiling helper
    int idx = 0;
    for (const auto& c : conditions()) {
      ++idx;
      if (std::strcmp(c.name, argv[2])) continue;
      const int i = std::atoi(argv[3]);
      const uint32_t seed = 1000u * idx + uint32_t(i) * 7919u;
      Rng r(seed);
      RenderParams p;
      p.seed = seed;
      c.apply(p, r);
      const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
      std::vector<uint8_t> codes;
      encodeCode128(txt.data(), int(txt.size()), false, &codes);
      std::vector<uint8_t> img(1280 * 720), mask;
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
      ImageView v{img.data(), 1280, 720, 1280};
      if (p.glare) makeGlareMask(v, &mask);
      Pipeline pl;
      pl.opt.level = std::atoi(argv[4]);
      pl.cascadeMax = pl.opt.level;
      std::string got;
      const int it = std::atoi(argv[5]);
      const double t0 = nowMs();
      for (int k = 0; k < it; ++k)
        pl.runCandidate(v, candidateFromRender(ri, p.modulePx), p.glare ? mask.data() : nullptr, &got);
      std::printf("%.3f ms/call\n", (nowMs() - t0) / it);
    }
    return 0;
  }
  if (!std::strcmp(cmd, "locloop")) {  // profiling helper: localizer on 640x360
    std::vector<uint8_t> img(1280 * 720);
    RenderParams p;
    p.angleDeg = 7.f;
    auto txt = randomText(77, 12, 12);
    std::vector<uint8_t> codes;
    encodeCode128(txt.data(), int(txt.size()), false, &codes);
    RenderInfo ri;
    renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
    ImageView full{img.data(), 1280, 720, 1280};
    Frame s;
    downsample2x(full, &s);
    ImageView v = s.view();
    std::vector<uint8_t> scr(localizeLinearScratchBytes(v.w, v.h));
    Candidate c[8];
    const float sg = estimateNoise(v);
    for (int i = 0; i < atoi(argv[2]); ++i) localizeLinear(v, 2.f, sg, c, 8, scr.data(), scr.size());
    return 0;
  }
  if (!std::strcmp(cmd, "negloop")) {  // profiling helper
    const int W = 1280, H = 720;
    std::vector<uint8_t> img(size_t(W) * H);
    Quad q = renderNegative(2, 3, W, H, img.data(), W);
    ImageView full{img.data(), W, H, W};
    Candidate c;
    c.quad = q;
    c.angleRad = std::atan2(q.p[1].y - q.p[0].y, q.p[1].x - q.p[0].x);
    Pipeline pl;
    pl.cascadeMax = 0;
    std::string got;
    for (int i = 0; i < atoi(argv[2]); ++i) pl.runCandidate(full, c, nullptr, &got);
    return 0;
  }
  if (!std::strcmp(cmd, "e2efile")) {  // e2efile <pgm>... : e2e read per file (DBG=1 decoder diagnostics)
    detail::g_code128Debug = getenv("DBG") ? atoi(getenv("DBG")) : 0;
    Pipeline pl;
    pl.minLocalizeWidth = getenv("MINLW") ? atoi(getenv("MINLW")) : 480;
    pl.cascadeMax = getenv("CASC") ? atoi(getenv("CASC")) : 1;
    detail::g_linearDebug = getenv("LDBG") ? atoi(getenv("LDBG")) : 0;
    static Code128Accum acc;
    if (getenv("ACCXY")) pl.opt.accum = &acc;
    for (int a = 2; a < argc; ++a) {
      Frame fr;
      if (!readPGM(argv[a], &fr)) continue;
      ImageView v = fr.view();
      std::string got;
      Code128Info inf;
      pl.opt.accumFrame = uint32_t(a);
      const bool ok = pl.runE2E(v, nullptr, &got, &inf);
      std::printf("%s ok=%d got=%s path=%d full=%d strict=%d\n", argv[a], ok, got.c_str(), inf.acceptPath, inf.linesFull,
                  int(inf.strict));
    }
    return 0;
  }
  if (!std::strcmp(cmd, "fx")) {  // fx <file.pgm> angle module x0 y0 ... (manifest row fields)
    Frame fr;
    readPGM(argv[2], &fr);
    Candidate c;
    c.angleRad = float(std::atof(argv[3]));
    c.moduleEstimatePx = float(std::atof(argv[4]));
    for (int k = 0; k < 4; ++k) c.quad.p[k] = {float(std::atof(argv[5 + 2 * k])), float(std::atof(argv[6 + 2 * k]))};
    detail::g_code128Debug = getenv("DBG") ? atoi(getenv("DBG")) : 1;
    Pipeline pl;
    if (getenv("INV")) pl.opt.invertPolarity = true;
    if (getenv("LEVEL")) pl.opt.level = atoi(getenv("LEVEL"));
    pl.cascadeMax = getenv("CASC") ? atoi(getenv("CASC")) : pl.opt.level;
    std::string got;
    ImageView v = fr.view();
    std::vector<uint8_t> mask;
    makeGlareMask(v, &mask);
    const bool ok = pl.runCandidate(v, c, getenv("NOMASK") ? nullptr : mask.data(), &got);
    std::printf("ok=%d got=%s\n", ok, got.c_str());
    return 0;
  }
  if (!std::strcmp(cmd, "one")) {  // one <cond> <i>: decoder diagnostics with the GT candidate
    int idx = 0;
    for (const auto& c : conditions()) {
      ++idx;
      if (std::strcmp(c.name, argv[2])) continue;
      const int i = std::atoi(argv[3]);
      const uint32_t seed = 1000u * idx + uint32_t(i) * 7919u;
      Rng r(seed);
      RenderParams p;
      p.seed = seed;
      c.apply(p, r);
      const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
      std::vector<uint8_t> codes;
      encodeCode128(txt.data(), int(txt.size()), false, &codes);
      std::vector<uint8_t> img(1280 * 720), mask;
      RenderInfo ri;
      renderBars(codesToWidths(codes), p, img.data(), 1280, &ri);
      ImageView v{img.data(), 1280, 720, 1280};
      if (p.glare) makeGlareMask(v, &mask);
      Pipeline pl;
      pl.opt.level = argc > 4 ? std::atoi(argv[4]) : 1;
      detail::g_code128Debug = getenv("DBG") ? atoi(getenv("DBG")) : 1;
      std::string got;
      Code128Info inf;
      const bool ok = pl.runCandidate(v, candidateFromRender(ri, p.modulePx), p.glare ? mask.data() : nullptr, &got, &inf);
      std::printf("want=%.*s ok=%d got=%s path=%d codes:", int(txt.size()), txt.data(), ok, got.c_str(), inf.acceptPath);
      for (auto cc : codes) std::printf(" %d", cc);
      std::printf("\n");
      if (argc > 5) {  // dump PGM
        FILE* f = std::fopen(argv[5], "wb");
        std::fprintf(f, "P5 1280 720 255\n");
        std::fwrite(img.data(), 1, img.size(), f);
        std::fclose(f);
      }
    }
    return 0;
  }
  if (!std::strcmp(cmd, "locdiag")) return cmdLocDiag(argv[2], argc > 3 ? std::atoi(argv[3]) : 20);
  std::fprintf(stderr, "unknown command\n");
  return 1;
}
