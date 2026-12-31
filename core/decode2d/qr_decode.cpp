#include "decode2d/qr_decode.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "decode2d/qr_finder.h"
#include "decode2d/qr_sampler.h"
#include "decode2d/qr_tables.h"
#include "decode2d/qr_zxing_bridge.h"

#include <cstdio>
#include <cstdlib>

// Profiling counters (native only; the WASM builds compile them out).
#if defined(__EMSCRIPTEN__)
#define QSTAT(x) ((void)0)
#else
#define QSTAT(x) (++(x))
#endif

namespace se {
namespace qr {
int g_debug = 0;  // diagnostics for tests/qr_bench (printf traces), 0 in production
int g_eraseSteps = 3;  // erasure-count steps between the forced erasures and the max (experiments)
#ifndef SE_QR_MESH_FALLBACK
#define SE_QR_MESH_FALLBACK 1
#endif
int g_meshFallback = SE_QR_MESH_FALLBACK;  // non-planar mesh fallback (effort >= 1); A/B and test hook
int g_meshVariants = 2;   // cap on mesh fits per (orientation, version) (A/B hook); qrMeshVariants() is the max
int g_meshOnly = 0;  // debug: only the mesh attempts (dev tools)
int g_noTimingMaxVersion = 20;  // estimated version from which a candidate needs a timing pattern
int g_logoErasure = 1;  // centre-logo erasure retry (A/B and test hook)
DecodeStats g_stats;
namespace {
// SE_QR_STATS=1: print the decodeQR counters at exit (native profiling).
struct StatsPrinter {
  ~StatsPrinter() {
    if (!std::getenv("SE_QR_STATS")) return;
    const DecodeStats& q = g_stats;
    std::fprintf(stderr, "decodeQR calls e0/e1/e2 %ld/%ld/%ld\n", q.calls[0], q.calls[1], q.calls[2]);
    for (int p = 0; p < 3; ++p)
      std::fprintf(stderr, "  phase %d samples %ld rs %ld hits %ld\n", p, q.samples[p], q.rs[p], q.hits[p]);
    std::fprintf(stderr, "  ring hits %ld %ld %ld %ld, var hits %ld %ld %ld\n", q.ringHits[1], q.ringHits[2], q.ringHits[3],
                 q.ringHits[4], q.varHits[0], q.varHits[1], q.varHits[2]);
  }
} g_statsPrinter;
}  // namespace
}

namespace {

inline size_t alignUp(size_t v) { return (v + 63) & ~size_t(63); }

inline bool timeUp(const QrOptions& o) { return o.timeUp && o.timeUp(o.timeUpCtx); }

struct GridView {
  const int8_t* soft;
  const uint8_t* erased;
  int dim;
  bool transpose;
  int s(int r, int c) const { return transpose ? soft[c * dim + r] : soft[r * dim + c]; }
  bool e(int r, int c) const { return transpose ? erased[c * dim + r] != 0 : erased[r * dim + c] != 0; }
};

struct FormatResult {
  bool ok = false;
  int ec = -1, mask = -1;
  float cost = 1e9f;    // soft disagreement, both copies
  float quality = 0;    // 0..1
};

FormatResult decodeFormat(const GridView& g) {
  FormatResult best;
  float second = 1e9f;
  float bestHd[2] = {99, 99};
  int erasedBits[2] = {0, 0};
  for (int cp = 0; cp < 2; ++cp)
    for (int b = 0; b < 15; ++b) {
      int r, c;
      qr::formatPos(g.dim, cp, b, &r, &c);
      erasedBits[cp] += g.e(r, c) || g.s(r, c) == 0;
    }
  const bool erasedCopy = std::max(erasedBits[0], erasedBits[1]) >= 5;
  for (int ec = 0; ec < 4; ++ec)
    for (int mask = 0; mask < 8; ++mask) {
      const uint16_t w = qr::formatWord(ec, mask);
      float cost = 0, hd[2] = {0, 0};
      for (int cp = 0; cp < 2; ++cp)
        for (int b = 0; b < 15; ++b) {
          int r, c;
          qr::formatPos(g.dim, cp, b, &r, &c);
          const int e = (w >> (14 - b) & 1) ? 1 : -1;
          const int s = g.s(r, c);
          const float agree = static_cast<float>(s * e) / 127.0f;
          if (agree < 0) { cost += -agree; hd[cp] += 1; }
          else if (s == 0) hd[cp] += 0.5f;
        }
      if (cost < best.cost) {
        second = best.cost;
        best.cost = cost;
        best.ec = ec;
        best.mask = mask;
        bestHd[0] = hd[0];
        bestHd[1] = hd[1];
      } else if (cost < second) {
        second = cost;
      }
    }
  // Random bits match some format word within 3 of 15 bits ~56% of the time, so a single copy is
  // only trusted when the other copy is unreadable (erased by glare / out of frame).
  best.ok = bestHd[0] + bestHd[1] <= 6 || (std::min(bestHd[0], bestHd[1]) <= 1 && erasedCopy);
  best.quality = std::clamp(1.0f - best.cost / 6.0f, 0.0f, 1.0f) * std::clamp((second - best.cost) / 3.0f, 0.0f, 1.0f);
  return best;
}

// Version information (v >= 7). Returns 0 if not decodable.
int decodeVersionInfo(const GridView& g) {
  int bestV = 0;
  float bestHd = 99;
  for (int v = 7; v <= 40; ++v) {
    const uint32_t w = qr::versionWord(v);
    for (int cp = 0; cp < 2; ++cp) {
      float hd = 0;
      for (int b = 0; b < 18; ++b) {
        int r, c;
        qr::versionPos(g.dim, cp, b, &r, &c);
        const int s = g.s(r, c);
        const bool one = w >> b & 1;
        if (s == 0) hd += 0.5f;
        else if ((s > 0) != one) hd += 1;
      }
      if (hd < bestHd) { bestHd = hd; bestV = v; }
    }
  }
  return bestHd <= 3 ? bestV : 0;
}

struct DecodeScratch {
  uint8_t* sample;
  size_t sampleBytes;
  uint8_t* func;
  uint16_t* cw;
  uint8_t* bit;
  uint8_t* raw;
  uint8_t* conf;
  uint8_t* erased;
};

bool carve(uint8_t* scratch, size_t bytes, int maxVersion, DecodeScratch* s) {
  const size_t n = static_cast<size_t>(qr::dimForVersion(maxVersion)) * qr::dimForVersion(maxVersion);
  uint8_t* p = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratch) + 63) & ~uintptr_t(63));
  uint8_t* const end = scratch + bytes;
  s->sampleBytes = qrSampleScratchBytes(maxVersion);
  s->sample = p; p += alignUp(s->sampleBytes);
  s->func = p; p += alignUp(n);
  s->cw = reinterpret_cast<uint16_t*>(p); p += alignUp(n * 2);
  s->bit = p; p += alignUp(n);
  s->raw = p; p += alignUp(qr::kMaxCodewords);
  s->conf = p; p += alignUp(qr::kMaxCodewords);
  s->erased = p; p += alignUp(qr::kMaxCodewords);
  return p <= end;
}

// Extract raw codewords (+ confidence, erasures, soft bits) from a grid in symbol orientation.
void extractCodewords(const GridView& g, int version, int mask, DecodeScratch& S, int8_t* softBits, int softCap) {
  const int dim = g.dim;
  const int total = qr::totalCodewords(version);
  qr::buildFunctionMap(version, S.func);
  qr::buildPlacement(version, S.func, S.cw, S.bit);
  std::memset(S.raw, 0, total);
  std::memset(S.conf, 255, total);
  std::memset(S.erased, 0, total);
  for (int r = 0; r < dim; ++r)
    for (int c = 0; c < dim; ++c) {
      const size_t i = static_cast<size_t>(r) * dim + c;
      const uint16_t k = S.cw[i];
      if (k == qr::kNoCodeword) continue;
      const int s = g.s(r, c);
      const bool m = qr::maskBit(mask, r, c);
      const bool bit = (s > 0) != m;
      if (bit) S.raw[k] |= static_cast<uint8_t>(1u << S.bit[i]);
      const int a = std::abs(s) * 2;
      if (a < S.conf[k]) S.conf[k] = static_cast<uint8_t>(a);
      if (g.e(r, c)) S.erased[k] = 1;
      if (softBits && k < softCap) softBits[k * 8 + (7 - S.bit[i])] = static_cast<int8_t>(m ? -s : s);
    }
}

void quadFromGrid(const QrGrid& grid, bool mirrored, Quad* q) {
  const double d = grid.dim;
  // mirrored: symbol(row, col) = grid(col, row), so the symbol's TR is the grid's BL
  q->p[0] = grid.H.mapF(0, 0);
  q->p[1] = mirrored ? grid.H.mapF(0, d) : grid.H.mapF(d, 0);
  q->p[2] = grid.H.mapF(d, d);
  q->p[3] = mirrored ? grid.H.mapF(d, 0) : grid.H.mapF(0, d);
}

}  // namespace

namespace qr {

Status decodeCodewords(int version, int ecLevel, bool mirrored, const uint8_t* raw, const uint8_t* conf,
                       const uint8_t* forcedErased, const QrOptions& opt, DecodeResult* out, int* ecUsedOut) {
  const QrEcGroup& g = versionInfo(version).ec[ecLevel & 3];
  const int nb = g.g1count + g.g2count, ec = g.ecPerBlock;
  const int shortData = g.g1data;
  const int dataTotal = g.g1count * g.g1data + g.g2count * g.g2data;
  // raw (interleaved) index of position i of block b
  auto rawIndex = [&](int b, int i) {
    const int bd = b < g.g1count ? g.g1data : g.g2data;
    if (i < shortData) return i * nb + b;
    if (i < bd) return shortData * nb + (b - g.g1count);
    return dataTotal + (i - bd) * nb + b;
  };
  uint8_t data[kMaxCodewords];
  int dataLen = 0;
  int maxUsed = 0;
  for (int b = 0; b < nb; ++b) {
    const int bdata = b < g.g1count ? g.g1data : g.g2data;
    const int n = bdata + ec;
    uint8_t orig[160], cw[160];
    int forced[160], nForced = 0;
    int order[160], nOrder = 0;
    for (int i = 0; i < n; ++i) {
      const int k = rawIndex(b, i);
      orig[i] = raw[k];
      if (forcedErased && forcedErased[k]) forced[nForced++] = i;
      else order[nOrder++] = i;
    }
    // least confident first (insertion sort, n <= 153)
    for (int i = 1; i < nOrder; ++i) {
      const int v = order[i];
      int j = i - 1;
      while (j >= 0 && conf[rawIndex(b, order[j])] > conf[rawIndex(b, v)]) { order[j + 1] = order[j]; --j; }
      order[j + 1] = v;
    }
    bool ok = false;
    int used = -1;
    if (g_debug) std::printf("    block %d: n=%d ec=%d forced=%d\n", b, n, ec, nForced);
    // attempt 0: hard (zxing-equivalent acceptance) when nothing is forced
    if (nForced == 0) {
      std::memcpy(cw, orig, n);
      used = rsDecodeBlock(cw, n, ec, nullptr, 0);
      ok = used >= 0;
    }
    const int eMax = ec - opt.minSlack;
    if (!ok && eMax > 0) {
      int tries[16], nt = 0;
      const int steps = std::clamp(g_eraseSteps, 1, 15);
      for (int f = 0; f <= steps; ++f) {
        int E = f == 0 ? nForced : nForced + (eMax - nForced) * f / steps;
        if (f == 0 && nForced == 0) continue;
        E = std::min(E, eMax);
        if (E < nForced) continue;  // too many forced erasures
        if (nt && tries[nt - 1] >= E) continue;
        tries[nt++] = E;
      }
      int er[160];
      for (int t = 0; t < nt && !ok; ++t) {
        const int E = tries[t];
        int ne = 0;
        for (int i = 0; i < nForced && ne < E; ++i) er[ne++] = forced[i];
        for (int i = 0; i < nOrder && ne < E; ++i) er[ne++] = order[i];
        std::memcpy(cw, orig, n);
        used = rsDecodeBlock(cw, n, ec, er, ne);
        ok = used >= 0 && used <= ec - opt.minSlack;
      }
      if (!ok && nForced > 0 && nForced <= eMax) {
        // the glare mask may be wrong: plain hard decode as last resort (zxing acceptance)
        std::memcpy(cw, orig, n);
        used = rsDecodeBlock(cw, n, ec, nullptr, 0);
        ok = used >= 0;
      }
    }
    if (!ok) return Status::EcFailed;
    maxUsed = std::max(maxUsed, used);
    std::memcpy(data + dataLen, cw, bdata);
    dataLen += bdata;
  }
  // blocks are concatenated in block order (data of block 0, then block 1, ...)
  int len = 0;
  char aim = 0;
  if (!decodeBitStream(data, dataLen, version, ecLevel, mirrored, out->text, kMaxTextBytes, &len, &aim))
    return Status::ChecksumFailed;
  out->textLen = len;
  out->status = Status::Ok;
  out->symbology = Symbology::QR;
  out->confidence = std::clamp(1.0f - static_cast<float>(maxUsed) / ec, 0.05f, 1.0f);
  if (ecUsedOut) *ecUsedOut = maxUsed;
  return Status::Ok;
}

}  // namespace qr

namespace {
constexpr int kLogoMaxVersion = 10;
constexpr float kMeshFirstPx = 5.0f;  // from this module size on, the mesh runs before the re-sample variants
// Centre-logo erasures (S6): codes with a logo over the centre (ec level Q/H) lose ~1/3 of their codewords
// there, above the hard RS capacity. Retry with every codeword touching a centred square of the
// symbol erased (3 sizes, ~27-39 % of the side), the rest as usual (least confident first, minSlack kept).
// cwMap: placement (raw codeword index per module, symbol orientation).
bool tryLogoErasures(int version, int ecLevel, bool mirrored, const uint8_t* raw, const uint8_t* conf,
                     const uint8_t* erased, const uint16_t* cwMap, const QrOptions& opt, DecodeResult* res) {
  if (!qr::g_logoErasure || ecLevel < 2 || version < 2 || version > kLogoMaxVersion) return false;
  const int total = qr::totalCodewords(version), dim = qr::dimForVersion(version);
  uint8_t forced[qr::kMaxCodewords];
  int lastSz = 0;
  for (float frac : {0.27f, 0.33f, 0.39f}) {
    const int sz = static_cast<int>(dim * frac) | 1;
    if (sz == lastSz) continue;
    lastSz = sz;
    std::memcpy(forced, erased, total);
    const int c0 = dim / 2 - sz / 2;
    for (int r = c0; r < c0 + sz; ++r)
      for (int c = c0; c < c0 + sz; ++c) {
        const uint16_t k = cwMap[r * dim + c];
        if (k != qr::kNoCodeword) forced[k] = 1;
      }
    int used = 0;
    if (qr::decodeCodewords(version, ecLevel, mirrored, raw, conf, forced, opt, res, &used) == Status::Ok) {
      if (qr::g_debug) std::printf("  logo erasure %d hit\n", sz);
      return true;
    }
  }
  return false;
}
}  // namespace

size_t decodeQRScratchBytes(int maxVersion) {
  maxVersion = std::clamp(maxVersion, 1, qr::kMaxVersion);
  const size_t n = static_cast<size_t>(qr::dimForVersion(maxVersion)) * qr::dimForVersion(maxVersion);
  return 64 + alignUp(qrSampleScratchBytes(maxVersion)) + alignUp(n) + alignUp(n * 2) + alignUp(n) +
         3 * alignUp(qr::kMaxCodewords);
}

DecodeResult decodeQR(const ImageView& frame, const Candidate& cand, const QrOptions& opt, const uint8_t* glareMask,
                      uint8_t* scratch, size_t scratchBytes, QrSoftCodewords* softOut) {
  DecodeResult res;
  res.status = Status::NotFound;
  QSTAT(qr::g_stats.calls[opt.effort < 0 ? 0 : (opt.effort > 2 ? 2 : opt.effort)]);
  if (!frame.data || frame.w < 21 || frame.h < 21) { res.status = Status::InvalidArgument; return res; }
  DecodeScratch S;
  if (!scratch || !carve(scratch, scratchBytes, qr::kMaxVersion, &S)) {
    // allow smaller scratch for smaller max versions
    int mv = qr::kMaxVersion;
    while (mv > 1 && decodeQRScratchBytes(mv) > scratchBytes) --mv;
    if (!scratch || !carve(scratch, scratchBytes, mv, &S)) { res.status = Status::OutOfMemory; return res; }
  }
  if (softOut) softOut->version = 0;

  const Quad& q = cand.quad;
  const float top = std::hypot(q.p[1].x - q.p[0].x, q.p[1].y - q.p[0].y);
  const float left = std::hypot(q.p[3].x - q.p[0].x, q.p[3].y - q.p[0].y);
  float m = cand.moduleEstimatePx;
  if (m <= 0) m = (top + left) * 0.5f / 25.0f;
  const float dimq = std::max(21.0f, (top + left) * 0.5f / m);
  const float k = 3.5f / dimq;
  auto bil = [&](float fu, float fv) {
    const PointF a{q.p[0].x + (q.p[1].x - q.p[0].x) * fu, q.p[0].y + (q.p[1].y - q.p[0].y) * fu};
    const PointF b{q.p[3].x + (q.p[2].x - q.p[3].x) * fu, q.p[3].y + (q.p[2].y - q.p[3].y) * fu};
    return PointF{a.x + (b.x - a.x) * fv, a.y + (b.y - a.y) * fv};
  };
  const PointF pred[4] = {bil(k, k), bil(1 - k, k), bil(1 - k, 1 - k), bil(k, 1 - k)};
  qr::FinderHit hit[4];
  bool found[4];
  const float radius = opt.effort >= 2 ? 3.0f : 2.0f;
  for (int i = 0; i < 4; ++i) {
    found[i] = (opt.effort >= 2 || i != 2) && qr::findFinderNear(frame, pred[i].x, pred[i].y, m, radius, &hit[i], opt.thinInk);
  }
  // live effort 1 without the TL/TR/BL triple (2-finder candidate, often the wrong side guess on a
  // bent label): search the missing corners, BR included, at the effort-2 radius. Bent clip reads
  // live. Live only: in stills the bar-pattern fakes of Code 128 images pay for it (c128 p95 +12 %).
  if (opt.effort == 1 && opt.timeUp && !(found[0] && found[1] && found[3]))
    for (int i = 0; i < 4; ++i)
      if (!found[i]) found[i] = qr::findFinderNear(frame, pred[i].x, pred[i].y, m, 3.0f, &hit[i], opt.thinInk);
  // live (deadline set), effort 2, no finder at any corner (ML-only box): 4 orientations x versions
  // x variants on a quad that is not a QR, ~5 ms, 0 hits on the clips. The freed time reads blurred
  // codes earlier (qr-motion-blur-settle f2fr 19 -> 2). Still images keep the full search.
  if (opt.effort >= 2 && opt.timeUp && !(found[0] || found[1] || found[2] || found[3])) return res;
  // orientation hypotheses
  int rot[4], nrot = 0;
  {
    int score[4];
    for (int r = 0; r < 4; ++r)
      score[r] = found[r] + found[(r + 1) & 3] + found[(r + 3) & 3] - 2 * found[(r + 2) & 3];
    int best = -9;
    for (int r = 0; r < 4; ++r) best = std::max(best, score[r]);
    for (int r = 0; r < 4; ++r)
      if (score[r] == best) rot[nrot++] = r;
    if (opt.effort >= 2)
      for (int r = 0; r < 4; ++r)
        if (score[r] != best && nrot < 4) rot[nrot++] = r;
    if (opt.effort == 0 && best < 3) nrot = std::min(nrot, 2);
    if (best < 1 && opt.effort < 2) nrot = 1;  // no finder found: only the candidate's own orientation
  }

  float bestQuality = -1;
  int meshHyp = 0;  // (orientation, version) hypotheses that ran the mesh fallback (cost cap: 1 per call)
  for (int h = 0; h < nrot; ++h) {
    const int r = rot[h];
    const int iTL = r, iTR = (r + 1) & 3, iBL = (r + 3) & 3;
    QrFinderTriple f;
    f.tl = found[iTL] ? PointF{hit[iTL].x, hit[iTL].y} : pred[iTL];
    f.tr = found[iTR] ? PointF{hit[iTR].x, hit[iTR].y} : pred[iTR];
    f.bl = found[iBL] ? PointF{hit[iBL].x, hit[iBL].y} : pred[iBL];
    if (found[iTL] && found[iTR] && found[iBL]) {
      f.mTL = hit[iTL].module;
      f.mTR = hit[iTR].module;
      f.mBL = hit[iBL].module;
    }
    float ms = 0;
    int nm = 0;
    for (int i : {iTL, iTR, iBL})
      if (found[i]) { ms += hit[i].module; ++nm; }
    f.module = nm ? ms / nm * 0.5f * (qr::rotationRunCorrection(f.tr.x - f.tl.x, f.tr.y - f.tl.y) +
                                       qr::rotationRunCorrection(f.bl.x - f.tl.x, f.bl.y - f.tl.y))
                  : m;
    float dimEst = 0;
    const int vEst = estimateQrVersion(f, &dimEst);
    int versions[6], nv = 0;
    {
      // timing-pattern run counts (row 6 from TL to TR, column 6 from TL to BL)
      const float lb = std::max(1.0f, std::hypot(f.bl.x - f.tl.x, f.bl.y - f.tl.y));
      const float lr = std::max(1.0f, std::hypot(f.tr.x - f.tl.x, f.tr.y - f.tl.y));
      const PointF uB{(f.bl.x - f.tl.x) / lb, (f.bl.y - f.tl.y) / lb}, uR{(f.tr.x - f.tl.x) / lr, (f.tr.y - f.tl.y) / lr};
      const float rc = qr::rotationRunCorrection(uR.x, uR.y);
      const bool per = f.mTL > 0;
      auto clampM = [&](float mm) { return std::clamp(mm * rc, 0.65f * f.module, 1.35f * f.module); };
      const float mT = per ? clampM(f.mTL) : f.module, mR = per ? clampM(f.mTR) : f.module,
                  mB = per ? clampM(f.mBL) : f.module;
      int d1 = 0, d2 = 0;
      for (float fo : {3.0f, 2.6f, 3.4f}) {
        if (!d1)
          d1 = qr::timingRunDim(frame, {f.tl.x + uB.x * fo * mT, f.tl.y + uB.y * fo * mT},
                                {f.tr.x + uB.x * fo * mR, f.tr.y + uB.y * fo * mR}, mT, mR, dimEst);
        if (!d2)
          d2 = qr::timingRunDim(frame, {f.tl.x + uR.x * fo * mT, f.tl.y + uR.y * fo * mT},
                                {f.bl.x + uR.x * fo * mB, f.bl.y + uR.y * fo * mB}, mT, mB, dimEst);
        if (d1 && d2) break;
      }
      for (int dt : {d1 == d2 ? d1 : 0, d1, d2}) {
        if (!dt) continue;
        const int vt = (dt - 17) / 4;
        if (std::abs(vt - vEst) > 3 + vEst / 4) continue;
        bool dup = false;
        for (int i = 0; i < nv; ++i) dup |= versions[i] == vt;
        if (!dup) versions[nv++] = vt;
      }
      if (qr::g_debug) std::printf("  timing dims %d %d (est %.1f)\n", d1, d2, dimEst);
      // implausible triple: a large symbol (v >= 20, dim >= 97) with neither timing pattern found.
      // Such candidates come from glare / texture (2-finder hypotheses) and cost ~50 ms each in still
      // mode (big grids, alignment search). status/N.md.
      if (d1 == 0 && d2 == 0 && vEst >= qr::g_noTimingMaxVersion) continue;  // next orientation hypothesis
    }
    {
      bool dup = false;
      for (int i = 0; i < nv; ++i) dup |= versions[i] == vEst;
      if (!dup) versions[nv++] = vEst;
    }
    if (opt.effort >= 1) {
      if (vEst > 1) versions[nv++] = vEst - 1;
      if (vEst < qr::kMaxVersion) versions[nv++] = vEst + 1;
    }
    bool triedV[qr::kMaxVersion + 1] = {};
    for (int vi = 0; vi < nv; ++vi) {
      int v = versions[vi];
      if (triedV[v]) continue;
      // non-planar mesh fallback: once per (orientation, version), 3 real finders, v <= 10
      const bool canMesh = qr::g_meshFallback && opt.allowMesh && opt.effort >= 1 && found[iTL] && found[iTR] && found[iBL];
      int meshV = qr::g_meshOnly && canMesh && v <= 10 ? 0 : -1;  // mesh variant, -1 = homography sampling
      if (qr::g_meshOnly && meshV < 0) continue;
      bool meshGrid = true;  // homography grid has few erasures (glare is photometric: the mesh cannot help)
      // next mesh variant, if allowed (starts a new hypothesis when meshV < 0)
      auto nextMesh = [&]() {
        if (!canMesh || !meshGrid || v > 10 || meshV + 1 >= std::min(qr::g_meshVariants, qrMeshVariants())) return false;
        if (meshV < 0 && meshHyp >= 1) return false;
        if (meshV < 0) { ++meshHyp; if (opt.meshRan) *opt.meshRan = true; }
        ++meshV;
        return true;
      };
      QrSampleParams sp;
      sp.effort = opt.effort;
      sp.glareMask = glareMask;
      sp.autoGlare = opt.autoGlare;
      sp.timeUp = opt.timeUp;
      sp.timeUpCtx = opt.timeUpCtx;
      // planar re-tries of a grid whose format decoded; true = stop (res is a read, or out of budget)
      auto planarVariants = [&](const FormatResult& fr, bool mir, int alignFound) {
        int used = 0;
        // re-sample variants: sharper footprint (small modules), module-grid deblur (defocus)
        static constexpr float kVar[3][2] = {{0.3f, 0.0f}, {0.4f, 0.8f}, {0.35f, 1.6f}};
        // (variants first: they hit ~3x more often than the anchor search and cost 3 samplings)
        for (const auto& var : kVar) {
          if (timeUp(opt)) { res.status = Status::OutOfBudget; return true; }
          QrSampleParams sv = sp;
          sv.footprint = var[0];
          sv.sharpen = var[1];
          QrGrid g2;
          QSTAT(qr::g_stats.samples[2]);
          if (!sampleQrGrid(frame, f, v, sv, S.sample, S.sampleBytes, &g2)) continue;
          GridView gg{g2.soft, g2.erased, g2.dim, mir};
          FormatResult f2 = decodeFormat(gg);
          if (!f2.ok) f2 = fr;  // format already known from the first sampling
          extractCodewords(gg, v, f2.mask, S, nullptr, 0);
          QSTAT(qr::g_stats.rs[2]);
          if (qr::decodeCodewords(v, f2.ec, mir, S.raw, S.conf, S.erased, opt, &res, &used) == Status::Ok) {
            QSTAT(qr::g_stats.hits[2]);
            QSTAT(qr::g_stats.varHits[&var - kVar]);
            quadFromGrid(g2, mir, &res.quad);
            return true;
          }
        }
        // BR anchor search for codes without a usable alignment pattern (v1, or not found).
        // Ring r = 8r half-module shifts; rings 2-4 (72 of 80 samplings) hit ~1 in 5000 tries on
        // the quick suite, so live mode (deadline hook set) stops after ring 1.
        const int maxRing = opt.maxAnchorRing >= 0 ? opt.maxAnchorRing : (opt.timeUp ? 1 : 4);
        if (alignFound == 0 && v <= 6) {
          for (int ring = 1; ring <= maxRing && ring <= 4; ++ring)
            for (int dj = -ring; dj <= ring; ++dj)
              for (int di = -ring; di <= ring; ++di) {
                if (std::max(std::abs(di), std::abs(dj)) != ring) continue;
                if (timeUp(opt)) { res.status = Status::OutOfBudget; return true; }
                QrSampleParams sb = sp;
                sb.brShiftU = 0.5f * di;
                sb.brShiftV = 0.5f * dj;
                QrGrid g2;
                QSTAT(qr::g_stats.samples[1]);
                if (!sampleQrGrid(frame, f, v, sb, S.sample, S.sampleBytes, &g2)) continue;
                GridView gg{g2.soft, g2.erased, g2.dim, mir};
                extractCodewords(gg, v, fr.mask, S, nullptr, 0);
                QSTAT(qr::g_stats.rs[1]);
                if (qr::decodeCodewords(v, fr.ec, mir, S.raw, S.conf, S.erased, opt, &res, &used) == Status::Ok) {
                  QSTAT(qr::g_stats.hits[1]);
                  QSTAT(qr::g_stats.ringHits[ring]);
                  quadFromGrid(g2, mir, &res.quad);
                  return true;
                }
              }
        }
        return false;
      };
      FormatResult planarFmt;  // set while the mesh runs ahead of planarVariants
      bool planarMir = false;
      int planarAlign = -1;
      for (int pass = 0; pass < 2; ++pass) {  // pass 1: re-sample with the decoded version info
        if (timeUp(opt)) { res.status = Status::OutOfBudget; return res; }
        triedV[v] = true;
        sp.mesh = meshV >= 0;
        sp.meshVariant = meshV < 0 ? 0 : meshV;
        QrGrid grid;
        QSTAT(qr::g_stats.samples[0]);
        if (!sampleQrGrid(frame, f, v, sp, S.sample, S.sampleBytes, &grid)) { if (qr::g_debug) std::printf("  rot%d v%d: sample failed\n", r, v); break; }
        if (meshV < 0) {
          int ne = 0;
          for (int i = 0; i < grid.dim * grid.dim; ++i) ne += grid.erased[i] != 0;
          meshGrid = ne * 50 < grid.dim * grid.dim;
        }
        GridView g0{grid.soft, grid.erased, grid.dim, false}, g1{grid.soft, grid.erased, grid.dim, true};
        FormatResult f0 = decodeFormat(g0), f1 = decodeFormat(g1);
        const bool mir = f1.cost < f0.cost;
        const FormatResult& fr = mir ? f1 : f0;
        const GridView& g = mir ? g1 : g0;
        if (qr::g_debug) std::printf("  rot%d v%d mesh%d: fmt ok=%d ec=%d mask=%d cost=%.2f mir=%d align=%d timing=%d/%d q=%.2f contrast=%.1f found=%d%d%d%d\n", r, v, meshV + 1, fr.ok, fr.ec, fr.mask, fr.cost, mir, grid.alignFound, grid.timingRow, grid.timingCol, grid.timingQuality, grid.contrast, found[0], found[1], found[2], found[3]);
        if (qr::g_debug >= 2)
          std::printf("  TRIPLE %.2f %.2f %.2f %.2f %.2f %.2f %.3f %.3f %.3f %.3f H %g %g %g %g %g %g %g %g %g\n", f.tl.x, f.tl.y, f.tr.x,
                      f.tr.y, f.bl.x, f.bl.y, f.module, f.mTL, f.mTR, f.mBL, grid.H.m[0], grid.H.m[1], grid.H.m[2], grid.H.m[3], grid.H.m[4],
                      grid.H.m[5], grid.H.m[6], grid.H.m[7], grid.H.m[8]);
        if (qr::g_debug >= 2 && (fr.ok || qr::g_debug >= 3))  // grid dump (rows top-down, '#' dark, '.' light, 'x' erased)
          for (int rr = 0; rr < g.dim; ++rr) {
            std::printf("  G ");
            for (int cc = 0; cc < g.dim; ++cc) std::putchar(g.e(rr, cc) ? 'x' : (g.s(rr, cc) > 0 ? '#' : '.'));
            std::printf("\n");
          }
        if (!fr.ok) {
          if (nextMesh()) { --pass; continue; }
          break;
        }
        if (v >= 7 && pass == 0) {
          const int vi2 = decodeVersionInfo(g);
          if (qr::g_debug) std::printf("  version info -> %d\n", vi2);
          if (vi2 && vi2 != v && !triedV[vi2]) { v = vi2; continue; }
        }
        extractCodewords(g, v, fr.mask, S, nullptr, 0);
        float quality = 0;
        for (int k = 0; k < qr::totalCodewords(v); ++k) quality += S.erased[k] ? 0 : S.conf[k];
        quality /= 255.0f * qr::totalCodewords(v);
        if (softOut && v <= kQrFusionMaxVersion && quality > bestQuality) {
          extractCodewords(g, v, fr.mask, S, softOut->bits, kQrFusionMaxCodewords);
          bestQuality = quality;
          softOut->version = v;
          softOut->ecLevel = fr.ec;
          softOut->mask = fr.mask;
          softOut->mirrored = mir;
          softOut->numCodewords = qr::totalCodewords(v);
          softOut->quality = quality;
          std::memcpy(softOut->erased, S.erased, softOut->numCodewords);
          quadFromGrid(grid, mir, &softOut->quad);
        }
        int used = 0;
        if (qr::g_debug) {
          std::printf("  raw:");
          for (int k = 0; k < qr::totalCodewords(v) && k < 64; ++k) std::printf(" %02x", S.raw[k]);
          std::printf("\n  conf:");
          for (int k = 0; k < qr::totalCodewords(v) && k < 64; ++k) std::printf(" %3d", S.conf[k]);
          std::printf("\n");
        }
        const Status st = qr::decodeCodewords(v, fr.ec, mir, S.raw, S.conf, S.erased, opt, &res, &used);
        QSTAT(qr::g_stats.rs[0]);
        if (st == Status::Ok) {
          QSTAT(qr::g_stats.hits[0]);
          quadFromGrid(grid, mir, &res.quad);
          return res;
        }
        res.status = st;
        if (qr::g_debug) std::printf("  decodeCodewords status=%d\n", static_cast<int>(st));
        if (opt.effort >= 1 && tryLogoErasures(v, fr.ec, mir, S.raw, S.conf, S.erased, S.cw, opt, &res)) {
          quadFromGrid(grid, mir, &res.quad);
          return res;
        }
        // big modules: a bent grid is likelier than blur, so the mesh goes first
        if (canMesh && meshV < 0 && f.module >= kMeshFirstPx && nextMesh()) {
          planarFmt = fr;
          planarMir = mir;
          planarAlign = grid.alignFound;
          --pass;
          continue;
        }
        if (opt.effort >= 1 && meshV < 0 && planarVariants(fr, mir, grid.alignFound)) return res;
        if (nextMesh()) { --pass; continue; }
        break;
      }
      sp.mesh = false;
      if (planarAlign >= 0 && planarVariants(planarFmt, planarMir, planarAlign)) return res;
    }
  }
  if (res.status == Status::Ok) res.status = Status::NotFound;
  return res;
}

// ---------------------------------------------------------------------------------------------
void QrFusionAccumulator::reset() {
  version_ = 0;
  ecLevel_ = mask_ = -1;
  n_ = frames_ = rivals_ = weight_ = 0;
  mirrored_ = false;
  std::memset(sum_, 0, sizeof sum_);
  std::memset(cnt_, 0, sizeof cnt_);
}

bool QrFusionAccumulator::add(const QrSoftCodewords& f, bool newFrame) {
  if (f.version < 1 || f.version > kQrFusionMaxVersion || f.ecLevel < 0 || f.mask < 0) return false;
  if (frames_ == 0 || f.version != version_ || f.ecLevel != ecLevel_ || f.mask != mask_) {
    if (frames_ > 1 && (rivals_ += newFrame) < kRivalFrames) return false;
    reset();
    newFrame = true;
    version_ = f.version;
    ecLevel_ = f.ecLevel;
    mask_ = f.mask;
    n_ = f.numCodewords;
  }
  rivals_ = 0;
  mirrored_ = f.mirrored;
  quad_ = f.quad;
  const int w = std::clamp(static_cast<int>(f.quality * f.quality * 64.0f + 0.5f), 1, 32);
  weight_ += w;
  for (int k = 0; k < n_; ++k) {
    if (f.erased[k]) continue;
    if (cnt_[k] == 255) continue;
    ++cnt_[k];
    for (int b = 0; b < 8; ++b) {
      const int v = sum_[k * 8 + b] + w * f.bits[k * 8 + b];
      sum_[k * 8 + b] = static_cast<int16_t>(std::clamp(v, -32000, 32000));
    }
  }
  frames_ += newFrame;
  return true;
}

DecodeResult QrFusionAccumulator::tryDecode(const QrOptions& opt) const {
  DecodeResult res;
  if (frames_ == 0) return res;
  uint8_t raw[kQrFusionMaxCodewords], conf[kQrFusionMaxCodewords], er[kQrFusionMaxCodewords];
  for (int k = 0; k < n_; ++k) {
    uint8_t byte = 0;
    int c = 255;
    for (int b = 0; b < 8; ++b) {
      const int s = sum_[k * 8 + b];
      byte = static_cast<uint8_t>(byte << 1 | (s > 0 ? 1 : 0));
      c = std::min(c, std::abs(s) * 2 / weight_);
    }
    raw[k] = byte;
    conf[k] = static_cast<uint8_t>(std::min(c, 255));
    er[k] = cnt_[k] == 0;
  }
  int used = 0;
  Status st = qr::decodeCodewords(version_, ecLevel_, mirrored_, raw, conf, er, opt, &res, &used);
  if (st != Status::Ok && version_ <= kLogoMaxVersion) {
    constexpr int kD = 17 + 4 * kLogoMaxVersion;
    uint8_t func[kD * kD], bit[kD * kD];
    uint16_t cw[kD * kD];
    qr::buildFunctionMap(version_, func);
    qr::buildPlacement(version_, func, cw, bit);
    if (tryLogoErasures(version_, ecLevel_, mirrored_, raw, conf, er, cw, opt, &res)) st = Status::Ok;
  }
  if (st == Status::Ok) res.quad = quad_;
  else res.status = st;
  return res;
}

}  // namespace se
