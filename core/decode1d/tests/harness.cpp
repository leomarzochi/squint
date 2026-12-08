#include "decode1d/tests/harness.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>


namespace se::testh {

using namespace se::testgen;

double nowMs() {
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

bool readPGM(const char* path, Frame* f) {
  FILE* fp = std::fopen(path, "rb");
  if (!fp) return false;
  int w = 0, h = 0, mx = 0;
  if (std::fscanf(fp, "P5 %d %d %d", &w, &h, &mx) != 3 || mx != 255) {
    std::fclose(fp);
    return false;
  }
  std::fgetc(fp);
  f->w = w, f->h = h;
  f->px.resize(size_t(w) * h);
  const size_t got = std::fread(f->px.data(), 1, f->px.size(), fp);
  std::fclose(fp);
  return got == f->px.size();
}

bool writePGM(const char* path, const uint8_t* px, int w, int h, int stride) {
  FILE* fp = std::fopen(path, "wb");
  if (!fp) return false;
  std::fprintf(fp, "P5\n%d %d\n255\n", w, h);
  for (int y = 0; y < h; ++y) std::fwrite(px + size_t(y) * stride, 1, size_t(w), fp);
  std::fclose(fp);
  return true;
}

void downsample2x(const ImageView& f, Frame* s) {
  s->w = f.w / 2, s->h = f.h / 2;
  s->px.resize(size_t(s->w) * s->h);
  for (int y = 0; y < s->h; ++y) {
    const uint8_t* r0 = f.row(2 * y);
    const uint8_t* r1 = f.row(2 * y + 1);
    for (int x = 0; x < s->w; ++x)
      s->px[size_t(y) * s->w + x] = uint8_t((r0[2 * x] + r0[2 * x + 1] + r1[2 * x] + r1[2 * x + 1] + 2) >> 2);
  }
}

float estimateNoise(const ImageView& img) {
  // Immerkaer: sigma = sqrt(pi/2) / (6 (W-2)(H-2)) * sum |I * N|
  double s = 0;
  for (int y = 1; y < img.h - 1; ++y) {
    const uint8_t *a = img.row(y - 1), *b = img.row(y), *c = img.row(y + 1);
    for (int x = 1; x < img.w - 1; ++x) {
      const int v = a[x - 1] - 2 * a[x] + a[x + 1] - 2 * b[x - 1] + 4 * b[x] - 2 * b[x + 1] + c[x - 1] -
                    2 * c[x] + c[x + 1];
      s += std::abs(v);
    }
  }
  return float(std::sqrt(3.14159265 / 2) * s / (6.0 * (img.w - 2) * (img.h - 2)));
}

void makeGlareMask(const ImageView& img, std::vector<uint8_t>* mask) {
  const int w = img.w, h = img.h;
  std::vector<uint8_t> m0(size_t(w) * h, 0);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) m0[size_t(y) * w + x] = img.at(x, y) >= 245;
  mask->assign(size_t(w) * h, 0);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      if (!m0[size_t(y) * w + x]) continue;
      for (int yy = std::max(0, y - 2); yy <= std::min(h - 1, y + 2); ++yy)
        for (int xx = std::max(0, x - 2); xx <= std::min(w - 1, x + 2); ++xx) (*mask)[size_t(yy) * w + xx] = 1;
    }
}

static std::string toStr(const DecodeResult& r) { return std::string(r.text, size_t(r.textLen)); }

bool Pipeline::runCandidate(const ImageView& full, const Candidate& c, const uint8_t* mask, std::string* text,
                            Code128Info* info) {
  const size_t need = decodeCode128ScratchBytes(opt);
  if (decScratch.size() < need) decScratch.resize(need);
  // emulate the cascade: level 0, then (if cascadeMax >= 1) level 1
  const double t0 = nowMs();
  Code128Options o = opt;
  if (o.accum && getenv("ACCXY")) {  // test: only the candidate near ACCXY=x,y feeds the accumulator
    float ax = 0, ay = 0;
    sscanf(getenv("ACCXY"), "%f,%f", &ax, &ay);
    float cx = 0, cy = 0;
    for (const PointF& q : c.quad.p) cx += 0.25f * q.x, cy += 0.25f * q.y;
    if (std::hypot(cx - ax, cy - ay) > 60.f) o.accum = nullptr;
  }
  DecodeResult r;
  for (int lv = opt.level; lv <= cascadeMax; ++lv) {
    o.level = lv;
    r = decodeCode128(full, c, o, mask, decScratch.data(), decScratch.size(), info);
    if (r.status == Status::Ok) break;
  }
  tDecode = nowMs() - t0;
  if (r.status != Status::Ok) return false;
  *text = toStr(r);
  return true;
}

bool Pipeline::runE2E(const ImageView& full, const uint8_t* mask, std::string* text, Code128Info* info) {
  downsample2x(full, &small);
  ImageView sv = small.view();
  const float sigma = estimateNoise(sv);
  size_t need = localizeLinearScratchBytes(sv.w, sv.h);
  if (minLocalizeWidth > 0) need = std::max(need, localizeLinearScratchBytes(full.w, full.h));
  if (locScratch.size() < need) locScratch.resize(need);
  Candidate cands[8];
  const double t0 = nowMs();
  LinearLocalizerParams lp;
  if (getenv("LOCMINE")) lp.minEnergyNoisy = float(atof(getenv("LOCMINE")));
  if (getenv("LOCLOWK")) lp.lowTierNoiseK = float(atof(getenv("LOCLOWK")));
  if (getenv("LOCLOWC")) lp.lowTierCoherence = float(atof(getenv("LOCLOWC")));
  const int n = localizeLinear(sv, 2.f, sigma, cands, std::min(8, maxCandidates), locScratch.data(),
                               locScratch.size(), &lp);
  tLocalize = nowMs() - t0;
  lastCandidates = n;
  double td = 0;
  bool ok = false;
  Code128Options saved = opt;
  if (opt.noiseSigma <= 0) opt.noiseSigma = sigma * 2.f;  // full-res noise ~ 2x the 2x2-averaged one
  for (int i = 0; i < n && !ok; ++i) {
    ok = runCandidate(full, cands[i], mask, text, info);
    td += tDecode;
  }
  // fallback for small frames (small modules vanish on the 1/2 downsample): localize at full res and
  // try the candidates that do not coincide with one already tried
  if (!ok && minLocalizeWidth > 0 && sv.w < minLocalizeWidth) {
    Candidate c2[8];
    const double t1 = nowMs();
    const int n2 = localizeLinear(full, 1.f, getenv("FBNOISE") ? float(atof(getenv("FBNOISE"))) : estimateNoise(full), c2, std::min(8, maxCandidates), locScratch.data(),
                                  locScratch.size());
    tLocalize += nowMs() - t1;
    auto centre = [](const Candidate& c, float* x, float* y) {
      *x = 0.25f * (c.quad.p[0].x + c.quad.p[1].x + c.quad.p[2].x + c.quad.p[3].x);
      *y = 0.25f * (c.quad.p[0].y + c.quad.p[1].y + c.quad.p[2].y + c.quad.p[3].y);
    };
    for (int i = 0; i < n2 && !ok; ++i) {
      float x, y;
      centre(c2[i], &x, &y);
      bool dup = false;
      for (int j = 0; j < n && !dup; ++j) {
        float x2, y2;
        centre(cands[j], &x2, &y2);
        dup = std::hypot(x - x2, y - y2) < 12.f && std::fabs(c2[i].moduleEstimatePx - cands[j].moduleEstimatePx) < 1.f;
      }
      if (dup) continue;
      ok = runCandidate(full, c2[i], mask, text, info);
      if (getenv("CANDDBG"))
        std::printf("  fb cand %d c (%.0f,%.0f) a %.2f m %.2f ok %d\n", i, x, y, c2[i].angleRad, c2[i].moduleEstimatePx, int(ok));
      td += tDecode;
    }
  }
  opt = saved;
  tDecode = td;
  return ok;
}

Candidate candidateFromRender(const RenderInfo& ri, float modulePx) {
  Candidate c;
  c.quad = ri.quad;
  c.kind = CandidateKind::Linear1D;
  c.score = 1;
  c.angleRad = ri.angleRad;
  c.moduleEstimatePx = modulePx;
  return c;
}

// ---------------------------------------------------------------------------------------------
static void base(RenderParams& p, Rng& r) {
  p.modulePx = 2.f;
  p.angleDeg = r.uni(-5.f, 5.f);
  p.noiseSigma = 1.5f;
  p.paper = 205.f + r.uni(-15.f, 15.f);
  p.ink = 35.f + r.uni(-10.f, 10.f);
  p.background = r.uni(60.f, 160.f);
  p.cx = 640.f + r.uni(-80.f, 80.f);
  p.cy = 360.f + r.uni(-60.f, 60.f);
  p.shading = r.uni(-0.15f, 0.15f);
}

const std::vector<Condition>& conditions() {
  static const std::vector<Condition> c = {
      {"clean", false, [](RenderParams& p, Rng& r) { base(p, r); }},
      {"module_1.2", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 1.2f; }},
      {"module_1.5", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 1.5f; }},
      {"module_2", false, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 2.f; }},
      {"module_3", false, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; }},
      {"motion_2", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.motionLen = 2.f; }},
      {"motion_4", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.motionLen = 4.f; }},
      {"motion_6", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.motionLen = 6.f; }},
      {"motion_8", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.motionLen = 8.f; }},
      {"defocus_1", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.defocusSigma = 1.f; }},
      {"defocus_2", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.defocusSigma = 2.f; }},
      {"defocus_3", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 3.f; p.defocusSigma = 3.f; }},
      {"contrast_10", true, [](RenderParams& p, Rng& r) { base(p, r); p.paper = 140.f + 12.75f; p.ink = 140.f - 12.75f; p.noiseSigma = 2.f; }},
      {"contrast_20", true, [](RenderParams& p, Rng& r) { base(p, r); p.paper = 140.f + 25.5f; p.ink = 140.f - 25.5f; p.noiseSigma = 2.f; }},
      {"contrast_40", true, [](RenderParams& p, Rng& r) { base(p, r); p.paper = 140.f + 51.f; p.ink = 140.f - 51.f; p.noiseSigma = 2.f; }},
      {"dark_noise", true, [](RenderParams& p, Rng& r) { base(p, r); p.modulePx = 2.5f; p.paper = 45.f; p.ink = 20.f; p.background = 25.f; p.noiseSigma = 5.f; }},
      {"glare_20", true, [](RenderParams& p, Rng& r) { base(p, r); p.glare = true; p.glareFrac = 0.2f; p.glarePos = r.uni(0.3f, 0.7f); p.glareV = r.uni(-0.3f, 0.3f); }},
      {"angle_0", false, [](RenderParams& p, Rng& r) { base(p, r); p.angleDeg = 0.f; }},
      {"angle_30", true, [](RenderParams& p, Rng& r) { base(p, r); p.angleDeg = 30.f; }},
      {"angle_60", true, [](RenderParams& p, Rng& r) { base(p, r); p.angleDeg = 60.f; }},
      {"angle_90", false, [](RenderParams& p, Rng& r) { base(p, r); p.angleDeg = 90.f; }},
      {"angle_180", false, [](RenderParams& p, Rng& r) { base(p, r); p.angleDeg = 180.f; }},
  };
  return c;
}

RateRow runCondition(const Condition& c, int n, uint32_t seedBase, Pipeline& pl, bool withZxing) {
  RateRow row;
  row.name = c.name;
  row.hard = c.hard;
  row.n = n;
  const int W = 1280, H = 720;
  std::vector<uint8_t> img(size_t(W) * H);
  std::vector<uint8_t> mask;
  double tl = 0, tdc = 0;
  for (int i = 0; i < n; ++i) {
    const uint32_t seed = seedBase + uint32_t(i) * 7919u;
    Rng r(seed);
    RenderParams p;
    p.seed = seed;
    c.apply(p, r);
    const auto txt = randomText(seed ^ 0xABCDu, 6, p.modulePx >= 3.f ? 12 : 16);
    std::vector<uint8_t> codes;
    encodeCode128(txt.data(), int(txt.size()), false, &codes);
    const auto widths = codesToWidths(codes);
    RenderInfo ri;
    renderBars(widths, p, img.data(), W, &ri);
    ImageView v{img.data(), W, H, W};
    const uint8_t* mk = nullptr;
    if (p.glare) {
      makeGlareMask(v, &mask);
      mk = mask.data();
    }
    const std::string want(txt.data(), txt.size());
    std::string got;
    bool okGTi = false;
    Code128Info inf;
    if (pl.runCandidate(v, candidateFromRender(ri, p.modulePx), mk, &got, &inf)) {
      if (got == want) ++row.okGT, okGTi = true;
      else {
        ++row.wrong;
        if (getenv("SE_DEBUG")) std::printf("WRONG GT %s i=%d want=%s got=%s path=%d\n", c.name, i, want.c_str(), got.c_str(), inf.acceptPath);
      }
    }
    tdc += pl.tDecode;
    if (pl.runE2E(v, mk, &got, &inf)) {
      if (got == want) ++row.okE2E;
      else {
        ++row.wrong;
        if (getenv("SE_DEBUG")) std::printf("WRONG E2E %s i=%d want=%s got=%s path=%d\n", c.name, i, want.c_str(), got.c_str(), inf.acceptPath);
      }
    }
    tl += pl.tLocalize;
    if (withZxing && zxingRead(v, &got) && got == want) {
      ++row.okZX;
      if (getenv("SE_DEBUG") && !okGTi) std::printf("ZXONLY %s i=%d glareV=%.2f\n", c.name, i, p.glareV);
    }
  }
  row.msLoc = tl / n;
  row.msDec = tdc / n;
  return row;
}

}  // namespace se::testh
