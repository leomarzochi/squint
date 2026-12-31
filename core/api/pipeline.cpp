// The per-frame pipeline (docs/02 per-frame sequence, docs/04 §2e/§7/§8/§9, docs/06 scheduler):
//   stats -> [A] tracker fast path -> [B] localize (ML + 1D + QR finder, merged by IoU) -> [C] rank,
//   top N -> [D/E] cascade per candidate (priority queue, deadline, resumable on the track) ->
//   zxing fallback (ROI step, then full frame at a low cadence) -> [F] confirmation + dedupe.
// Single-code mode: the frame stops as soon as max_results codes are confirmed (v1: 1).
// All scratch comes from e->arena (reset per frame); no heap allocation outside zxing.
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "api/engine.h"
#include "api/geom.h"
#include "api/zxing_bridge.h"
#include "decode1d/code128.h"
#include "decode2d/qr_decode.h"
#include "decode2d/qr_finder.h"
#include "frame/frame_ops.h"
#include "localize/linear1d.h"
#include "ml/localizer.h"
#include "preprocess/preprocess.h"

namespace se::pipe {
namespace detail {
int g_c1TestPolls = 0;
}

const int8_t kStepLevel[kStepCount] = {
    /* C0 */ 0, /* C1 */ 1, /* C2 */ 1, /* C3 */ 2, /* C4 */ 3, /* C5 */ 4, /* C6 */ 5, /* C7 */ 6,
    /* Q0 */ 0, /* Q1 */ 1, /* Q2 */ 1, /* Q3 */ 2, /* Q4 */ 3, 3, 3, /* Q5 */ 4, /* Q6 */ 5, /* Q7 */ 6,
    /* QMl */ 2, /* Z */ 1};
const char* const kStepName[kStepCount] = {"c128-raw",     "c128-blur",     "c128-stretch", "c128-clahe",
                                           "c128-sauvola", "c128-upsample", "c128-deblur",  "c128-temporal",
                                           "qr-raw",       "qr-effort1",    "qr-stretch",   "qr-clahe",
                                           "qr-sauvola20", "qr-sauvola34",  "qr-sauvola50", "qr-upsample",
                                           "qr-deblur",    "qr-temporal",   "qr-mlquad",    "zxing-roi"};

// Step lists per candidate kind, ordered by level (docs/04 §7).
static const int8_t kSteps1D[] = {kC0Raw, kC2Stretch, kZxingRoi, kC1Blur, kC3Clahe, kC4Sauvola, kC5Upsample, kC6Deblur, kC7Temporal};
static const int8_t kSteps1DSharp[] = {kC0Raw, kC2Stretch, kZxingRoi, kC3Clahe, kC4Sauvola, kC1Blur, kC5Upsample, kC6Deblur, kC7Temporal};
static const int8_t kSteps2D[] = {kQ0Raw,       kQ1Effort1,   kQ2Stretch,   kZxingRoi,   kQMlQuad,  kQ3Clahe,
                                  kQ4Sauvola20, kQ4Sauvola34, kQ4Sauvola50, kQ5Upsample, kQ6Deblur, kQ7Temporal};

float normalizeSharpness(float v) { return v <= 0 ? 0.f : v / (v + 300.f); }

namespace {

// Optional per-step profile (native debugging): SE_PIPE_PROFILE=1 prints a table at exit.
struct Profile {
  double ms[kStepCount] = {};
  int calls[kStepCount] = {}, hits[kStepCount] = {};
  bool on = false;
  bool verbose = false;
  Profile() {
    const char* v = std::getenv("SE_PIPE_PROFILE");
    on = v && (*v == '1' || *v == '2');
    verbose = v && *v == '2';
  }
  ~Profile() {
    if (!on) return;
    std::fprintf(stderr, "%-16s %8s %8s %10s %8s\n", "step", "calls", "hits", "total_ms", "avg_ms");
    for (int i = 0; i < kStepCount; ++i)
      if (calls[i]) std::fprintf(stderr, "%-16s %8d %8d %10.1f %8.3f\n", kStepName[i], calls[i], hits[i], ms[i], ms[i] / calls[i]);
  }
};
Profile g_prof;

constexpr float kBlurSharp = 0.25f;   // normalized sharpness below which the frame counts as blurry
constexpr int kMaxMlRois = 3;
constexpr int kZxingLiveMinLines = 3;
constexpr float kC1MinMs = 1.0f;
constexpr int kQrStillMinSlack = 2;  // chunked Code 128 level 1: min time left to start (edge line + a chunk)  // live zxing 1D: 3 agreeing lines (zxing misreads bad-checksum fakes, soak)
constexpr int kZxingFullEvery = 4;    // live: full-frame zxing at most every 4th frame
constexpr float kRoiUpMaxSide = 160.f;  // fallback: ML 2D boxes up to this side (full-res px) get the 2x ROI finder
constexpr float kRoiUpPad = 0.15f;
constexpr float kInvertedMinDensity = 0.5f;  // C128 L0 found edges but no start/stop anchor: try light-on-dark
// Small-module upsample gates (docs/04 §3). Forced upsample on every item (quick + full 40/bucket + zxing
// samples) read only at localizer module < 2 px (C5: measured L0 module <= 2.4 px; Q5 still: finder module
// < 1.6 px), so larger codes skip it (status/P35SmallCodes.md).
constexpr float kC5MaxModule = 2.0f;          // localizer estimate
constexpr float kC5MaxMeasuredModule = 3.0f;  // L0 line-0 measurement (25th pct of element widths)
constexpr float kQ5MaxModuleStill = 2.0f;
// Live gates (reads / cost: status/RLive.md)
constexpr int kPrepMinAnchored = 4;        // L0 partial this long: a real 1D code, CLAHE worth a try early and at any contrast
constexpr float kLateBlurSharp = 0.6f;     // from here on, the Code 128 blur stage goes after the contrast steps
constexpr int kLateBlurLevel = 3;
constexpr int kNearReadSymbols = 6;        // Code 128 partial of the last frame that puts its track first
constexpr int kMeshMaxGlare = 200;         // warp mesh in live: at most 1/200 of the code's pixels saturated
constexpr float kDeblurSharp = 0.45f;      // below: deblur always
constexpr float kQ6MotionSharp = 0.7f;     // QR, up to here: noise hides the blur, deblur if the crop shows a clear motion PSF
constexpr float kQ6MotionMinLen = 5.f;
constexpr float kQ6MotionMinConf = 0.35f;

bool isQrStep(int s) { return s >= kQ0Raw && s <= kQMlQuad; }
bool is1DStep(int s) { return s >= kC0Raw && s <= kC7Temporal; }
bool interruptible(int s) { return s == kC0Raw || s == kQ0Raw || s == kQ1Effort1 || s == kQMlQuad; }

struct Ctx {
  se_engine* e = nullptr;
  ImageView frame;       // pipeline frame (ROI view)
  int ox = 0, oy = 0;    // ROI offset in the full frame
  int fullW = 0, fullH = 0;
  bool still = false;
  bool useTracker = false;
  bool zxingOn = true;
  uint32_t symMask = 3;
  double ts = 0;
  uint32_t seq = 0;
  FrameStats st;
  float sharp01 = 0;
  float noiseFull = 0;
  ImageView loc;
  float locScale = 1;
  int maxLevel = 6;
  int nCand = 4;
  bool glareDone = false;
  const uint8_t* glare = nullptr;  // frame-geometry mask (stride = frame.stride) or null
  uint8_t* c128Scratch = nullptr;
  size_t c128Bytes = 0;
  uint8_t* qrScratch = nullptr;
  size_t qrBytes = 0;
  QrSoftCodewords* soft = nullptr;
  Candidate ml2d[kMaxMlRois];  // ML 2D boxes of this frame (fallback phase: 2x ROI finder)
  int nMl2d = 0;
  int steps = 0;
  uint32_t flags = 0;
  int found = 0;        // emitted results
  bool stop = false;    // single-code mode: done
  WorkQueue queue;
};

inline int clampi(int v, int lo, int hi) { return v < lo ? lo : (v > hi ? hi : v); }
inline float clampf(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

uint32_t symMaskOfKind(CandidateKind k) {
  return k == CandidateKind::Linear1D ? SE_SYM_CODE128 : (k == CandidateKind::Matrix2D ? SE_SYM_QR : SE_SYM_QR | SE_SYM_CODE128);
}

// ---- crops -----------------------------------------------------------------------------------
struct Box {
  int x0 = 0, y0 = 0, w = 0, h = 0;
};

Box boxAround(const Ctx& x, const Quad& q, float marginFrac, int minMargin) {
  float x0, y0, x1, y1;
  quadBounds(q, &x0, &y0, &x1, &y1);
  const float side = std::max(x1 - x0, y1 - y0);
  const float m = std::max(static_cast<float>(minMargin), marginFrac * side);
  Box b;
  b.x0 = clampi(static_cast<int>(std::floor(x0 - m)), 0, x.frame.w - 1);
  b.y0 = clampi(static_cast<int>(std::floor(y0 - m)), 0, x.frame.h - 1);
  const int bx1 = clampi(static_cast<int>(std::ceil(x1 + m)), b.x0 + 1, x.frame.w);
  const int by1 = clampi(static_cast<int>(std::ceil(y1 + m)), b.y0 + 1, x.frame.h);
  b.w = bx1 - b.x0;
  b.h = by1 - b.y0;
  return b;
}

Box cropBoxFor(const Ctx& x, const Item& it) {
  // 1D: the reader samples 25% beyond the candidate along the scan (quiet zones)
  return it.c.kind == CandidateKind::Linear1D ? boxAround(x, it.c.quad, 0.3f, 12) : boxAround(x, it.c.quad, 0.15f, 12);
}

Candidate candInCrop(const Candidate& c, const Box& b, float scale) {
  Candidate o = c;
  o.quad = geom::translate(c.quad, -static_cast<float>(b.x0), -static_cast<float>(b.y0), scale);
  o.moduleEstimatePx = c.moduleEstimatePx * scale;
  return o;
}

void resultFromCrop(DecodeResult& r, const Box& b, float scale) {
  for (int i = 0; i < 4; ++i) {
    r.quad.p[i].x = r.quad.p[i].x / scale + static_cast<float>(b.x0);
    r.quad.p[i].y = r.quad.p[i].y / scale + static_cast<float>(b.y0);
  }
}

// ---- decoders --------------------------------------------------------------------------------
DecodeResult runC128(Ctx& x, const ImageView& img, const Candidate& c, int level, const uint8_t* mask, bool rawFrame,
                     Code128Info* info, bool* gs1, bool inverted = false, Code128Resume* resume = nullptr,
                     Code128Accum* accum = nullptr) {
  Code128Options o;
  o.level = level;
  o.resume = resume;
  o.accum = accum;
  o.accumFrame = x.seq;
  o.invertPolarity = inverted;
  o.noiseSigma = rawFrame ? x.noiseFull : 0.f;
  o.gs1Prefix = false;  // zxing-compatible text (GS1 flagged in se_result.flags)
  if (x.e->sched.hasDeadline()) {
    o.timeUp = &Scheduler::timeUp;
    o.timeUpCtx = &x.e->sched;
  }
  struct TestGate {
    const Scheduler* s;
    int polls, limit;
    static bool hook(void* p) {
      TestGate* g = static_cast<TestGate*>(p);
      return (g->s->hasDeadline() && g->s->expired()) || ++g->polls > g->limit;
    }
  } tg{&x.e->sched, 0, detail::g_c1TestPolls};
  if (resume && detail::g_c1TestPolls > 0) o.timeUp = &TestGate::hook, o.timeUpCtx = &tg;
  Code128Info local;
  Code128Info* inf = info ? info : &local;
  DecodeResult r = decodeCode128(img, c, o, mask, x.c128Scratch, x.c128Bytes, inf);
  if (gs1) *gs1 = inf->gs1;
  return r;
}

// Saturated pixels on the candidate itself: foil shines all around a code that is clean.
bool glareOnCode(const ImageView& img, const Quad& q) {
  float x0, y0, x1, y1;
  quadBounds(q, &x0, &y0, &x1, &y1);
  const int ax = clampi(static_cast<int>(x0), 0, img.w), bx = clampi(static_cast<int>(x1), ax, img.w);
  const int ay = clampi(static_cast<int>(y0), 0, img.h), by = clampi(static_cast<int>(y1), ay, img.h);
  int n = 0, sat = 0;
  for (int y = ay; y < by; y += 2)
    for (int k = ax; k < bx; k += 2) ++n, sat += img.at(k, y) >= 245;
  return sat * kMeshMaxGlare > n;
}

// The warp mesh (~8 ms per fit) runs at most once per item per frame, and not on a code with saturated
// pixels in live (glare-small p95, status/Y.md). Stills of camera-sized frames (> 960 px) keep it under
// glare: glare plus a wrinkled label needs it (Glare_plus_wrinkle 0 -> 33/61). Small glare stills skip it
// (quick glare-large p95 +7..12 %, flat synthetic glare gains nothing; status/S9.md).
DecodeResult runQr(Ctx& x, Item& it, const ImageView& img, const Candidate& c, int effort, const uint8_t* mask,
                   bool autoGlare, QrSoftCodewords* soft) {
  QrOptions o;
  o.effort = effort;
  const bool rawLive = !x.still && soft && !it.fromMl;  // the extra foil work: not on preprocessed crops, not on ML boxes
  o.thinInk = rawLive;
  const bool meshUnderGlare = x.still && std::max(x.frame.w, x.frame.h) > 960;
  o.allowMesh = !it.qrMeshTried && (meshUnderGlare || x.st.saturatedRatio < 0.0005f || (rawLive && effort > 0 && !glareOnCode(img, c.quad)));
  o.meshRan = &it.qrMeshTried;
  o.autoGlare = autoGlare;
  // still images: erasure retries may use one more parity symbol (2e + E <= ec - 2). glare-large /
  // qr_bench glare-on-data +3/60, 0 false on 2000 qr_bench negatives (status/N.md). Live keeps 3.
  if (x.still) o.minSlack = kQrStillMinSlack;
  if (x.e->sched.hasDeadline()) {
    o.timeUp = &Scheduler::timeUp;
    o.timeUpCtx = &x.e->sched;
  }
  return decodeQR(img, c, o, mask, x.qrScratch, x.qrBytes, soft);
}

// Frame-geometry glare mask, computed lazily once per frame when the frame has saturated pixels.
const uint8_t* glareFor(Ctx& x) {
  if (x.glareDone) return x.glare;
  x.glareDone = true;
  if (x.st.saturatedRatio < 0.0005f) return nullptr;
  const double kpx = x.frame.w * static_cast<double>(x.frame.h) / 1000.0;
  if (x.e->sched.hasDeadline() && !x.e->sched.canAfford(x.e->cost.estimate(Stage::Glare, kpx) + 1.0)) return nullptr;
  uint8_t* buf = static_cast<uint8_t*>(x.e->arena.alloc(static_cast<size_t>(x.frame.stride) * x.frame.h));
  if (!buf) return nullptr;
  const ImageView mv{buf, x.frame.w, x.frame.h, x.frame.stride};
  const double t0 = schedNowMs();
  if (glareMask(x.frame, mv, x.e->arena) < 0) return nullptr;
  x.e->cost.update(Stage::Glare, schedNowMs() - t0, kpx);
  x.glare = buf;
  return x.glare;
}

// Crop statistics (contrast / darkness decisions for the preprocessing steps).
void cropStats(const ImageView& v, int* p2, int* p98, float* mean) {
  uint32_t hist[256];
  histogram256(v, hist);
  const uint32_t total = static_cast<uint32_t>(v.w) * static_cast<uint32_t>(v.h);
  *p2 = histPercentile(hist, total, 0.02f);
  *p98 = histPercentile(hist, total, 0.98f);
  uint64_t s = 0;
  for (int i = 0; i < 256; ++i) s += static_cast<uint64_t>(i) * hist[i];
  *mean = total ? static_cast<float>(s) / total : 0.f;
}

enum class Prep { Stretch, Clahe, Sauvola20, Sauvola34, Sauvola50, Upsample, Deblur, Temporal };

// Live: the item's track moves fast enough to expect motion blur.
bool movingTrack(const Ctx& x, const Item& it) {
  if (it.track < 0) return false;
  const PointF v = x.e->tracker.at(it.track).velocity();
  return std::fabs(v.x) + std::fabs(v.y) > 3.f;
}

// Builds the preprocessed crop for `p`. Returns false if the step does not apply (live mode
// conditions) or failed. *scale = crop px per frame px.
bool prepCrop(Ctx& x, const Item& it, Prep p, const Box& b, ImageView* out, float* scale) {
  se_engine* e = x.e;
  const ImageView src = subView(x.frame, b.x0, b.y0, b.w, b.h);
  *scale = 1.f;
  int p2 = 0, p98 = 255;
  float mean = 128;
  if (p == Prep::Stretch || p == Prep::Clahe) cropStats(src, &p2, &p98, &mean);
  const double kpx = b.w * static_cast<double>(b.h) / 1000.0;
  const bool deadline = e->sched.hasDeadline();
  if (deadline && !e->sched.canAfford(e->cost.estimate(Stage::Preprocess, kpx) * (p == Prep::Upsample ? 2 : 1))) return false;
  const double t0 = schedNowMs();
  bool ok = false;
  switch (p) {
    case Prep::Stretch: {
      const int range = p98 - p2;
      if (!x.still && range >= 80 && mean >= 60) return false;  // normal contrast: a linear stretch changes nothing, CLAHE does
      if (range < 4) return false;
      ImageView dst = e->arena.allocImage(b.w, b.h);
      if (!dst.data) return false;
      uint8_t lut[256];
      stretchLut(static_cast<uint8_t>(p2), static_cast<uint8_t>(p98), lut);
      const bool dark = mean < 60;
      uint8_t g[256];
      if (dark) gammaLut(0.7f, g);
      for (int i = 0; i < 256; ++i) {
        int v = lut[i];
        if (dark) v = g[v];
        lut[i] = static_cast<uint8_t>((v * 235 + 127) / 255);  // keep paper below the glare threshold
      }
      applyLut(src, dst, lut);
      *out = dst;
      ok = true;
      break;
    }
    case Prep::Clahe: {
      if (!x.still && it.c128Anchored < kPrepMinAnchored && p98 - p2 >= 100) return false;
      ImageView dst = e->arena.allocImage(b.w, b.h);
      if (!dst.data) return false;
      ClaheParams cp;
      cp.tilesX = clampi(b.w / 32, 2, 8);
      cp.tilesY = clampi(b.h / 32, 2, 8);
      ok = claheLite(src, dst, e->arena, cp) == Status::Ok;
      if (ok) {  // same headroom as the stretch (autoGlare / masks see no fake saturation)
        uint8_t lut[256];
        for (int i = 0; i < 256; ++i) lut[i] = static_cast<uint8_t>((i * 235 + 127) / 255);
        applyLut(dst, dst, lut);
      }
      *out = dst;
      break;
    }
    case Prep::Sauvola20:
    case Prep::Sauvola34:
    case Prep::Sauvola50: {
      ImageView dst = e->arena.allocImage(b.w, b.h);
      if (!dst.data) return false;
      ThresholdParams tp;
      const float mod = it.c.moduleEstimatePx > 0 ? it.c.moduleEstimatePx : 4.f;
      tp.window = clampi(static_cast<int>(mod * 3.f) | 1, 7, 41);
      tp.k = p == Prep::Sauvola20 ? 0.2f : (p == Prep::Sauvola34 ? 0.34f : 0.5f);
      ok = sauvola(src, dst, tp, e->arena) == Status::Ok;
      if (ok) {  // binary 0/255 -> 20/220 so no module reads as glare
        uint8_t lut[256];
        for (int i = 0; i < 256; ++i) lut[i] = i >= 128 ? 220 : 20;
        applyLut(dst, dst, lut);
      }
      *out = dst;
      break;
    }
    case Prep::Upsample: {
      if (static_cast<double>(b.w) * b.h > 600.0 * 600.0) return false;  // only small ROIs
      ImageView dst = e->arena.allocImage(2 * b.w, 2 * b.h);
      if (!dst.data) return false;
      ok = upsample2xBicubic(src, dst, e->arena) == Status::Ok;
      *out = dst;
      *scale = 2.f;
      break;
    }
    case Prep::Deblur: {
      ImageView dst = e->arena.allocImage(b.w, b.h);
      if (!dst.data) return false;
      const float contrast = std::max(8.f, static_cast<float>(x.st.p98 - x.st.p2));
      const float nz = std::max(1.f, x.noiseFull);
      const float snr = clampf((contrast / nz) * (contrast / nz), 30.f, 1000.f);
      float hint = 1e30f;
      if (it.track >= 0) {
        const PointF v = e->tracker.at(it.track).velocity();
        if (std::fabs(v.x) + std::fabs(v.y) > 1.5f) {
          float a = std::atan2(v.y, v.x);
          if (a < 0) a += 3.14159265f;
          if (a >= 3.14159265f) a -= 3.14159265f;
          hint = a;
        }
      }
      const MotionPsf psf = estimateMotionPsf(src, e->arena, hint);
      if (!x.still && x.sharp01 >= kDeblurSharp && !movingTrack(x, it) &&
          (psf.lengthPx < kQ6MotionMinLen || psf.confidence < kQ6MotionMinConf))
        return false;
      if (psf.lengthPx >= 2.5f && psf.confidence > 0.2f)
        ok = wienerDeblur1D(src, dst, psf.angleRad, psf.lengthPx, snr, e->arena) == Status::Ok;
      else
        ok = gaussianDeblur(src, dst, 1.6f, snr, e->arena) == Status::Ok;
      *out = dst;
      break;
    }
    case Prep::Temporal: {
      if (it.track < 0) return false;
      const Track& t = e->tracker.at(it.track);
      ImageView frames[FrameHistory::kDepth + 1];
      PointF shifts[FrameHistory::kDepth + 1];
      int n = 0;
      frames[n] = src;
      shifts[n++] = PointF{};
      const PointF now = t.center();
      for (int i = 0; i < e->history.size() && n < FrameHistory::kDepth + 1; ++i) {
        if (!e->history.sameSize(i, x.fullW, x.fullH)) continue;
        PointF c;
        if (!t.centerAt(e->history.seq(i), &c)) continue;
        const ImageView hv = e->frames.view(e->history.slot(i), x.fullW, x.fullH);
        frames[n] = subView(subView(hv, x.ox, x.oy, x.frame.w, x.frame.h), b.x0, b.y0, b.w, b.h);
        shifts[n++] = PointF{c.x - now.x, c.y - now.y};
      }
      if (n < 3) return false;
      ImageView dst = e->arena.allocImage(b.w, b.h);
      if (!dst.data) return false;
      ok = temporalDenoise(frames, shifts, n, dst, e->arena) == Status::Ok;
      *out = dst;
      break;
    }
  }
  if (ok) e->cost.update(Stage::Preprocess, (schedNowMs() - t0) / (p == Prep::Upsample ? 2 : 1), kpx);
  return ok;
}

// 1D deblur on a rotated crop with the bars vertical (Wiener along the scan, i.e. along x).
bool c128DeblurRotated(Ctx& x, const Item& it, DecodeResult* r, bool* gs1, bool smooth = false) {
  se_engine* e = x.e;
  const geom::Homography H = geom::Homography::fromQuad(it.c.quad);
  if (!H.ok) return false;
  const float ax = 0.3f, by = 0.15f;
  const float len = geom::dist(it.c.quad.p[0], it.c.quad.p[1]), hgt = geom::dist(it.c.quad.p[0], it.c.quad.p[3]);
  if (len < 16 || hgt < 4) return false;
  Quad ext;
  ext.p[0] = H.map(-ax, -by);
  ext.p[1] = H.map(1 + ax, -by);
  ext.p[2] = H.map(1 + ax, 1 + by);
  ext.p[3] = H.map(-ax, 1 + by);
  const int outW = clampi(static_cast<int>(len * (1 + 2 * ax) + 0.5f), 32, 2048);
  const int outH = clampi(static_cast<int>(hgt * (1 + 2 * by) + 0.5f), 16, 96);
  const double kpx = outW * static_cast<double>(outH) / 1000.0;
  if (e->sched.hasDeadline() && !e->sched.canAfford(e->cost.estimate(Stage::Preprocess, kpx) * 3)) return false;
  const double t0 = schedNowMs();
  ImageView crop = e->arena.allocImage(outW, outH), dst = e->arena.allocImage(outW, outH);
  if (!crop.data || !dst.data || cropRotated(x.frame, ext, outW, outH, crop) != Status::Ok) return false;
  const float contrast = std::max(8.f, static_cast<float>(x.st.p98 - x.st.p2));
  const float nz = std::max(1.f, x.noiseFull);
  const float snr = clampf((contrast / nz) * (contrast / nz), 30.f, 1000.f);
  Status s;
  if (smooth) {  // low contrast: average along the bars instead of deblurring
    int sp2 = 0, sp98 = 255;
    float smean = 0;
    cropStats(crop, &sp2, &sp98, &smean);
    if (sp98 - sp2 >= 90) return false;  // normal contrast: nothing to gain
    s = smoothAlongBars(crop, dst, clampi(outH / 8, 2, 5), e->arena);
  } else {
    // average along the bars first: Wiener on a 1D smear is noise-limited (status/S8.md)
    ImageView sm = e->arena.allocImage(outW, outH);
    if (!sm.data || smoothAlongBars(crop, sm, clampi(outH / 8, 2, 5), e->arena) != Status::Ok) return false;
    const MotionPsf psf = estimateMotionPsf(sm, e->arena, 0.f);  // motion along the scan hurts 1D
    if (psf.lengthPx >= 2.5f && psf.confidence > 0.2f)
      s = wienerDeblur1D(sm, dst, 0.f, psf.lengthPx, snr, e->arena);
    else
      s = gaussianDeblur(sm, dst, 1.6f, snr, e->arena);
  }
  if (s != Status::Ok) return false;
  e->cost.update(Stage::Preprocess, (schedNowMs() - t0) / 3, kpx);
  Candidate c = it.c;
  const float sx = outW / (len * (1 + 2 * ax)), sy = outH / (hgt * (1 + 2 * by));
  const float u0 = ax / (1 + 2 * ax) * outW, u1 = (1 + ax) / (1 + 2 * ax) * outW;
  const float v0 = by / (1 + 2 * by) * outH, v1 = (1 + by) / (1 + 2 * by) * outH;
  c.quad.p[0] = {u0, v0};
  c.quad.p[1] = {u1, v0};
  c.quad.p[2] = {u1, v1};
  c.quad.p[3] = {u0, v1};
  c.angleRad = 0;
  c.moduleEstimatePx = it.c.moduleEstimatePx * sx;
  (void)sy;
  *r = runC128(x, dst, c, 0, nullptr, false, nullptr, gs1);
  if (r->status != Status::Ok && x.still) *r = runC128(x, dst, c, 1, nullptr, false, nullptr, gs1);
  // zxing on the processed crop (L): still mode only. Live, zxing misreads bad-checksum fakes on
  // smoothed / deblurred crops even with 3 lines (soak: 2 per 30k fake-code128 frames). Allocates:
  // only with the zxing fallback enabled.
  if (r->status != Status::Ok && x.zxingOn && x.still) {
    zx::Options o;
    o.symMask = SE_SYM_CODE128;
    o.tryHarder = x.still;
    o.maxSymbols = 1;
    if (!x.still) o.minLineCount = kZxingLiveMinLines;
    uint32_t fl = 0;
    if (zx::readBarcodes(dst, o, r, &fl, 1) > 0) {
      r->status = Status::Ok;
      r->confidence = 0.85f;
      if (gs1) *gs1 = (fl & zx::kFlagGs1) != 0;
    } else {
      r->status = Status::NotFound;
    }
  }
  if (r->status != Status::Ok) return false;
  for (int i = 0; i < 4; ++i) {
    const float u = r->quad.p[i].x / outW * (1 + 2 * ax) - ax, v = r->quad.p[i].y / outH * (1 + 2 * by) - by;
    r->quad.p[i] = H.map(u, v);
  }
  return true;
}

// zxing restricted to the candidate ROI.
bool zxingRoi(Ctx& x, const Item& it, DecodeResult* r, uint32_t* flags) {
  se_engine* e = x.e;
  const Box b = boxAround(x, it.c.quad, 0.25f, 16);
  const double kpx = b.w * static_cast<double>(b.h) / 1000.0;
  if (e->sched.hasDeadline() && !e->sched.canAfford(e->cost.estimate(Stage::ZxingRoi, kpx))) return false;
  zx::Options o;
  o.symMask = symMaskOfKind(it.c.kind) & x.symMask;
  if (!o.symMask) return false;
  o.tryHarder = x.still || e->cfg.try_harder != 0;
  o.tryRotate = o.tryHarder;
  o.tryInvert = x.still;
  o.maxSymbols = 1;
  if (!x.still) o.minLineCount = kZxingLiveMinLines;
  const double t0 = schedNowMs();
  x.flags |= SE_PIPE_ZXING_ROI;
  const int n = zx::readBarcodes(subView(x.frame, b.x0, b.y0, b.w, b.h), o, r, flags, 1);
  e->cost.update(Stage::ZxingRoi, schedNowMs() - t0, kpx);
  if (n <= 0) return false;
  for (int i = 0; i < 4; ++i) r->quad.p[i].x += static_cast<float>(b.x0), r->quad.p[i].y += static_cast<float>(b.y0);
  // Live Code 128: weak (2-frame confirm). zxing can misread a bad-checksum fake into a valid
  // checksum, the same text on 3 lines of one frame (soak seed 20261208, ~1 per 100k fake frames).
  r->confidence = (!x.still && r->symbology == Symbology::Code128) ? 0.65f : 0.85f;
  return true;
}

// Adds this frame's soft codewords to the track's fusion accumulator and tries a fused decode.
bool fuseQr(Ctx& x, Item& it, DecodeResult* r) {
  if (it.track < 0 || x.soft->version <= 0 || x.soft->version > kQrFusionMaxVersion) return false;
  Track& t = x.e->tracker.at(it.track);
  // one grid per frame, plus each clearly better one a later step finds (the mesh, after the flat grid failed)
  const bool newFrame = t.fusedSeq != x.seq;
  if (!newFrame && x.soft->quality < 1.1f * t.fusedQuality) return false;
  t.fusedSeq = x.seq;
  t.fusedQuality = x.soft->quality;
  t.fusion.add(*x.soft, newFrame);
  if (t.fusion.frames() < 2) return false;
  x.flags |= SE_PIPE_FUSION;
  QrOptions o;
  *r = t.fusion.tryDecode(o);
  if (r->status != Status::Ok) return false;
  r->quad = x.soft->quad;
  r->confidence = std::min(r->confidence, 0.9f);
  return true;
}

// Level-1 resume slot of a tracked live item (null: still image / untracked). A slot belongs to one
// track id; progress older than kC1ResumeFrames frames is dropped.
C1Resume* c1Slot(const Ctx& x, const Item& it) {
  if (x.still || !x.useTracker || it.track < 0 || it.cls != 1 || !x.e->sched.hasDeadline()) return nullptr;
  C1Resume& s = x.e->c1Resume[it.track];
  const int id = x.e->tracker.at(it.track).id;
  if (s.trackId != id || x.seq - s.seq > kC1ResumeFrames) s.rs.reset(), s.trackId = id;
  return &s;
}

// Cross-frame Code 128 vote slot of a tracked live item (null: still / untracked). Votes older than
// kC1ResumeFrames frames or of another track id are dropped (agent W).
Code128Accum* c128AccSlot(const Ctx& x, const Item& it) {
  if (x.still || !x.useTracker || it.track < 0 || it.cls != 1) return nullptr;
  C128Acc& s = x.e->c128Acc[it.track];
  const int id = x.e->tracker.at(it.track).id;
  if (s.trackId != id || x.seq - s.seq > kC1ResumeFrames) s.acc.reset(), s.trackId = id;
  s.seq = x.seq;
  return &s.acc;
}

// Unfinished chunked level 1 on this item's track.
bool c1Pending(const Ctx& x, const Item& it) {
  if (x.still || !x.useTracker || it.track < 0 || it.cls != 1) return false;
  const C1Resume& s = x.e->c1Resume[it.track];
  return s.rs.pending() && s.trackId == x.e->tracker.at(it.track).id && x.seq - s.seq <= kC1ResumeFrames;
}

// Runs one step. Returns true on a decode (r, source, flags filled). *applied = false if the step
// did not apply to this item/frame (no cost).
bool runStep(Ctx& x, Item& it, int step, DecodeResult* r, int* source, uint32_t* flags, bool* applied) {
  se_engine* e = x.e;
  *applied = true;
  *flags = 0;
  *source = kSrcRaw;
  bool gs1 = false;
  r->status = Status::NotFound;
  auto finish1D = [&](bool ok) {
    if (ok && gs1) *flags |= zx::kFlagGs1;
    return ok;
  };
  const float mod = it.c.moduleEstimatePx;
  switch (step) {
    case kC0Raw: {
      Code128Info info;
      *r = runC128(x, x.frame, it.c, 0, glareFor(x), true, &info, &gs1, false, nullptr, c128AccSlot(x, it));
      it.c128LinesTried = info.linesTried;
      it.c128L1Worth = estimateLevel1Worth(info);
      it.c128Anchored = info.bestAnchored;
      if (!x.still && it.track >= 0) x.e->tracker.at(it.track).c128Partial = info.bestAnchored;
      it.c128EdgeDensity = info.edgeDensity;
      it.c128Module = info.moduleMeasuredPx;
      // light-on-dark: edges seen but no start/stop anchor -> same L0 with the profile negated
      // (one L0 failure costs ~0.5 ms; blurred normal codes have density < ~0.6, status/J.md)
      if (r->status != Status::Ok && r->status != Status::OutOfBudget && info.linesTried > 0 &&
          info.bestAnchored < 2 && info.edgeDensity >= kInvertedMinDensity) {
        Code128Info inv;
        const DecodeResult ri = runC128(x, x.frame, it.c, 0, glareFor(x), true, &inv, &gs1, true);
        if (ri.status == Status::Ok) {
          *r = ri;
          *flags |= zx::kFlagInverted;
          return finish1D(true);
        }
      }
      return finish1D(r->status == Status::Ok);
    }
    case kC1Blur: {
      // live + tracked: chunked; a deadline cut keeps the progress for the next frame (same track)
      C1Resume* slot = c1Slot(x, it);
      Code128Info info;
      // still, full-res fallback candidate: decoder level 2 (2-scale edge lines + the model-based stage).
      // Small sheared blurred codes found only at full res read there (Hard_angle f49, status/S2.md);
      // fallback items exist only on frames > 960 px wide, so the quick suite (640x480) never pays for it
      const int lv = x.still && it.fromFallback ? 2 : 1;
      *r = runC128(x, x.frame, it.c, lv, glareFor(x), true, &info, &gs1, false, slot ? &slot->rs : nullptr);
      if (slot) slot->seq = x.seq;
      if (info.suspended || info.resumedFrom > 0) x.flags |= SE_PIPE_C1_CHUNKED;
      if (g_prof.verbose)
        std::fprintf(stderr, "seq %u L1 track %d status %d resumed %d suspended %d tmplLines %d c %.1f,%.1f a %.3f ml %d\n",
                     x.seq, it.track, static_cast<int>(r->status), info.resumedFrom, info.suspended, info.templateLines,
                     0.25f * (it.c.quad.p[0].x + it.c.quad.p[1].x + it.c.quad.p[2].x + it.c.quad.p[3].x),
                     0.25f * (it.c.quad.p[0].y + it.c.quad.p[1].y + it.c.quad.p[2].y + it.c.quad.p[3].y), it.c.angleRad,
                     it.fromMl);
      return finish1D(r->status == Status::Ok);
    }
    case kC6Deblur:
      *source = kSrcCrop;
      return finish1D(c128DeblurRotated(x, it, r, &gs1));
    case kC2Stretch:
      // low-contrast codes: smoothing along the bars on a rotated crop first (L), then the stretch crop
      if (c128DeblurRotated(x, it, r, &gs1, true)) {
        *source = kSrcCrop;
        return finish1D(true);
      }
      [[fallthrough]];
    case kC3Clahe:
    case kC4Sauvola:
    case kC5Upsample:
    case kC7Temporal: {
      const Prep p = step == kC2Stretch ? Prep::Stretch
                     : step == kC3Clahe ? Prep::Clahe
                     : step == kC4Sauvola ? Prep::Sauvola34
                     : step == kC5Upsample ? Prep::Upsample : Prep::Temporal;
      const Box b = cropBoxFor(x, it);
      ImageView img;
      float s = 1;
      ArenaScope scope(e->arena);
      if (!prepCrop(x, it, p, b, &img, &s)) {
        *applied = false;
        return false;
      }
      *source = step == kC7Temporal ? kSrcTemporal : kSrcCrop;
      *r = runC128(x, img, candInCrop(it.c, b, s), 0, nullptr, false, nullptr, &gs1);
      if (r->status != Status::Ok) return false;
      resultFromCrop(*r, b, s);
      return finish1D(true);
    }
    case kQ0Raw:
    case kQ1Effort1:
    case kQMlQuad: {
      const int effort = step == kQ0Raw ? 0 : (step == kQ1Effort1 ? 1 : 2);
      x.soft->version = 0;
      *r = runQr(x, it, x.frame, it.c, effort, glareFor(x), true, x.soft);
      if (r->status == Status::Ok) return true;
      if (r->status == Status::OutOfBudget) return false;
      // whole-frame look-alike (no format information): effort 1 (5 ms) only every 3rd frame, from its 2nd on
      if (it.fullQr && step == kQ0Raw && x.soft->version == 0 && (it.track < 0 || e->tracker.at(it.track).hits % 3 != 2)) it.nSteps = 1;
      DecodeResult fr;
      if (fuseQr(x, it, &fr)) {
        *r = fr;
        *source = kSrcFusion;
        return true;
      }
      return false;
    }
    case kQ2Stretch:
    case kQ3Clahe:
    case kQ4Sauvola20:
    case kQ4Sauvola34:
    case kQ4Sauvola50:
    case kQ5Upsample:
    case kQ6Deblur:
    case kQ7Temporal: {
      const Prep p = step == kQ2Stretch ? Prep::Stretch
                     : step == kQ3Clahe ? Prep::Clahe
                     : step == kQ4Sauvola20 ? Prep::Sauvola20
                     : step == kQ4Sauvola34 ? Prep::Sauvola34
                     : step == kQ4Sauvola50 ? Prep::Sauvola50
                     : step == kQ5Upsample ? Prep::Upsample
                     : step == kQ6Deblur ? Prep::Deblur : Prep::Temporal;
      const Box b = cropBoxFor(x, it);
      ImageView img;
      float s = 1;
      ArenaScope scope(e->arena);
      if (!prepCrop(x, it, p, b, &img, &s)) {
        *applied = false;
        return false;
      }
      *source = step == kQ7Temporal ? kSrcTemporal : kSrcCrop;
      const int effort = (step == kQ5Upsample || step == kQ6Deblur || it.fromMl) ? (it.fromMl ? 2 : 1) : 0;
      *r = runQr(x, it, img, candInCrop(it.c, b, s), effort, nullptr, false, nullptr);
      if (r->status != Status::Ok && step == kQ6Deblur) {
        // The blurred-frame candidate is often off: re-find the finders on the deblurred crop. Best candidate
        // only: quick suite, 36/36 re-find reads came from it; the others cost half the re-find time
        // (each effort-1 miss can run the warp mesh: glare-small p95, agent P)
        const size_t bytes = localizeQRScratchBytes(img.w, img.h);
        uint8_t* scr = static_cast<uint8_t*>(e->arena.alloc(bytes));
        Candidate tmp[1];
        const int n = scr ? localizeQR(img, 1.f, tmp, 1, scr, bytes) : 0;
        if (n > 0) *r = runQr(x, it, img, tmp[0], 1, nullptr, false, nullptr);
      }
      if (r->status != Status::Ok) return false;
      resultFromCrop(*r, b, s);
      return true;
    }
    case kZxingRoi:
      *source = kSrcZxingRoi;
      if (!zxingRoi(x, it, r, flags)) {
        return false;
      }
      return true;
    default:
      break;
  }
  (void)mod;
  *applied = false;
  return false;
}

// Whether `step` applies to the item in this frame (cheap checks only; prepCrop does the rest).
bool enabled(const Ctx& x, const Item& it, int step) {
  if (kStepLevel[step] > x.maxLevel) return false;
  if (is1DStep(step) && !(x.symMask & SE_SYM_CODE128)) return false;
  if (isQrStep(step) && !(x.symMask & SE_SYM_QR)) return false;
  const float mod = it.c.moduleEstimatePx;
  const Track* t = it.track >= 0 ? &x.e->tracker.at(it.track) : nullptr;
  switch (step) {
    case kC1Blur:
      // heavy-blur stage (3-8 ms): when L0 anchored nothing (blur), or on a blurry frame / still image.
      // Skipped on sharp frames where L0 anchored lines (glare / damage: L1 cannot help).
      if (c1Pending(x, it)) return true;  // chunked level 1 in progress on this track: continue it
      if (!x.still && !x.e->sched.allowC128Level1(it.c128L1Worth, x.e->stepCost[kC1Blur])) return false;
      if (x.still || x.sharp01 < kBlurSharp) return true;
      if (it.c128LinesTried >= 0 && it.c128LinesTried <= 4) return true;  // nothing anchored: blur
      // anchored lines but no read: glare/damage on a sharp frame -> L1 cannot help
      return x.sharp01 < 0.6f && x.st.saturatedRatio < 0.002f;
    case kC4Sauvola:
      return x.still || x.st.saturatedRatio > 0.001f;
    case kC5Upsample:
      if (it.c128Module >= kC5MaxMeasuredModule) return false;
      return mod > 0 ? mod < kC5MaxModule : x.still;
    case kQ5Upsample:
      return mod > 0 ? mod < (x.still ? kQ5MaxModuleStill : 2.5f) : x.still;
    case kC6Deblur:
    case kQ6Deblur:  // QR above kDeblurSharp: prepCrop then asks for a clear motion PSF
      return x.still || x.sharp01 < (step == kQ6Deblur ? kQ6MotionSharp : kDeblurSharp) || movingTrack(x, it);
    case kC7Temporal:
    case kQ7Temporal: {
      if (x.still || !t || x.e->history.size() < 2 || x.noiseFull < 6.f) return false;
      const PointF v = t->velocity();
      return std::fabs(v.x) + std::fabs(v.y) < 1.5f;
    }
    case kQ4Sauvola20:
    case kQ4Sauvola34:
    case kQ4Sauvola50:  // live: one window per frame, rotating (status/Q.md R3)
      return x.still || step - kQ4Sauvola20 == static_cast<int>(x.seq % 3);
    case kQMlQuad:
      return it.fromMl;
    case kZxingRoi:
      return x.zxingOn;
    default:
      return true;
  }
}

// ---- results -----------------------------------------------------------------------------------
bool emit(Ctx& x, const DecodeResult& r, int trackIdx, int level, int source, uint32_t flags) {
  se_engine* e = x.e;
  if (e->resultCount >= e->cfg.max_results) return false;
  // never two results with the same text in one call
  for (int i = 0; i < e->resultCount; ++i)
    if (e->results[i].symbology == static_cast<int32_t>(r.symbology) && e->results[i].text_len == r.textLen &&
        std::memcmp(e->results[i].text, r.text, static_cast<size_t>(r.textLen)) == 0)
      return false;
  if (g_prof.verbose)
    std::fprintf(stderr, "emit sym %d len %d level %d source %d conf %.2f\n", static_cast<int>(r.symbology), r.textLen, level,
                 source, r.confidence);
  se_result& o = e->results[e->resultCount++];
  o.symbology = static_cast<int32_t>(r.symbology);
  o.text_len = r.textLen;
  for (int k = 0; k < 4; ++k) {
    o.quad[2 * k] = r.quad.p[k].x + static_cast<float>(x.ox);
    o.quad[2 * k + 1] = r.quad.p[k].y + static_cast<float>(x.oy);
  }
  o.confidence = clampf(r.confidence > 0 ? r.confidence : 0.8f, 0.f, 1.f);
  o.track_id = trackIdx >= 0 ? e->tracker.at(trackIdx).id : -1;
  o.status = static_cast<int32_t>(Status::Ok);
  o.flags = static_cast<int32_t>(flags);
  o.level = level;
  o.source = source;
  std::memcpy(o.text, r.text, static_cast<size_t>(r.textLen));
  o.text[r.textLen] = 0;
  return true;
}

// Weak Code 128 read (live): true if the same text was read on the same track in one of the last
// kWeakFrames frames; else remembers it (oldest slot replaced) and returns false.
bool weakConfirmed(Ctx& x, const DecodeResult& r, int32_t trackId) {
  se_engine* e = x.e;
  WeakRead* slot = nullptr;
  for (WeakRead& w : e->weak) {
    const bool live = w.seq != 0 && w.seq < x.seq && x.seq - w.seq <= kWeakFrames;
    if (live && w.trackId == trackId && w.len == r.textLen && std::memcmp(w.text, r.text, static_cast<size_t>(r.textLen)) == 0)
      return true;
    if (w.seq == x.seq && w.trackId == trackId && w.len == r.textLen &&
        std::memcmp(w.text, r.text, static_cast<size_t>(r.textLen)) == 0)
      return false;  // already pending from this frame
    if (!slot || w.seq < slot->seq) slot = &w;
  }
  slot->seq = x.seq;
  slot->trackId = trackId;
  slot->len = r.textLen;
  std::memcpy(slot->text, r.text, static_cast<size_t>(r.textLen));
  return false;
}

// Confirmation (docs/04 §8). Returns 1 = emitted, 0 = valid but suppressed, -1 = rejected,
// -2 = weak Code 128 read pending a second frame (live only).
int confirm(Ctx& x, const DecodeResult& r, int trackIdx, int level, int source, uint32_t flags) {
  se_engine* e = x.e;
  if (!(x.symMask & (r.symbology == Symbology::QR ? SE_SYM_QR : SE_SYM_CODE128))) return -1;
  if (r.textLen < 0 || r.textLen >= kMaxTextBytes) return -1;
  ConfirmConfig cc;
  cc.minLenQr = e->cfg.min_len_qr;
  cc.minLenCode128 = e->cfg.min_len_code128;
  cc.cooldownMs = x.still ? -1.0 : (e->cfg.duplicate_cooldown_ms < 0 ? -1.0 : static_cast<double>(e->cfg.duplicate_cooldown_ms));
  Track* t = trackIdx >= 0 ? &e->tracker.at(trackIdx) : nullptr;
  if (!x.still && r.symbology == Symbology::Code128 && r.confidence < kWeakConf && !weakConfirmed(x, r, t ? t->id : -1))
    return -2;
  Confirmer::Verdict v;
  if (x.still) {
    static Confirmer stillConfirmer;  // stateless in continuous mode
    v = stillConfirmer.check(r, x.ts, cc, nullptr);
  } else {
    v = e->confirmer.check(r, x.ts, cc, t);
  }
  if (v == Confirmer::Verdict::Rejected) return -1;
  if (v == Confirmer::Verdict::Suppressed) return 0;
  return emit(x, r, trackIdx, level, source, flags) ? 1 : 0;
}

// ---- work queue ------------------------------------------------------------------------------
// Sharp live frame: the heavy-blur stage waits for the contrast steps and for every QR's effort 1. It took 5-22 ms per
// frame on the recorded clips (all sharp) without a read, and pushed the steps that do read past the budget.
bool lateBlur(const Ctx& x) { return !x.still && x.sharp01 >= kLateBlurSharp; }

int stepLevel(const Ctx& x, const Item& it, int step) {
  if (step == kC1Blur && lateBlur(x)) return kLateBlurLevel;
  if (step == kC3Clahe && !x.still && it.c128Anchored >= kPrepMinAnchored) return 1;  // worn label: reads right after level 0
  return kStepLevel[step];
}

void pushItem(Ctx& x, int idx, int pos) {
  const Item& it = x.e->items[idx];
  if (pos >= it.nSteps) return;
  x.queue.push({workPriority(it.cls, stepLevel(x, it, it.steps[pos]), it.c.score), static_cast<int16_t>(idx), static_cast<int16_t>(pos)});
}

void buildSteps(const Ctx& x, Item& it) {
  it.nSteps = 0;
  if (it.c.kind != CandidateKind::Matrix2D)
    for (int8_t s : lateBlur(x) ? kSteps1DSharp : kSteps1D) it.steps[it.nSteps++] = s;
  if (it.c.kind != CandidateKind::Linear1D) {
    if (it.c.kind == CandidateKind::Unknown) {  // both kinds: keep level order
      int8_t merged[kMaxSteps];
      int n = 0, a = 0, b = 0;
      const int na = it.nSteps, nb = static_cast<int>(sizeof kSteps2D);
      while ((a < na || b < nb) && n < kMaxSteps) {
        if (b >= nb || (a < na && kStepLevel[it.steps[a]] <= kStepLevel[kSteps2D[b]])) merged[n++] = it.steps[a++];
        else merged[n++] = kSteps2D[b++];
      }
      std::memcpy(it.steps, merged, static_cast<size_t>(n));
      it.nSteps = n;
    } else {
      for (int8_t s : kSteps2D) it.steps[it.nSteps++] = s;
    }
  }
}

// levelLimit: stop (leaving the rest queued) once the next step is above this level.
void runQueue(Ctx& x, int levelLimit = 99) {
  se_engine* e = x.e;
  WorkItem w;
  while (!x.stop && x.queue.pop(&w)) {
    Item& it = e->items[w.item];
    if (it.decoded) continue;
    if (w.pos < it.nSteps && kStepLevel[it.steps[w.pos]] > levelLimit) {
      x.queue.push(w);
      break;
    }
    if (e->sched.hasDeadline() && e->sched.expired()) {
      x.queue.push(w);
      x.flags |= SE_PIPE_DEADLINE_HIT;
      break;
    }
    int pos = w.pos;
    while (pos < it.nSteps && !enabled(x, it, it.steps[pos])) ++pos;
    if (pos >= it.nSteps) {
      if (it.track >= 0 && it.cls == 1) e->tracker.at(it.track).resumePos = 0;
      continue;
    }
    if (pos != w.pos) {  // re-queue at the real level of the next applicable step
      pushItem(x, w.item, pos);
      continue;
    }
    const int step = it.steps[pos];
    // cost gate for the expensive non-interruptible steps
    // (unknown cost: needs 3 ms; known: the EMA cost must fit)
    // (chunked Code 128 level 1: one chunk + the edge line must fit)
    const bool c1Chunked = step == kC1Blur && x.useTracker && it.track >= 0 && it.cls == 1;
    if (e->sched.hasDeadline() && !interruptible(step) &&
        e->sched.timeLeft() < (c1Chunked ? kC1MinMs
                                         : (e->stepCost[step] > 0 ? std::min(e->stepCost[step], 12.f) : 3.f))) {
      pushItem(x, w.item, pos + 1);
      continue;
    }
    DecodeResult* r = &e->scratchResults[0];
    int source = 0;
    uint32_t flags = 0;
    bool applied = true;
    const double t0 = schedNowMs();
    bool ok = runStep(x, it, step, r, &source, &flags, &applied);
    if (applied) {
      const float ms = static_cast<float>(schedNowMs() - t0);
      if (g_prof.on) g_prof.ms[step] += ms, ++g_prof.calls[step], g_prof.hits[step] += ok;
      if (g_prof.verbose)
        std::fprintf(stderr, "seq %u step %s item %d cls %d score %.2f ms %.2f ok %d t %.1f\n", x.seq, kStepName[step], w.item,
                     it.cls, it.c.score, ms, ok, schedNowMs() - e->sched.startMs());
      float& c = e->stepCost[step];
      // a cut-off call is not the step's cost (chunked level 1 ends at the deadline)
      if (r->status != Status::OutOfBudget || step != kC1Blur)
        c = c <= 0 ? ms : (ms > c ? 0.5f * c + 0.5f * ms : 0.9f * c + 0.1f * ms);
      ++x.steps;
    }
    // false-read guard: synthetic preprocessing (deblur ringing, binarization) can fake bar patterns;
    // a Code 128 read from a crop needs >= 2 agreeing scanlines or a strict line (confidence >= 0.7)
    if (ok && r->symbology == Symbology::Code128 && (source == kSrcCrop || source == kSrcTemporal) && r->confidence < 0.7f)
      ok = false;
    if (ok) {
      int level = kStepLevel[step];
      if (source == kSrcFusion) level = 6;
      const int v = confirm(x, *r, it.track, level, source, flags);
      it.decoded = true;
      if (v == -2) continue;  // weak read pending: the next frame's candidate on this track confirms it
      if (v >= 0) {
        if (it.track >= 0) {
          Track& t = e->tracker.at(it.track);
          e->tracker.correctDecoded(it.track, r->quad);
          t.lastDecodedStep = step;
          t.lastDecodedLevel = level;
          t.resumePos = 0;
          if (source == kSrcFusion) t.lastDecodedStep = kQ0Raw;
        }
        if (v == 1) ++x.found;
        if (x.found >= e->cfg.max_results || v == 0) x.stop = true;  // single-code mode
      }
      continue;
    }
    if (r->status == Status::OutOfBudget) {
      x.queue.push(w);
      x.flags |= SE_PIPE_DEADLINE_HIT;
      break;
    }
    pushItem(x, w.item, pos + 1);
  }
  // resumable cascade: remember where each cut-off track item stopped
  if (x.useTracker)
    for (int i = 0; i < x.queue.size(); ++i) {
      const WorkItem& q = x.queue.at(i);
      const Item& it = e->items[q.item];
      if (it.track < 0 || it.decoded || it.cls != 1) continue;
      Track& t = e->tracker.at(it.track);
      if (!it.fromMl && !it.first && (it.steps[q.pos] == kQ0Raw || it.steps[q.pos] == kQ1Effort1)) t.qrFirst = true;
      if (t.resumeSeq != x.seq || q.pos < t.resumePos) t.resumePos = q.pos;
      t.resumeSeq = x.seq;
    }
}

// ---- localization -----------------------------------------------------------------------------
struct CandSet {
  Candidate c[kMaxCands];
  bool ml[kMaxCands];
  int n = 0;
  int mlBoosted = 0;
  void add(const Candidate& k, bool fromMl) {
    if (n < kMaxCands) c[n] = k, ml[n++] = fromMl;
  }
};

// Code 128 fallback dedupe helpers (agent W): scan directions within 10 deg (mod pi); point inside a
// 1D candidate's oriented rect (from its quad, the scan direction = angleRad).
bool c128SameDirection(float a, float b) {
  float d = std::fmod(std::fabs(a - b), 3.14159265f);
  if (d > 1.5707963f) d = 3.14159265f - d;
  return d < 0.1745f;
}
bool c128RectContains(const Candidate& k, PointF p) {
  const PointF c = quadCenter(k.quad);
  const float dx = std::cos(k.angleRad), dy = std::sin(k.angleRad);
  float ulo = 1e30f, uhi = -1e30f, vlo = 1e30f, vhi = -1e30f;
  for (const PointF& q : k.quad.p) {
    const float u = (q.x - c.x) * dx + (q.y - c.y) * dy, v = -(q.x - c.x) * dy + (q.y - c.y) * dx;
    ulo = std::min(ulo, u), uhi = std::max(uhi, u), vlo = std::min(vlo, v), vhi = std::max(vhi, v);
  }
  const float u = (p.x - c.x) * dx + (p.y - c.y) * dy, v = -(p.x - c.x) * dy + (p.y - c.y) * dx;
  return u > ulo && u < uhi && v > vlo && v < vhi;
}

// Fallback localizers (phase 3, after the main cascade read nothing), status/H.md §3:
//  - Code 128 at full resolution when the frame was localized on the 1/2 downsample (small modules
//    vanish there); candidates that coincide with an earlier one are dropped.
//  - QR finder on 2x bicubic upsampled ML 2D ROIs (small modules < ~2 px).
int localizeFallback(Ctx& x, CandSet* out, bool do1d, bool doQr) {
  se_engine* e = x.e;
  Arena& A = e->arena;
  Scheduler& S = e->sched;
  const bool dl = S.hasDeadline();
  const int before = out->n;
  Candidate tmp[8];
  if (do1d && (x.symMask & SE_SYM_CODE128) && x.locScale > 1) {
    const double kpx = x.frame.w * static_cast<double>(x.frame.h) / 1000.0;
    if (!dl || S.canAfford(e->cost.estimate(Stage::LocLinear, kpx))) {
      ArenaScope sc(A);
      const size_t bytes = localizeLinearScratchBytes(x.frame.w, x.frame.h);
      uint8_t* scr = static_cast<uint8_t*>(A.alloc(bytes));
      if (scr) {
        const double t0 = schedNowMs();
        // noise: the 1/2 localizer's value (noiseFull / 2). noiseFull assumes white noise (4x4 box / 4);
        // denoised phone frames have correlated noise, ~3-8x lower at full res: with noiseFull the
        // energy gate dropped real short-bar codes (agent W, Hard_angle clip)
        const int n = localizeLinear(x.frame, 1.f, 0.5f * x.noiseFull, tmp, 8, scr, bytes);
        e->cost.update(Stage::LocLinear, schedNowMs() - t0, kpx);
        if (g_prof.verbose)
          std::fprintf(stderr, "seq %u fallback loc noise %.2f n %d ms %.2f t %.1f\n", x.seq, x.noiseFull, n, schedNowMs() - t0,
                       schedNowMs() - S.startMs());
        for (int i = 0; i < n; ++i) {
          const PointF c = quadCenter(tmp[i].quad);
          bool dup = false;
          for (int k = 0; k < before && !dup; ++k) {
            if (out->c[k].kind != CandidateKind::Linear1D) continue;
            const PointF d = quadCenter(out->c[k].quad);
            dup = std::hypot(c.x - d.x, c.y - d.y) < 12.f &&
                  std::fabs(tmp[i].moduleEstimatePx - out->c[k].moduleEstimatePx) < 1.f;
            // same structure seen at 1/2 (e.g. a text block): centre inside that candidate's rect, same
            // direction. Only 2 fallback candidates get decoded: keep the slots for new ones (agent W)
            if (!dup && c128SameDirection(out->c[k].angleRad, tmp[i].angleRad))
              dup = c128RectContains(out->c[k], c);
          }
          if (!dup) out->add(tmp[i], false);
        }
      }
    }
  }
  if (doQr && (x.symMask & SE_SYM_QR)) {
    for (int r = 0; r < x.nMl2d; ++r) {
      float x0, y0, x1, y1;
      quadBounds(x.ml2d[r].quad, &x0, &y0, &x1, &y1);
      const float side = std::max(x1 - x0, y1 - y0);
      if (side > kRoiUpMaxSide || side < 8.f) continue;
      const float pad = std::max(16.f, kRoiUpPad * side);
      const int w2 = 2 * static_cast<int>(x1 - x0 + 2 * pad + 2), h2 = 2 * static_cast<int>(y1 - y0 + 2 * pad + 2);
      const double kpx = w2 * static_cast<double>(h2) / 1000.0;
      if (dl && !S.canAfford(1.3 * e->cost.estimate(Stage::LocQr, kpx))) continue;  // +upsample
      ArenaScope sc(A);
      const size_t bytes = localizeQRScratchBytes(w2, h2);
      uint8_t* scr = static_cast<uint8_t*>(A.alloc(bytes));
      if (!scr) continue;
      const int n = localizeQRInRois(x.frame, 1.f, &x.ml2d[r], 1, tmp, 6, scr, bytes, kRoiUpPad, &A);
      for (int i = 0; i < n; ++i) {
        bool dup = false;
        for (int k = 0; k < out->n && !dup; ++k)
          dup = out->c[k].kind == CandidateKind::Matrix2D && quadIoU(out->c[k].quad, tmp[i].quad) > 0.5f;
        if (!dup) out->add(tmp[i], false);
      }
    }
  }
  return out->n;
}

// QR finder on `img` (a view of the frame or of the localizer image), merged into `out`. thinInk: see localizeQR.
void findQr(Ctx& x, CandSet* out, const ImageView& img, float scale, float offX, float offY, bool thinInk = false) {
  se_engine* e = x.e;
  const double kpx = img.w * static_cast<double>(img.h) / 1000.0;
  if (e->sched.hasDeadline() && !e->sched.canAfford(e->cost.estimate(Stage::LocQr, kpx))) return;
  ArenaScope sc(e->arena);
  const size_t bytes = localizeQRScratchBytes(img.w, img.h);
  uint8_t* scr = static_cast<uint8_t*>(e->arena.alloc(bytes));
  if (!scr) return;
  Candidate tmp[6];
  const double t0 = schedNowMs();
  const int n = localizeQR(img, scale, tmp, 6, scr, bytes, -1, thinInk);
  e->cost.update(Stage::LocQr, schedNowMs() - t0, kpx);
  for (int i = 0; i < n; ++i) {
    Candidate c = tmp[i];
    c.quad = geom::translate(c.quad, offX, offY);
    bool dup = false;
    for (int k = 0; k < out->n && !dup; ++k)
      dup = out->c[k].kind == CandidateKind::Matrix2D && quadIoU(out->c[k].quad, c.quad) > 0.5f;
    if (!dup) out->add(c, false);
  }
}

// phase 0 = live (everything), 1 = still pass A (classic localizers on the whole frame),
// 2 = still pass B (ML + full-res QR finder on the ML ROIs, merged into the pass-A set),
// 3 = fallback localizers (localizeFallback), 4 = only its full-res Code 128 part, 5 = only its QR part,
// 6 = QR finder on the whole localizer image.
int localize(Ctx& x, CandSet* out, int phase) {
  if (phase == 6) {
    findQr(x, out, x.loc, x.locScale, 0, 0, true);
    return out->n;
  }
  if (phase >= 3) return localizeFallback(x, out, phase != 5, phase != 4);
  se_engine* e = x.e;
  Arena& A = e->arena;
  Scheduler& S = e->sched;
  const bool dl = S.hasDeadline();
  Candidate tmp[16];
  // ML localizer (160x120): every frame without tracks, else every 3rd
  Candidate ml[8];
  int nMl = 0;
  const bool mlOn = !(e->cfg.engine_flags & SE_ENGINE_NO_ML) && x.frame.w >= ml::kInW && x.frame.h >= ml::kInH;
  if (mlOn && phase != 1 && (x.still || e->tracker.liveWithHits() == 0 || x.seq % 3 == 0) &&
      (!dl || S.canAfford(e->cost.estimate(Stage::Ml) + 0.5))) {
    ArenaScope sc(A);
    ImageView in = A.allocImage(ml::kInW, ml::kInH);
    const size_t bytes = ml::localizerScratchBytes();
    uint8_t* scr = static_cast<uint8_t*>(A.alloc(bytes));
    if (in.data && scr && downsampleTo(x.frame, in) == Status::Ok) {
      const double t0 = schedNowMs();
      nMl = ml::runLocalizer(in, static_cast<float>(x.frame.w) / ml::kInW, static_cast<float>(x.frame.h) / ml::kInH, ml, 8, scr, bytes);
      e->cost.update(Stage::Ml, schedNowMs() - t0);
      if (nMl < 0) nMl = 0;
      x.flags |= SE_PIPE_ML_RAN;
      x.nMl2d = 0;
      for (int i = 0; i < nMl && x.nMl2d < kMaxMlRois; ++i)
        if (ml[i].kind == CandidateKind::Matrix2D) x.ml2d[x.nMl2d++] = ml[i];
    }
  }
  // classic 1D finder on the 1/2 downsample (or the frame itself when it is small)
  if ((x.symMask & SE_SYM_CODE128) && phase != 2) {
    const double kpx = x.loc.w * static_cast<double>(x.loc.h) / 1000.0;
    if (!dl || S.canAfford(e->cost.estimate(Stage::LocLinear, kpx))) {
      ArenaScope sc(A);
      const size_t bytes = localizeLinearScratchBytes(x.loc.w, x.loc.h);
      uint8_t* scr = static_cast<uint8_t*>(A.alloc(bytes));
      if (scr) {
        const double t0 = schedNowMs();
        const float noiseLoc = x.st.noiseSigma * 4.f / x.locScale;
        const int n = localizeLinear(x.loc, x.locScale, noiseLoc, tmp, 8, scr, bytes);
        e->cost.update(Stage::LocLinear, schedNowMs() - t0, kpx);
        for (int i = 0; i < n; ++i) out->add(tmp[i], false);
      }
    }
  }
  // QR finder: full localizer image in still mode / without ML; else on the ML 2D ROIs (+2x margin)
  if (x.symMask & SE_SYM_QR) {
    auto runQrFinder = [&](const ImageView& img, float scale, float offX, float offY) { findQr(x, out, img, scale, offX, offY); };
    if (phase == 1 || (phase == 0 && !mlOn)) {
      runQrFinder(x.loc, x.locScale, 0, 0);
    }
    if (phase == 0 || (phase == 2 && x.locScale > 1)) {  // ROIs at full resolution (small modules)
      int nRoi = 0;
      for (int i = 0; i < nMl && nRoi < kMaxMlRois; ++i) {
        if (ml[i].kind != CandidateKind::Matrix2D) continue;
        float x0, y0, x1, y1;
        quadBounds(ml[i].quad, &x0, &y0, &x1, &y1);
        const float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
        const float hw = std::max(x1 - x0, 32.f), hh = std::max(y1 - y0, 32.f);  // 2x box = +-1 half extent each side
        const int bx0 = clampi(static_cast<int>(cx - hw), 0, x.frame.w - 1), by0 = clampi(static_cast<int>(cy - hh), 0, x.frame.h - 1);
        const int bx1 = clampi(static_cast<int>(cx + hw), bx0 + 1, x.frame.w), by1 = clampi(static_cast<int>(cy + hh), by0 + 1, x.frame.h);
        if (bx1 - bx0 < 21 || by1 - by0 < 21) continue;
        ++nRoi;
        if (static_cast<double>(bx1 - bx0) * (by1 - by0) <= 360000.0 || x.locScale <= 1) {
          runQrFinder(subView(x.frame, bx0, by0, bx1 - bx0, by1 - by0), 1.f, static_cast<float>(bx0), static_cast<float>(by0));
        } else {
          const int lx0 = static_cast<int>(bx0 / x.locScale), ly0 = static_cast<int>(by0 / x.locScale);
          const int lw = std::min(x.loc.w - lx0, static_cast<int>((bx1 - bx0) / x.locScale));
          const int lh = std::min(x.loc.h - ly0, static_cast<int>((by1 - by0) / x.locScale));
          if (lw >= 21 && lh >= 21)
            runQrFinder(subView(x.loc, lx0, ly0, lw, lh), x.locScale, lx0 * x.locScale, ly0 * x.locScale);
        }
      }
    }
  }
  // merge ML with the classic candidates (IoU), keep ML-only boxes as their own candidates
  const int nClassic = out->n;
  out->mlBoosted = 0;
  for (int i = 0; i < nMl; ++i) {
    if ((ml[i].kind == CandidateKind::Linear1D && !(x.symMask & SE_SYM_CODE128)) ||
        (ml[i].kind == CandidateKind::Matrix2D && !(x.symMask & SE_SYM_QR)))
      continue;
    int best = -1;
    float bestIoU = 0.25f;
    for (int k = 0; k < nClassic; ++k) {
      if (out->c[k].kind != ml[i].kind) continue;
      const float iou = quadIoU(out->c[k].quad, ml[i].quad);
      if (iou > bestIoU) bestIoU = iou, best = k;
    }
    if (best >= 0) {
      out->c[best].score = std::max(out->c[best].score, ml[i].score);
      ++out->mlBoosted;
    } else {
      // a 2D ML box that contains a finder candidate is the same code
      bool covered = false;
      for (int k = 0; k < nClassic && !covered; ++k) {
        if (out->c[k].kind != ml[i].kind) continue;
        const PointF c = quadCenter(out->c[k].quad);
        float x0, y0, x1, y1;
        quadBounds(ml[i].quad, &x0, &y0, &x1, &y1);
        covered = c.x >= x0 && c.x <= x1 && c.y >= y0 && c.y <= y1;
      }
      if (!covered) out->add(ml[i], true);
    }
  }
  return out->n;
}

}  // namespace

// ---- public ------------------------------------------------------------------------------------
bool init(se_engine* e) {
  e->tier = tierConfig(e->cfg.tier);
  e->adaptive.reset(e->tier);
  e->tracker.reset();
  for (C1Resume& s : e->c1Resume) s = C1Resume{};
  for (C128Acc& s : e->c128Acc) s.trackId = -1, s.acc.reset();
  e->confirmer.reset();
  for (WeakRead& w : e->weak) w = WeakRead{};
  e->history.reset();
  // prior step costs (native desktop, status/D + E + profile); replaced by measurements (EMA)
  static const float kPrior[kStepCount] = {1.f, 5.f, 0.5f, 1.3f, 2.7f, 1.f, 3.5f, 1.f, 1.5f, 6.f,
                                           6.f, 7.f, 3.f, 3.f, 3.f, 10.f, 15.f, 3.f, 9.f, 0.5f};
  for (int i = 0; i < kStepCount; ++i) e->stepCost[i] = kPrior[i];
  // Calibrate the non-interruptible ML pass once (content-independent cost), so the scheduler
  // knows whether it fits a tight budget from the first frame on.
  ArenaScope sc(e->arena);
  ImageView in = e->arena.allocImage(ml::kInW, ml::kInH);
  const size_t bytes = ml::localizerScratchBytes();
  uint8_t* scr = static_cast<uint8_t*>(e->arena.alloc(bytes));
  if (in.data && scr) {
    for (int y = 0; y < in.h; ++y)
      for (int x = 0; x < in.w; ++x) in.row(y)[x] = static_cast<uint8_t>((x * 7 + y * 13) & 0xff);
    Candidate c[8];
    double best = 1e9;
    for (int k = 0; k < 2; ++k) {
      const double t0 = schedNowMs();
      ml::runLocalizer(in, 1.f, 1.f, c, 8, scr, bytes);
      best = std::min(best, schedNowMs() - t0);
    }
    e->cost.seed(Stage::Ml, best * 1.15);
  }
  return true;
}

void configChanged(se_engine* e) {
  const TierConfig t = tierConfig(e->cfg.tier);
  if (t.tier != e->tier.tier) {
    e->tier = t;
    e->adaptive.setBase(t);
  }
  e->confirmer.reset();
  for (WeakRead& w : e->weak) w = WeakRead{};
}

int run(se_engine* e, const ImageView& frame, int ox, int oy, double tsMs, double budgetMs, bool still) {
  (void)budgetMs;  // the deadline was set by the caller (Scheduler::begin)
  Ctx x;
  x.e = e;
  x.frame = frame;
  x.ox = ox;
  x.oy = oy;
  x.fullW = e->fw;
  x.fullH = e->fh;
  x.still = still;
  x.ts = tsMs;
  x.symMask = static_cast<uint32_t>(e->cfg.symbologies) & (SE_SYM_QR | SE_SYM_CODE128);
  x.zxingOn = !(e->cfg.engine_flags & SE_ENGINE_NO_ZXING);
  x.useTracker = !still && !(e->cfg.engine_flags & SE_ENGINE_NO_TRACKER);
  struct se_telemetry& T = e->tel;
  e->resultCount = 0;
  x.queue.clear();

  Scheduler& S = e->sched;
  const double t0 = S.startMs();
  // [stats] 1/4 downsample (320x180 for 720p)
  {
    ArenaScope sc(e->arena);
    ImageView small = e->arena.allocImage(std::max(1, frame.w / 4), std::max(1, frame.h / 4));
    if (small.data && downsampleTo(frame, small) == Status::Ok) x.st = computeStats(small);
  }
  x.sharp01 = normalizeSharpness(x.st.sharpness);
  // live: blurry / repeatedly failing frames get a capped budget; the cascade resumes next frame
  if (!still && S.shapeBudget(x.sharp01)) x.flags |= SE_PIPE_BUDGET_CAPPED;
  x.noiseFull = x.st.noiseSigma * 4.f;  // a 4x4 box average divides white-noise sigma by 4
  T.mean_luma = x.st.meanLuma;
  T.noise_sigma = x.st.noiseSigma;
  T.saturated_ratio = x.st.saturatedRatio;
  T.sharpness = x.sharp01;
  T.sharpness_raw = x.st.sharpness;
  T.p2 = x.st.p2;
  T.p50 = x.st.p50;
  T.p98 = x.st.p98;
  // localizer input: 1/2 downsample for frames wider than 960 px, else the frame itself
  if (frame.w > 960 && frame.h >= 64) {
    x.loc = e->arena.allocImage(frame.w / 2, frame.h / 2);
    if (x.loc.data) {
      downsample2x(frame, x.loc);
      x.locScale = 2;
    } else {
      x.loc = frame;
    }
  } else {
    x.loc = frame;
  }
  // decoder scratch for the whole frame
  x.c128Bytes = decodeCode128ScratchBytes(Code128Options{});
  x.c128Scratch = static_cast<uint8_t*>(e->arena.alloc(x.c128Bytes));
  x.qrBytes = decodeQRScratchBytes(40);
  x.qrScratch = static_cast<uint8_t*>(e->arena.alloc(x.qrBytes));
  x.soft = e->arena.allocArray<QrSoftCodewords>(1);
  if (!x.c128Scratch || !x.qrScratch || !x.soft) return -static_cast<int>(Status::OutOfMemory);

  if (!still) {
    x.seq = ++e->seq;
  }
  x.maxLevel = still ? 6 : std::min(e->adaptive.maxLevel(), e->tier.maxLevel);
  x.nCand = still ? 8 : e->adaptive.nCandidates();
  if (!still && e->cfg.try_harder) x.maxLevel = 6;
  const double t1 = schedNowMs();
  T.stage_ms[SE_STAGE_STATS] = static_cast<float>(t1 - t0);

  // [A] tracker fast path
  e->nItems = 0;
  int trackItem[Tracker::kMaxTracks];
  for (int& v : trackItem) v = -1;
  if (x.useTracker) {
    const int key[4] = {ox, oy, frame.w, frame.h};
    if (std::memcmp(key, e->roiKey, sizeof key) != 0) {
      e->tracker.reset();
      for (C1Resume& s : e->c1Resume) s = C1Resume{};
  for (C128Acc& s : e->c128Acc) s.trackId = -1, s.acc.reset();
      e->history.reset();
      std::memcpy(e->roiKey, key, sizeof key);
    }
    e->tracker.predict(tsMs);
    for (int k = 0; k < Tracker::kMaxTracks && e->nItems < kMaxItems; ++k) {
      Track& t = e->tracker.at(k);
      if (!t.alive || t.lastDecodedStep < 0) continue;
      Item& it = e->items[e->nItems];
      it = Item{};
      it.c.quad = t.quad;
      it.c.kind = t.kind;
      it.c.score = 1.f;
      it.c.angleRad = t.angleRad;
      it.c.moduleEstimatePx = t.moduleEstimatePx;
      it.track = k;
      it.cls = 0;
      it.steps[0] = static_cast<int8_t>(t.lastDecodedStep);
      it.nSteps = 1;
      trackItem[k] = e->nItems;
      if (kStepLevel[t.lastDecodedStep] <= std::max(x.maxLevel, 1) && enabled(x, it, t.lastDecodedStep)) pushItem(x, e->nItems, 0);
      ++e->nItems;
    }
    runQueue(x);
  }
  const double t2 = schedNowMs();
  T.stage_ms[SE_STAGE_TRACK] = static_cast<float>(t2 - t1);

  // [B] localize + [C] rank
  int nCandTotal = 0;
  int taken = 0;
  static thread_local CandSet cs;  // ~2.5 KB, kept off the stack
  cs.n = 0;
  auto localizeAndRank = [&](int phase) {
    const int from = cs.n;
    nCandTotal = localize(x, &cs, phase);
    const int nNew = cs.n - from;
    if (g_prof.verbose)
      for (int i = from; i < cs.n; ++i) {
        const PointF c = quadCenter(cs.c[i].quad);
        std::fprintf(stderr, "seq %u ph %d cand %d kind %d ml %d c %.0f,%.0f a %.2f mod %.2f score %.2f q %.0f,%.0f %.0f,%.0f %.0f,%.0f %.0f,%.0f\n",
                     x.seq, phase, i, static_cast<int>(cs.c[i].kind), cs.ml[i], c.x, c.y, cs.c[i].angleRad,
                     cs.c[i].moduleEstimatePx, cs.c[i].score, cs.c[i].quad.p[0].x, cs.c[i].quad.p[0].y, cs.c[i].quad.p[1].x,
                     cs.c[i].quad.p[1].y, cs.c[i].quad.p[2].x, cs.c[i].quad.p[2].y, cs.c[i].quad.p[3].x, cs.c[i].quad.p[3].y);
      }
    int trackOf[kMaxCands];
    for (int& v : trackOf) v = -1;
    // rank: score = p * area_weight * (1 + 0.5 track_bonus)
    float rank[kMaxCands];
    int order[kMaxCands];
    for (int i = 0; i < nNew; ++i) {
      const float area = geom::quadArea(cs.c[from + i].quad);
      const float aw = clampf(std::sqrt(area) / 48.f, 0.3f, 1.f);
      rank[i] = clampf(cs.c[from + i].score, 0.f, 1.f) * aw;
      order[i] = i;
    }
    std::sort(order, order + nNew, [&](int a, int b) { return rank[a] > rank[b]; });
    static thread_local CandSet sorted;
    sorted.n = 0;
    float r2[kMaxCands];
    for (int i = 0; i < nNew; ++i) r2[i] = rank[order[i]], sorted.add(cs.c[from + order[i]], cs.ml[from + order[i]]);
    for (int i = 0; i < nNew; ++i) rank[i] = r2[i];
    if (x.useTracker) e->tracker.associate(sorted.c, sorted.ml, sorted.n, trackOf);
    for (int i = 0; i < sorted.n; ++i) {
      int ti = trackOf[i];
      float bonus = 0;
      if (ti >= 0) {
        const Track& t = e->tracker.at(ti);
        if (t.hits >= 2) bonus = 1;
        if (t.qrFirst || t.c128Partial >= kNearReadSymbols) bonus = 4;  // almost read last frame: first in line now
      }
      rank[i] = rank[i] * (1.f + 0.5f * bonus);
    }
    // build the top-N items (docs/04 §2e). A candidate on a track that already has a (failed) fast-path
    // item takes that item over with its fresh geometry and the full cascade.
    int idx[kMaxCands];
    for (int i = 0; i < sorted.n; ++i) idx[i] = i;
    // stable insertion sort by rank desc (n <= kMaxCands). Not std::stable_sort: libstdc++ always takes
    // a temporary buffer from operator new (Linux CI: 1 heap alloc per frame), libc++ only above 128.
    for (int a = 1; a < sorted.n; ++a) {
      const int v = idx[a];
      int b = a - 1;
      while (b >= 0 && rank[idx[b]] < rank[v]) idx[b + 1] = idx[b], --b;
      idx[b + 1] = v;
    }
    // kind diversity, live (status/Q.md R2): with >= 3 slots, the last one is kept for a finder-backed QR
    // candidate (fresh, or a live QR track the localizer missed) when 1D candidates would fill the top N.
    // Not for ML-only 2D boxes: they are common on Code 128 scenes (Good_code_128 clip: f2fr 1 -> 5)
    bool want2d = false, have2d = false;
    if (!x.still && x.nCand >= 3 && (x.symMask & SE_SYM_QR)) {
      for (int i = 0; i < sorted.n && !want2d; ++i) want2d = sorted.c[i].kind != CandidateKind::Linear1D && !sorted.ml[i];
      for (int k = 0; k < Tracker::kMaxTracks && !want2d && x.useTracker; ++k) {
        const Track& t = e->tracker.at(k);
        want2d = t.alive && !t.hitThisFrame && t.hits >= 2 && t.missCount <= 3 && t.kind != CandidateKind::Linear1D && !t.fromMl &&
                 (trackItem[k] < 0 || e->items[trackItem[k]].cls != 1);
      }
    }
    for (int oi = 0; oi < sorted.n && taken < x.nCand; ++oi) {
      const int i = idx[oi];
      const int ti = trackOf[i];
      const bool is2d = sorted.c[i].kind != CandidateKind::Linear1D && !sorted.ml[i];
      if (want2d && !have2d && !is2d && taken == x.nCand - 1) continue;
      have2d |= is2d;
      int slot;
      const bool takesOver = ti >= 0 && trackItem[ti] >= 0;  // keeps the full step list of the item it replaces
      if (ti >= 0 && trackItem[ti] >= 0) {
        slot = trackItem[ti];
        if (e->items[slot].decoded) continue;  // decoded this frame (IoU drop rule)
      } else {
        if (e->nItems >= kMaxItems) break;
        slot = e->nItems++;
        if (ti >= 0) trackItem[ti] = slot;
      }
      Item& it = e->items[slot];
      it = Item{};
      it.c = sorted.c[i];
      it.c.score = clampf(rank[i] / 1.5f, 0.f, 1.f);
      it.fromMl = sorted.ml[i];
      it.fromFallback = phase >= 3;
      it.track = ti;
      it.cls = 1;
      if (ti >= 0 && it.c.moduleEstimatePx <= 0) it.c.moduleEstimatePx = e->tracker.at(ti).moduleEstimatePx;
      buildSteps(x, it);
      it.fullQr = phase == 6 && !takesOver;
      if (it.fullQr) it.nSteps = 2;  // raw + effort 1: the preprocessing steps on look-alikes tripled the p95 of empty frames
      int start = 0;
      if (ti >= 0) {
        const Track& t = e->tracker.at(ti);
        // almost read: the raw step on new pixels beats the deeper steps left over from the last frame
        if (t.c128Partial < kNearReadSymbols && t.resumeSeq + 1 == x.seq && t.resumePos > 0 && t.resumePos < it.nSteps) start = t.resumePos;
      }
      if (ti >= 0 && e->tracker.at(ti).qrFirst) {
        e->tracker.at(ti).qrFirst = false;
        it.first = true;
        x.queue.push({0.f, static_cast<int16_t>(slot), static_cast<int16_t>(start)});
      } else {
        pushItem(x, slot, start);
      }
      ++taken;
    }
    // undecoded live tracks the localizer missed this frame: predicted quad, lower priority
    if (x.useTracker)
      for (int k = 0; k < Tracker::kMaxTracks && taken < x.nCand && e->nItems < kMaxItems; ++k) {
        Track& t = e->tracker.at(k);
        if (!t.alive || t.hitThisFrame || t.hits < 2 || t.missCount > 3) continue;
        if (want2d && !have2d && (t.kind == CandidateKind::Linear1D || t.fromMl) && taken == x.nCand - 1) continue;
        int slot = trackItem[k];
        if (slot >= 0 && e->items[slot].cls == 1) continue;
        if (slot < 0) slot = e->nItems++;
        trackItem[k] = slot;
        Item& it = e->items[slot];
        it = Item{};
        it.c.quad = t.quad;
        it.c.kind = t.kind;
        it.c.score = clampf(t.score * 0.8f, 0.f, 1.f);
        it.c.angleRad = t.angleRad;
        it.c.moduleEstimatePx = t.moduleEstimatePx;
        it.fromMl = t.fromMl;
        it.track = k;
        it.cls = 1;
        have2d |= t.kind != CandidateKind::Linear1D && !t.fromMl;
        buildSteps(x, it);
        pushItem(x, slot, 0);
        ++taken;
      }
  };
  if (!x.stop && (!S.hasDeadline() || !S.expired())) {
    if (still) {
      // pass A: classic localizers, levels 0-1; pass B (only if nothing read): ML candidates, full cascade
      localizeAndRank(1);
      runQueue(x, 1);
      if (!x.stop) {
        x.nCand = std::max(x.nCand, taken + 4);
        localizeAndRank(2);
      }
    } else {
      localizeAndRank(0);
    }
  }
  const double t3 = schedNowMs();
  T.stage_ms[SE_STAGE_LOCALIZE] = static_cast<float>(t3 - t2);

  // [D/E] cascade
  // fallback localizers (full-res Code 128, 2x QR ROIs) when nothing was read and time is left.
  // Live: the full-res Code 128 pass runs once level 0 failed, so its candidates compete with the main ones
  // from level 1 on instead of getting only the leftovers of a 30 ms budget (Hard_angle: the code is found
  // only at full res; main-candidate levels 1+ used the whole budget, status/S4.md).
  auto fallback = [&](int phase) {
    if (x.stop || (S.hasDeadline() && S.expired())) return;
    x.nCand = phase == 6 ? taken + 1 : std::max(x.nCand, taken + 2);
    const int before = cs.n;
    localizeAndRank(phase);
    if (cs.n > before) x.flags |= SE_PIPE_FALLBACK_LOC;
  };
  // Live: the QR finder otherwise only looks inside the ML boxes, and ML misses a wrinkled QR among barcodes in 5 of
  // 6 frames. Without a finder-backed QR, run it on the whole frame (0.5 ms) once level 0 failed, or right away
  // while the track of such a QR waits for its turn.
  if (!still && (x.symMask & SE_SYM_QR)) {
    bool have = false, waiting = false;
    for (int i = 0; i < cs.n; ++i) have |= cs.c[i].kind == CandidateKind::Matrix2D && !cs.ml[i];
    for (int k = 0; k < Tracker::kMaxTracks && x.useTracker; ++k) waiting |= e->tracker.at(k).alive && e->tracker.at(k).qrFirst;
    if (!have) {
      if (!waiting) runQueue(x, 0);
      fallback(6);
    }
  }
  // Not with a finder-backed QR candidate in the frame: its level 1+ steps keep the budget (Bent clip at
  // 60 ms: f2fr 3 -> never with the early pass). Not with a decoded track (fast-path item): the code is
  // already localized (Good_code_128 after its read: +6 ms on frames the fast path misses)
  bool early1d = !still && x.locScale > 1;
  for (int i = 0; i < e->nItems && early1d; ++i)
    early1d = e->items[i].cls == 1 && !(e->items[i].c.kind != CandidateKind::Linear1D && !e->items[i].fromMl);
  if (early1d) {
    runQueue(x, 0);
    fallback(4);
  }
  runQueue(x);
  if (x.locScale > 1 || x.nMl2d > 0) {
    fallback(early1d ? 5 : 3);
    runQueue(x);
  }

  // zxing full-frame fallback: never read worse than vanilla zxing (live: low cadence, if it fits)
  if (!x.stop && x.zxingOn && x.symMask) {
    const double kpx = frame.w * static_cast<double>(frame.h) / 1000.0;
    const bool cadence = still || static_cast<int>(x.seq % kZxingFullEvery) == 0 || e->cfg.try_harder != 0;
    if (cadence && (!S.hasDeadline() || S.canAfford(e->cost.estimate(Stage::ZxingFull, kpx)))) {
      zx::Options o;
      o.symMask = x.symMask;
      o.maxSymbols = e->cfg.max_results;
      o.tryHarder = still || e->cfg.try_harder != 0;
      o.tryRotate = o.tryHarder;
      o.tryInvert = o.tryHarder;
      o.tryDenoise = still;
      if (!still) o.minLineCount = kZxingLiveMinLines;
      const double z0 = schedNowMs();
      x.flags |= SE_PIPE_ZXING_FULL;
      const int n = zx::readBarcodes(frame, o, e->scratchResults, e->scratchFlags, e->cfg.max_results);
      if (!still) e->cost.update(Stage::ZxingFull, schedNowMs() - z0, kpx);
      CandSet* zc = nullptr;
      (void)zc;
      for (int i = 0; i < n && !x.stop; ++i) {
        DecodeResult& r = e->scratchResults[i];
        r.confidence = (!still && r.symbology == Symbology::Code128) ? 0.65f : 0.85f;  // weak: see zxingRoi
        int ti = -1;
        if (x.useTracker) {  // attach to (or start) a track so the fast path picks it up next frame
          Candidate c;
          c.quad = r.quad;
          c.kind = r.symbology == Symbology::QR ? CandidateKind::Matrix2D : CandidateKind::Linear1D;
          c.score = 1;
          const bool f = false;
          e->tracker.associate(&c, &f, 1, &ti);
        }
        const int v = confirm(x, r, ti, 0, kSrcZxingFull, e->scratchFlags[i]);
        if (v >= 0 && ti >= 0) {
          Track& t = e->tracker.at(ti);
          e->tracker.correctDecoded(ti, r.quad);
          t.lastDecodedStep = kZxingRoi;
          t.lastDecodedLevel = kStepLevel[kZxingRoi];
        }
        if (v == 1) ++x.found;
        if (v >= 0 && (x.found >= e->cfg.max_results || v == 0)) x.stop = true;
      }
    }
  }
  const double t4 = schedNowMs();
  T.stage_ms[SE_STAGE_DECODE] = static_cast<float>(t4 - t3);

  // telemetry: candidates + best undecoded candidate (focus kick input)
  T.candidates = nCandTotal;
  T.candidate_x = T.candidate_y = -1.f;
  if (e->resultCount == 0) {
    float best = -1;
    for (int i = 0; i < e->nItems; ++i) {
      const Item& it = e->items[i];
      if (it.decoded || it.cls != 1 || it.c.score <= best) continue;
      best = it.c.score;
      const PointF c = quadCenter(it.c.quad);
      T.candidate_x = clampf((c.x + static_cast<float>(ox)) / static_cast<float>(std::max(1, x.fullW)), 0.f, 1.f);
      T.candidate_y = clampf((c.y + static_cast<float>(oy)) / static_cast<float>(std::max(1, x.fullH)), 0.f, 1.f);
    }
  }
  if (x.useTracker) e->tracker.endFrame(x.seq);
  if (!still) {
    S.endFrame(e->resultCount > 0 || x.stop, (x.flags & SE_PIPE_DEADLINE_HIT) != 0);
    if (S.policy().capMs > 0) e->adaptive.onFrame(tsMs, S.elapsed());  // off in deterministic bench / soak runs
  }
  T.tracks = x.useTracker ? e->tracker.liveCount() : 0;
  T.cascade_steps = x.steps;
  T.adaptive_steps = still ? 0 : e->adaptive.steps();
  T.pipeline_flags = static_cast<int32_t>(x.flags | (still ? SE_PIPE_STILL : 0));
  return e->resultCount;
}

}  // namespace se::pipe
