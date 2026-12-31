// Grayscale sub-pixel Code 128 reader. See code128.h.
#include "decode1d/code128.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "decode1d/code128_tables.h"

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

#define SE_NOINLINE __attribute__((noinline))

namespace se {
namespace {

using namespace c128;

// ---------------------------------------------------------------------------------------------
// Pattern variants: a symbol pattern (optionally with one merged narrow element) expressed as a
// list of distance comparisons between observed edges.
// ---------------------------------------------------------------------------------------------
struct Cmp {
  uint8_t a, b;   // observed edge offsets (b > a)
  float expect;   // expected distance in modules
  float w;        // weight
};

struct Variant {
  uint8_t sym;
  uint8_t nEl;    // observed elements consumed
  uint8_t nCmp;
  uint8_t merged;
  float modules;  // total modules
  float wsumInv4; // 4 / sum(w)
  Cmp cmp[8];
};

constexpr int kMaxData = 400;
constexpr int kMaxAnchor = 24;

struct TableSet {
  Variant anchors[kMaxAnchor];
  int nAnchors = 0;
  Variant data[kMaxData];
  int nData = 0;
  int16_t lut[8 * 8 * 8 * 8];  // plain data variant index by its e2e vector (each 2..7), -1 = none
  int16_t merged[kMaxData];    // indices of merged-element data variants
  int nMerged = 0;
  Variant terms[kMaxAnchor];
  int nTerms = 0;
};

struct Tables {
  TableSet fwd;  // reading start -> stop
  TableSet rev;  // reading stop -> start (patterns reversed)
};

// Adds the plain variant and (if enabled) all merged-narrow-element variants of a pattern.
void addVariants(Variant* arr, int* n, int cap, int sym, const uint8_t* w, int L) {
  int P[9];
  P[0] = 0;
  for (int i = 0; i < L; ++i) P[i + 1] = P[i] + w[i];
  // plain
  {
    Variant v{};
    v.sym = uint8_t(sym);
    v.nEl = uint8_t(L);
    v.modules = float(P[L]);
    float ws = 0;
    for (int i = 0; i + 2 <= L; ++i) {
      v.cmp[v.nCmp++] = Cmp{uint8_t(i), uint8_t(i + 2), float(P[i + 2] - P[i]), 1.f};
      ws += 1.f;
    }
    v.wsumInv4 = 4.f / ws;
    if (*n < cap) arr[(*n)++] = v;
  }
  // merged: narrow internal element j (w[j] == 1) vanished together with its two edges j, j+1
  for (int j = 1; j <= L - 2; ++j) {
    if (w[j] != 1) continue;
    int map[9];  // pattern edge -> observed offset, -1 if missing
    int o = 0;
    for (int e = 0; e <= L; ++e) map[e] = (e == j || e == j + 1) ? -1 : o++;
    Variant v{};
    v.sym = uint8_t(sym);
    v.nEl = uint8_t(L - 2);
    v.modules = float(P[L]);
    v.merged = 1;
    float ws = 0;
    for (int i = 0; i + 2 <= L; ++i) {
      if (map[i] < 0 || map[i + 2] < 0) continue;
      v.cmp[v.nCmp++] = Cmp{uint8_t(map[i]), uint8_t(map[i + 2]), float(P[i + 2] - P[i]), 1.f};
      ws += 1.f;
    }
    // width of the merged element (opposite-polarity edges, ink-spread sensitive: lower weight)
    v.cmp[v.nCmp++] = Cmp{uint8_t(map[j - 1]), uint8_t(map[j + 2]), float(P[j + 2] - P[j - 1]), 0.5f};
    ws += 0.5f;
    if (v.nCmp < 3) continue;
    v.wsumInv4 = 4.f / ws;
    if (*n < cap) arr[(*n)++] = v;
  }
}

void buildLut(TableSet& T) {
  for (auto& v : T.lut) v = -1;
  T.nMerged = 0;
  for (int i = 0; i < T.nData; ++i) {
    const Variant& v = T.data[i];
    if (v.merged) {
      T.merged[T.nMerged++] = int16_t(i);
      continue;
    }
    const int e0 = int(v.cmp[0].expect), e1 = int(v.cmp[1].expect), e2 = int(v.cmp[2].expect), e3 = int(v.cmp[3].expect);
    T.lut[((e0 * 8 + e1) * 8 + e2) * 8 + e3] = int16_t(i);
  }
}

Tables makeTables() {
  Tables t;
  uint8_t r[7];
  // forward
  for (int s = kStartA; s <= kStartC; ++s) addVariants(t.fwd.anchors, &t.fwd.nAnchors, kMaxAnchor, s, kPatterns[s], 6);
  for (int s = 0; s < kStartA; ++s) addVariants(t.fwd.data, &t.fwd.nData, kMaxData, s, kPatterns[s], 6);
  addVariants(t.fwd.terms, &t.fwd.nTerms, kMaxAnchor, kStop, kStopPattern, 7);
  // reversed
  for (int i = 0; i < 7; ++i) r[i] = kStopPattern[6 - i];
  addVariants(t.rev.anchors, &t.rev.nAnchors, kMaxAnchor, kStop, r, 7);
  for (int s = 0; s < kStartA; ++s) {
    for (int i = 0; i < 6; ++i) r[i] = kPatterns[s][5 - i];
    addVariants(t.rev.data, &t.rev.nData, kMaxData, s, r, 6);
  }
  for (int s = kStartA; s <= kStartC; ++s) {
    for (int i = 0; i < 6; ++i) r[i] = kPatterns[s][5 - i];
    addVariants(t.rev.terms, &t.rev.nTerms, kMaxAnchor, s, r, 6);
  }
  buildLut(t.fwd);
  buildLut(t.rev);
  return t;
}

const Tables& tables() {
  static const Tables t = makeTables();
  return t;
}

// ---------------------------------------------------------------------------------------------
// Tunables
// ---------------------------------------------------------------------------------------------
constexpr float kTolSoft = 0.80f;     // max |measured - expected| (modules) of any comparison
constexpr float kTolStrict = 0.35f;   // strict single-line acceptance (tighter than the 0.5 reference decode)
constexpr float kMergePenalty = 1.2f;
constexpr float kDriftW = 20.f;
constexpr float kDriftLo = 0.80f, kDriftHi = 1.25f;
constexpr float kBeamDelta = 8.f;
constexpr float kEdgeK = 4.0f;       // derivative threshold in noise sigmas
constexpr float kAltGap = 0.5f;      // cost gap above the position's best that counts as an alternative
constexpr int kMaxSoftEdits = 2;     // max alternatives + merges in a soft (non-strict) full read
constexpr float kSoftMargin = 0.8f;  // min per-symbol margin of a soft full read
constexpr float kVoteMargin = 0.5f;  // min per-symbol margin for a partial-read vote
constexpr float kTmplEnds = 4.0f;     // start / stop windows of a short model-based read: at most this times the symbols' residual
constexpr float kTmplMargin = 25.0f;  // model-based reads: min residual gain (in noise variances) over the runner-up
constexpr float kStopUnitTol = 0.15f;  // stitch: stop-anchor unit vs start-anchor unit (relative)

// ---------------------------------------------------------------------------------------------
// Edge view of one scanline in one traversal direction.
// ---------------------------------------------------------------------------------------------
struct Edges {
  const float* E;        // positions (samples), increasing
  const int8_t* pol;     // -1 = light->dark (bar starts), +1 = dark->light
  int ne;
  const uint16_t* maskPrefix;  // prefix count of masked samples (n + 1 entries), traversal order
  int n;                 // samples
};

inline int maskedIn(const Edges& ev, float a, float b) {  // masked samples in [a, b]
  int ia = int(std::floor(a)), ib = int(std::ceil(b));
  if (ia < 0) return 1;  // outside the line
  if (ib > ev.n - 1) return 1;
  return ev.maskPrefix[ib + 1] - ev.maskPrefix[ia];
}

struct Score {
  float cost, maxDev, unit;
};

// Scores a variant whose first edge is E[k]. Returns false if it does not fit.
inline bool scoreVariant(const Edges& ev, int k, const Variant& v, float unitRef, Score* s) {
  if (k + v.nEl > ev.ne - 1) return false;
  const float* E = ev.E + k;
  const float span = E[v.nEl] - E[0];
  const float u = span / v.modules;
  float drift = 1.f;
  if (unitRef > 0) {
    drift = u / unitRef;
    if (drift < kDriftLo || drift > kDriftHi) return false;
  }
  const float inv = 1.f / u;
  float cost = 0, maxd = 0;
  for (int i = 0; i < v.nCmp; ++i) {
    const Cmp& c = v.cmp[i];
    const float d = (E[c.b] - E[c.a]) * inv - c.expect;
    const float ad = std::fabs(d);
    if (ad > kTolSoft) return false;
    maxd = ad > maxd ? ad : maxd;
    cost += c.w * d * d;
  }
  cost *= v.wsumInv4;
  if (v.merged) cost += kMergePenalty;
  cost += kDriftW * (drift - 1.f) * (drift - 1.f);
  s->cost = cost;
  s->maxDev = maxd;
  s->unit = u;
  return true;
}

inline bool elementsClean(const Edges& ev, int k, int nEl) {
  return maskedIn(ev, ev.E[k], ev.E[k + nEl]) == 0;
}

// Quiet zone before edge k (light span of >= qz units, unmasked, inside the line).
inline bool quietBefore(const Edges& ev, int k, float unit, float qz) {
  const float need = qz * unit;
  const float prev = k > 0 ? ev.E[k - 1] : 0.f;
  if (ev.E[k] - prev < need) return false;
  return maskedIn(ev, ev.E[k] - need, ev.E[k]) == 0;
}
inline bool quietAfter(const Edges& ev, int k, float unit, float qz) {
  const float need = qz * unit;
  const float next = k + 1 < ev.ne ? ev.E[k + 1] : float(ev.n - 1);
  if (next - ev.E[k] < need) return false;
  return maskedIn(ev, ev.E[k], ev.E[k] + need) == 0;
}

// ---------------------------------------------------------------------------------------------
// Beam search
// ---------------------------------------------------------------------------------------------
struct State {
  float cost;
  float unit;
  float maxDev;
  int16_t k;
  int16_t n;
  uint8_t merges;
  uint8_t alts;     // symbols chosen that were not the best-scoring one at their position
  float minMargin;  // min over symbols of (runner-up cost - chosen cost); negative for alternatives
  uint8_t sym[kC128MaxSymbols];
  float symCost[kC128MaxSymbols];  // per-symbol margin (confidence), see minMargin
};

struct Cand {
  float cost;
  float unit;
  float maxDev;
  int16_t parent;
  int16_t k;
  uint8_t sym;
  uint8_t merged;
  uint8_t alt;
  float symCost;  // margin
};

enum class Mode : uint8_t { FromStart = 0, FromStop = 1 };

struct PassResult {
  bool any = false;        // partial or full
  bool full = false;       // complete structure, checksum OK, text OK
  bool checksumFailed = false;
  bool strict = false;
  Mode mode = Mode::FromStart;
  float anchorPos = 0;     // samples, traversal frame: outer edge of the anchor (start or termination bar)
  float endPos = 0;        // full only: outer edge of the terminal
  float unit = 0;          // samples
  float cost = 0;
  float maxDev = 0;
  int merges = 0;
  int alts = 0;
  float minMargin = 0;
  int startCode = 0;       // full only
  int nSym = 0;            // data symbols, in traversal order (FromStop: checksum first)
  int ckN = 0, ckStart = 0;  // cheapest complete structure (anchor .. terminal + quiet zones) whose checksum
                             // failed: its data symbol count and start code (N / start evidence, agent C)
  uint8_t sym[kC128MaxSymbols];
  float symCost[kC128MaxSymbols];
};

struct BeamScratch {
  State* cur;
  State* next;
  Cand* cands;
  int B;
};

void insertCand(Cand* list, int* n, int cap, const Cand& c) {
  if (*n == cap && c.cost >= list[cap - 1].cost) return;
  int i = *n < cap ? (*n)++ : cap - 1;
  while (i > 0 && list[i - 1].cost > c.cost) {
    list[i] = list[i - 1];
    --i;
  }
  list[i] = c;
}

// Forward-order code values from a terminal state; returns checksum validity.
bool checksumOk(int startCode, const uint8_t* data, int n) {
  if (n < 2) return false;
  int sum = startCode;
  for (int i = 0; i < n - 1; ++i) sum += (i + 1) * data[i];
  return sum % 103 == data[n - 1];
}

// One anchored beam pass. `best` receives the best full read (if any) else the best partial.
SE_NOINLINE void beamPass(const Edges& ev, const TableSet& T, Mode mode, const Code128Options& opt, float qz,
              BeamScratch& bs, PassResult* best) {
  best->any = false;
  best->full = false;
  best->checksumFailed = false;
  best->ckN = best->ckStart = 0;
  float bestCkCost = 1e30f;
  int bestPartialDepth = 0;
  float bestPartialCost = 1e30f;
  float bestFullCost = 1e30f;
  float bestAnyCost = 1e30f;  // cheapest completion regardless of checksum
  // Only the cheapest completion may be accepted: the checksum verifies it, it never selects among
  // alternatives (that would let the beam "search" for a wrong path that passes mod 103).
  auto finish = [&]() {
    if (best->full && bestFullCost > bestAnyCost + 1e-4f) {
      best->full = false;
      best->any = false;
      best->checksumFailed = true;
    }
  };
  const bool allowMerged = opt.allowMerged;
  uint8_t fwdCodes[kC128MaxSymbols + 2];
  int16_t okIdx[kMaxData];
  Score okScore[kMaxData];

  // collect anchors first and run the beam only from the best few
  struct Anc {
    int k0, a;
    Score s;
  };
  constexpr int kMaxAnc = 3;
  Anc anc[kMaxAnc];
  int nAnc = 0;
  // anchors start with a bar: a light->dark edge; with mixedPolarity also dark->light (bars brighter than
  // the paper on this part of the line, e.g. specular glare on the ink). Data symbols and the terminal
  // only use edge positions, so the rest of the pass is polarity-agnostic.
  const bool anyPol = opt.mixedPolarity;
  for (int k0 = 0; k0 < ev.ne - 1; ++k0) {
    if (ev.pol[k0] != -1 && !anyPol) continue;
    for (int a = 0; a < T.nAnchors; ++a) {
      const Variant& av = T.anchors[a];
      if (av.merged && !allowMerged) continue;
      Score s;
      if (!scoreVariant(ev, k0, av, 0.f, &s)) continue;
      if (!elementsClean(ev, k0, av.nEl)) continue;
      if (!quietBefore(ev, k0, s.unit, qz)) continue;
      if (nAnc == kMaxAnc && s.cost >= anc[kMaxAnc - 1].s.cost) continue;
      int p = nAnc < kMaxAnc ? nAnc++ : kMaxAnc - 1;
      while (p > 0 && anc[p - 1].s.cost > s.cost) anc[p] = anc[p - 1], --p;
      anc[p] = Anc{k0, a, s};
    }
  }
  for (int ai = 0; ai < nAnc; ++ai) {
    const int k0 = anc[ai].k0;
    {
      const Variant& av = T.anchors[anc[ai].a];
      const Score s = anc[ai].s;
      // ---- run the beam from this anchor ----
      int nCur = 1;
      State& st0 = bs.cur[0];
      st0.cost = s.cost;
      st0.unit = s.unit;
      st0.maxDev = s.maxDev;
      st0.k = int16_t(k0 + av.nEl);
      st0.n = 0;
      st0.merges = av.merged;
      st0.alts = 0;
      st0.minMargin = 9.f;
      const int anchorSym = av.sym;
      for (int step = 0; step <= kC128MaxSymbols && nCur > 0; ++step) {
        int nC = 0;
        for (int si = 0; si < nCur; ++si) {
          const State& st = bs.cur[si];
          // terminal?
          if (st.n >= 2) {
            for (int t = 0; t < T.nTerms; ++t) {
              const Variant& tv = T.terms[t];
              if (tv.merged && !allowMerged) continue;
              Score ts;
              if (!scoreVariant(ev, st.k, tv, st.unit, &ts)) continue;
              if (!elementsClean(ev, st.k, tv.nEl)) continue;
              if (!quietAfter(ev, st.k + tv.nEl, ts.unit, qz)) continue;
              const float total = st.cost + ts.cost;
              bestAnyCost = total < bestAnyCost ? total : bestAnyCost;
              // forward-order codes
              int startCode;
              if (mode == Mode::FromStart) {
                startCode = anchorSym;
                for (int i = 0; i < st.n; ++i) fwdCodes[i] = st.sym[i];
              } else {
                startCode = tv.sym;
                for (int i = 0; i < st.n; ++i) fwdCodes[i] = st.sym[st.n - 1 - i];
              }
              const bool ck = checksumOk(startCode, fwdCodes, st.n);
              if (!ck) {
                best->checksumFailed = true;
                if (total < bestCkCost) bestCkCost = total, best->ckN = st.n, best->ckStart = startCode;
                continue;
              }
              uint8_t codes[kC128MaxSymbols + 2];
              codes[0] = uint8_t(startCode);
              std::memcpy(codes + 1, fwdCodes, size_t(st.n));
              int len;
              bool g, ri;
              // validity of the code-set sequence (text itself is rebuilt by the caller)
              char big[kMaxTextBytes];
              if (!detail::code128CodesToText(codes, st.n + 1, false, big, kMaxTextBytes, &len, &g, &ri)) continue;
              if (total < bestFullCost) {
                bestFullCost = total;
                PassResult& r = *best;
                r.any = r.full = true;
                r.mode = mode;
                r.anchorPos = ev.E[k0];
                r.endPos = ev.E[st.k + tv.nEl];
                r.unit = (ev.E[st.k + tv.nEl] - ev.E[k0]) / (11.f * (st.n + 1) + 13.f);
                r.cost = total;
                r.maxDev = std::max(st.maxDev, ts.maxDev);
                r.merges = st.merges + tv.merged;
                r.alts = st.alts;
                r.minMargin = st.minMargin;
                r.strict = r.maxDev < kTolStrict && r.merges == 0 && r.alts == 0;
                r.startCode = startCode;
                r.nSym = st.n;
                std::memcpy(r.sym, st.sym, size_t(st.n));
                std::memcpy(r.symCost, st.symCost, sizeof(float) * size_t(st.n));
              }
            }
          }
          if (st.n >= kC128MaxSymbols) continue;
          // score all variants at this position first: the best one defines "no alternative used"
          int nOk = 0;
          float minC = 1e30f, secondC = 1e30f;
          int minSym = -1;
          auto tryVariant = [&](int d) {
            const Variant& dv = T.data[d];
            Score ds;
            if (!scoreVariant(ev, st.k, dv, st.unit, &ds)) return;
            okIdx[nOk] = int16_t(d);
            okScore[nOk++] = ds;
            if (ds.cost < minC) {
              if (dv.sym != minSym) secondC = minC;
              minC = ds.cost;
              minSym = dv.sym;
            } else if (ds.cost < secondC && dv.sym != minSym) {
              secondC = ds.cost;
            }
          };
          // plain symbols: only e2e vectors within the tolerance can score (LUT over integer vectors)
          if (st.k + 6 <= ev.ne - 1) {
            const float* Ek = ev.E + st.k;
            const float inv = 11.f / (Ek[6] - Ek[0]);
            int lo[4], hi[4];
            for (int q = 0; q < 4; ++q) {
              const float mq = (Ek[q + 2] - Ek[q]) * inv;
              lo[q] = std::max(2, int(std::ceil(mq - kTolSoft)));
              hi[q] = std::min(7, int(std::floor(mq + kTolSoft)));
            }
            for (int a0 = lo[0]; a0 <= hi[0]; ++a0)
              for (int a1 = lo[1]; a1 <= hi[1]; ++a1)
                for (int a2 = lo[2]; a2 <= hi[2]; ++a2)
                  for (int a3 = lo[3]; a3 <= hi[3]; ++a3) {
                    const int d = T.lut[((a0 * 8 + a1) * 8 + a2) * 8 + a3];
                    if (d >= 0) tryVariant(d);
                  }
          }
          // merged-narrow-element hypotheses only when no plain symbol fits well
          if (allowMerged && minC > 1.5f && si < 2)  // best two states only
            for (int q = 0; q < T.nMerged; ++q) tryVariant(T.merged[q]);
          for (int oi = 0; oi < nOk; ++oi) {
            const Variant& dv = T.data[okIdx[oi]];
            const Score& ds = okScore[oi];
            const float c = st.cost + ds.cost;
            if (nC == bs.B && c >= bs.cands[bs.B - 1].cost) continue;
            if (nC > 0 && c > bs.cands[0].cost + kBeamDelta) continue;
            if (!elementsClean(ev, st.k, dv.nEl)) continue;
            Cand cd;
            cd.cost = c;
            cd.unit = 0.7f * st.unit + 0.3f * ds.unit;
            cd.maxDev = std::max(st.maxDev, ds.maxDev);
            cd.parent = int16_t(si);
            cd.k = int16_t(st.k + dv.nEl);
            cd.sym = dv.sym;
            cd.merged = dv.merged;
            cd.alt = ds.cost > minC + kAltGap ? 1 : 0;
            cd.symCost = dv.sym == minSym ? std::min(secondC - ds.cost, 9.f) : (minC - ds.cost);
            insertCand(bs.cands, &nC, bs.B, cd);
          }
        }
        // drop candidates far behind the best
        while (nC > 1 && bs.cands[nC - 1].cost > bs.cands[0].cost + kBeamDelta) --nC;
        for (int i = 0; i < nC; ++i) {
          const Cand& cd = bs.cands[i];
          const State& p = bs.cur[cd.parent];
          State& ns = bs.next[i];
          ns.cost = cd.cost;
          ns.unit = cd.unit;
          ns.maxDev = cd.maxDev;
          ns.k = cd.k;
          ns.n = int16_t(p.n + 1);
          ns.merges = uint8_t(p.merges + cd.merged);
          ns.alts = uint8_t(p.alts + cd.alt);
          ns.minMargin = std::min(p.minMargin, cd.symCost);
          std::memcpy(ns.sym, p.sym, size_t(p.n));
          std::memcpy(ns.symCost, p.symCost, sizeof(float) * size_t(p.n));
          ns.sym[p.n] = cd.sym;
          ns.symCost[p.n] = cd.symCost;
        }
        // best partial = deepest, then cheapest
        if (!best->full && nC > 0) {
          const State& b0 = bs.next[0];
          if (b0.n > bestPartialDepth || (b0.n == bestPartialDepth && b0.cost < bestPartialCost)) {
            bestPartialDepth = b0.n;
            bestPartialCost = b0.cost;
            PassResult& r = *best;
            r.any = true;
            r.mode = mode;
            r.anchorPos = ev.E[k0];
            r.unit = b0.unit;
            r.cost = b0.cost;
            r.maxDev = b0.maxDev;
            r.merges = b0.merges;
            r.alts = b0.alts;
            r.minMargin = b0.minMargin;
            r.startCode = mode == Mode::FromStart ? anchorSym : 0;
            r.nSym = b0.n;
            std::memcpy(r.sym, b0.sym, size_t(b0.n));
            std::memcpy(r.symCost, b0.symCost, sizeof(float) * size_t(b0.n));
          }
        }
        State* tmp = bs.cur;
        bs.cur = bs.next;
        bs.next = tmp;
        nCur = nC;
      }
      if (best->full && best->strict && bestFullCost <= bestAnyCost + 1e-4f) return;
    }
  }
  finish();
}

// ---------------------------------------------------------------------------------------------
// Scanline sampling and edge extraction
// ---------------------------------------------------------------------------------------------
struct LineGeom {
  float ox, oy;  // sample 0 position
  float dx, dy;  // step vector (step * d)
  float bx, by;  // unit bar direction
  int n;
};

SE_NOINLINE void sampleLine(const ImageView& f, const uint8_t* mask, const LineGeom& g, int rows, float* prof,
                uint8_t* m) {
  const float half = 0.5f * (rows - 1);
  const float xmax = f.w - 1.001f, ymax = f.h - 1.001f;
  float last = 128.f;
  for (int i = 0; i < g.n; ++i) {
    const float cx = g.ox + g.dx * i, cy = g.oy + g.dy * i;
    float s = 0;
    uint8_t bad = 0;
    for (int r = 0; r < rows; ++r) {
      const float t = r - half;
      const float x = cx + g.bx * t, y = cy + g.by * t;
      if (!(x >= 0 && y >= 0 && x <= xmax && y <= ymax)) {
        bad = 1;
        break;
      }
      const int x0 = int(x), y0 = int(y);
      const float fx = x - x0, fy = y - y0;
      const uint8_t* r0 = f.data + ptrdiff_t(y0) * f.stride + x0;
      const uint8_t* r1 = r0 + f.stride;
      const float a = r0[0] + fx * (float(r0[1]) - r0[0]);
      const float b = r1[0] + fx * (float(r1[1]) - r1[0]);
      s += a + fy * (b - a);
      if (mask) {
        // nearest pixel only: the caller's mask is already dilated
        if (mask[ptrdiff_t(int(y + 0.5f)) * f.stride + int(x + 0.5f)] && !bad) bad = 2;
      }
    }
    if (bad == 1) {
      prof[i] = last;
      m[i] = 1;
    } else if (bad == 2) {
      last = prof[i] = s / rows;  // keep the value: glare is advisory (see the mask modes)
      m[i] = 2;
    } else {
      last = prof[i] = s / rows;
      m[i] = 0;
    }
  }
}

// ---- bar-following lines (worn / scratched / creased labels) -----------------------------------
// One scanline averages 5 rows, so every line meets another scratch. The mean of the whole bar height
// cancels them, but on a creased or tilted label the bars lean by a different amount along the code.
// The lean (px along the code per px along the bars) is fitted per knot: the slope whose sheared mean
// derivative has the most energy, smoothed along the code by dynamic programming.
constexpr int kWideLines = 3;      // whole height, then each half
constexpr int kWideKnots = 32;
constexpr int kWideRowsMax = 48;
constexpr int kLeanProbe = 8;      // probe lines of the lean fit
constexpr int kWideMinAnchored = 3;  // longest partial of the thin lines (symbols)
constexpr int kLeanSteps = 15;     // slopes tried on each side of 0

struct Lean {
  float slope[kWideKnots];
  float at(int i, int n) const {
    const float k = float(i) * (kWideKnots - 1) / float(std::max(1, n - 1));
    const int k0 = std::min(int(k), kWideKnots - 2);
    return slope[k0] + (k - float(k0)) * (slope[k0 + 1] - slope[k0]);
  }
};

// Mean over bar offsets [va, vb] (px from the line g) along the leaning bars.
SE_NOINLINE void sampleWide(const ImageView& f, const uint8_t* mask, const LineGeom& g, const Lean& lean, float ux, float uy,
                            float va, float vb, float* prof, uint8_t* m) {
  const int rows = std::clamp(int(vb - va) + 1, 2, kWideRowsMax);
  const float dv = (vb - va) / float(rows - 1);
  const float xmax = f.w - 1.001f, ymax = f.h - 1.001f;
  float last = 128.f;
  for (int i = 0; i < g.n; ++i) {
    const float sl = lean.at(i, g.n);
    const float sx = g.bx + ux * sl, sy = g.by + uy * sl;
    const float cx = g.ox + g.dx * i, cy = g.oy + g.dy * i;
    float s = 0;
    int cnt = 0, glare = 0;
    for (int r = 0; r < rows; ++r) {
      const float v = va + dv * r;
      const float x = cx + sx * v, y = cy + sy * v;
      if (!(x >= 0 && y >= 0 && x <= xmax && y <= ymax)) continue;
      const int x0 = int(x), y0 = int(y);
      const float fx = x - x0, fy = y - y0;
      const uint8_t* r0 = f.data + ptrdiff_t(y0) * f.stride + x0;
      const uint8_t* r1 = r0 + f.stride;
      const float a = r0[0] + fx * (float(r0[1]) - r0[0]);
      s += a + fy * (r1[0] + fx * (float(r1[1]) - r1[0]) - a);
      ++cnt;
      if (mask) glare += mask[ptrdiff_t(int(y + 0.5f)) * f.stride + int(x + 0.5f)] != 0;
    }
    if (cnt * 2 > rows) last = s / float(cnt);
    prof[i] = last;
    m[i] = cnt * 2 <= rows ? 1 : (glare * 2 > cnt ? 2 : 0);
  }
}

// line: scratch of n floats + n bytes; buf: scratch of bufN floats.
SE_NOINLINE void fitLean(const ImageView& f, const LineGeom& g, float h, float step, float module, float* line, uint8_t* m,
                         float* buf, int bufN, Lean* out) {
  const int dec = std::max(std::max(1, int(1.f / step)), (g.n * (kLeanProbe + 1) + bufN - 1) / bufN);
  const int n = g.n / dec;
  float vk[kLeanProbe];
  for (int k = 0; k < kLeanProbe; ++k) {
    vk[k] = h * (-0.4f + 0.8f * float(k) / (kLeanProbe - 1));
    LineGeom gk = g;
    gk.ox += g.bx * vk[k], gk.oy += g.by * vk[k];
    sampleLine(f, nullptr, gk, 3, line, m);
    float* d = buf + size_t(k) * n;
    for (int i = 0; i < n; ++i) d[i] = line[std::min(g.n - 1, i * dec + dec)] - line[std::max(0, i * dec - dec)];
  }
  float* pre = buf + size_t(kLeanProbe) * n;
  constexpr int S = 2 * kLeanSteps + 1;
  const float ds = std::min(0.7f * module / h, 0.6f / kLeanSteps);  // 0.35 module at the bar ends
  const int win = std::max(8, int(14.f * module / (step * dec)));
  float E[S][kWideKnots];
  for (int s = 0; s < S; ++s) {
    int sh[kLeanProbe];
    for (int k = 0; k < kLeanProbe; ++k) sh[k] = int(std::lround(float(s - kLeanSteps) * ds * vk[k] / (step * dec)));
    float acc = 0;
    for (int i = 0; i < n; ++i) {
      float a = 0;
      for (int k = 0; k < kLeanProbe; ++k) a += buf[size_t(k) * n + std::clamp(i + sh[k], 0, n - 1)];
      pre[i] = acc += a * a;
    }
    for (int q = 0; q < kWideKnots; ++q) {
      const int c = q * (n - 1) / (kWideKnots - 1);
      E[s][q] = pre[std::min(n - 1, c + win)] - pre[std::max(0, c - win)];
    }
  }
  constexpr float kPen = 0.15f;  // energy share a slope change of one step must gain
  uint8_t from[kWideKnots][S];
  float D[S] = {};
  for (int q = 0; q < kWideKnots; ++q) {
    float mx = 1e-6f, nd[S];
    for (int s = 0; s < S; ++s) mx = std::max(mx, E[s][q]);
    for (int s = 0; s < S; ++s) {
      int bi = s;
      float b = D[s];
      for (int t = 0; t < S; ++t)
        if (D[t] - kPen * float(std::abs(t - s)) > b) b = D[t] - kPen * float(std::abs(t - s)), bi = t;
      from[q][s] = uint8_t(bi);
      nd[s] = b + E[s][q] / mx;
    }
    std::memcpy(D, nd, sizeof D);
  }
  int s = int(std::max_element(D, D + S) - D);
  for (int q = kWideKnots - 1; q >= 0; --q) {
    out->slope[q] = float(s - kLeanSteps) * ds;
    s = from[q][s];
  }
}

// Robust noise sigma of a profile (Immerkaer-style 1D: p - mean of neighbours at distance `sd`).
SE_NOINLINE float profileNoise(const float* p, const uint8_t* m, int n, int sd, float* tmp) {
  int k = 0;
  for (int i = sd; i < n - sd; i += 1) {
    if (m[i] | m[i - sd] | m[i + sd]) continue;
    tmp[k++] = std::fabs(p[i] - 0.5f * (p[i - sd] + p[i + sd]));
  }
  if (k < 16) return 2.f;
  // 20th percentile: dominated by flat samples (quiet zones, margins, wide elements) even when the
  // bars are dense. For |N(0, 1.5 s^2)|, p20 = 0.2533 * sqrt(1.5) * s.
  const int q = k / 5;
  std::nth_element(tmp, tmp + q, tmp + k);
  return tmp[q] / (0.2533f * std::sqrt(1.5f));
}

// Extracts alternating sub-pixel edges. Returns the edge count.
SE_NOINLINE int extractEdges(const float* d, const uint8_t* m, int n, float thr, float* E, int8_t* pol, float* strength,
                 int cap) {
  int ne = 0;
  for (int i = 1; i < n - 1; ++i) {
    const float v = d[i];
    const float a = std::fabs(v);
    if (a <= thr || m[i]) continue;
    const float al = std::fabs(d[i - 1]), ar = std::fabs(d[i + 1]);
    if (!(a >= al && a > ar)) continue;
    if ((d[i - 1] * v < 0) && (d[i + 1] * v < 0)) continue;
    const float den = al - 2 * a + ar;
    float off = den < 0 ? 0.5f * (al - ar) / den : 0.f;
    off = off > 0.5f ? 0.5f : (off < -0.5f ? -0.5f : off);
    const int8_t p = v < 0 ? -1 : 1;
    if (ne > 0 && pol[ne - 1] == p) {
      if (a > strength[ne - 1]) {
        E[ne - 1] = i + off;
        strength[ne - 1] = a;
      }
      continue;
    }
    if (ne >= cap) break;
    E[ne] = i + off;
    pol[ne] = p;
    strength[ne] = a;
    ++ne;
  }
  return ne;
}


// Gaussian kernel (same FIR machinery as the DoG). Returns the radius.
int makeGaussKernel(float sigma, float* k) {
  if (sigma < 0.3f) sigma = 0.3f;
  int R = int(std::ceil(3.f * sigma));
  R = R < 1 ? 1 : (R > 12 ? 12 : R);
  double sum = 0;
  for (int j = -R; j <= R; ++j) sum += k[j + R] = float(std::exp(-0.5 * j * j / (double(sigma) * sigma)));
  for (int j = 0; j < 2 * R + 1; ++j) k[j] = float(k[j] / sum);
  return R;
}

// Running max / min of s over [i-W, i+W] (van Herk / Gil-Werman would be O(n); W is small).
SE_NOINLINE void envelope(const float* s, const uint8_t* m, int n, int W, float* hi, float* lo, int32_t* dq) {
  (void)m;  // masked samples carry the sampled (or last valid) value, see sampleLine
  // running max / min over [i-W, i+W] with monotonic deques: O(n)
  for (int pass = 0; pass < 2; ++pass) {
    float* out = pass == 0 ? hi : lo;
    const float sgn = pass == 0 ? 1.f : -1.f;
    int head = 0, tail = 0;
    int j = 0;  // next sample to push
    for (int i = 0; i < n; ++i) {
      const int jEnd = i + W < n - 1 ? i + W : n - 1;
      for (; j <= jEnd; ++j) {
        while (tail > head && sgn * s[dq[tail - 1]] <= sgn * s[j]) --tail;
        dq[tail++] = j;
      }
      while (dq[head] < i - W) ++head;
      out[i] = s[dq[head]];
    }
  }
}

// Glare polarity flip (agent C): glossy ink reflects brighter than the paper on part of the code, so bars
// there are light. The paper level R(i) is a line fit (iterated on the samples near it, seeded at the
// histogram mode, see below; both over [fa, fb): the candidate's own span). Where the local min (window 2 W + 1) is near R and the local range is large (light bars
// on paper), the profile is folded about that local min (the paper between the bars): p -> lo - |p - lo|,
// so those bars become dark; elsewhere (dark bars, flat paper / quiet zones) it is left as is. Only when the
// line has both clearly light and clearly dark excursions (>= 3% of the samples each); returns false
// (profile untouched) otherwise. Mixed windows (light and dark bars): see below. hi / lo / dq: n-sample
// scratch.
SE_NOINLINE bool rectifyProfile(float* p, const uint8_t* m, int n, int fa, int fb, float sigP, int W, float* hi,
                                float* lo, int32_t* dq) {
  if (n < 64 || fb - fa < 64) return false;
  int hist[64] = {};
  for (int i = fa; i < fb; ++i)
    if (m[i] != 1) ++hist[std::clamp(int(p[i]) >> 2, 0, 63)];
  // seed: histogram mode; if that is in the darkest third (flat dark bars of a dense code), the mode above
  // the median instead (a brighter quiet zone would win above the median on real frames)
  int tot = 0, med = 0, p33 = 0, mb = 0;
  for (int b = 0; b < 64; ++b) tot += hist[b], mb = hist[b] > hist[mb] ? b : mb;
  for (int acc = 0; p33 < 63 && (acc += hist[p33]) * 3 < tot;) ++p33;
  for (int acc = 0; med < 63 && (acc += hist[med]) * 2 < tot;) ++med;
  if (mb < p33) {
    mb = med;
    for (int b = med + 1; b < 64; ++b) mb = hist[b] > hist[mb] ? b : mb;
  }
  const float band = std::max(12.f, 4.f * sigP);
  double c0 = 4.0 * mb + 2.0, c1 = 0;  // R(t) = c0 + c1 t, t in [-1, 1]
  const double ti = 2.0 / (n - 1);
  for (int it = 0; it < 3; ++it) {
    double s0 = 0, s1 = 0, s2 = 0, y0 = 0, y1 = 0;
    for (int i = fa; i < fb; ++i) {
      if (m[i] == 1) continue;
      const double t = i * ti - 1.0;
      if (std::fabs(p[i] - (c0 + c1 * t)) >= band) continue;
      s0 += 1, s1 += t, s2 += t * t, y0 += p[i], y1 += p[i] * t;
    }
    const double det = s0 * s2 - s1 * s1;
    if (s0 < 0.2 * (fb - fa) || det < 1e-9) return false;
    c0 = (y0 * s2 - s1 * y1) / det;
    c1 = (s0 * y1 - s1 * y0) / det;
  }
  // local paper level: per block of ~9 modules, the mean of the samples near the line fit (paper between the
  // bars drifts by more than the band over a code), linear between block centres
  constexpr int kMaxBlk = 256;
  const int B = std::max(2 * W, (n + kMaxBlk - 1) / kMaxBlk);
  const int nb = (n + B - 1) / B;
  float blk[kMaxBlk];
  for (int k = 0; k < nb; ++k) {
    float sum = 0;
    int cnt = 0;
    for (int i = k * B; i < std::min(n, (k + 1) * B); ++i) {
      const float R = float(c0 + c1 * (i * ti - 1.0));
      if (m[i] != 1 && std::fabs(p[i] - R) < band) sum += p[i], ++cnt;
    }
    blk[k] = cnt * 8 >= B ? sum / cnt : float(c0 + c1 * ((k * B + 0.5 * B) * ti - 1.0));
  }
  auto Rl = [&](int i) {
    const float x = (i + 0.5f) / B - 0.5f;
    const int k = std::clamp(int(std::floor(x)), 0, nb - 1), k1 = std::min(k + 1, nb - 1);
    const float f = std::clamp(x - k, 0.f, 1.f);
    return blk[k] + f * (blk[k1] - blk[k]);
  };
  // light runs: maximal runs above the local paper level, no wider than ~5 modules (W ~ 4.5 modules), peaking
  // more than D above it: light bars, or the light part of a bar whose polarity flips inside it. Folded about
  // the paper level (2 R - p, continuous at the run ends). Wider runs are paper (a brighter quiet zone).
  (void)hi, (void)lo, (void)dq;
  const float D = 2 * band;
  int nLight = 0, nDark = 0;
  for (int pass = 0; pass < 2; ++pass) {
    for (int i = 0; i < n;) {
      const float Ri = Rl(i);
      if (p[i] <= Ri) {
        nDark += pass == 0 && m[i] != 1 && p[i] < Ri - D;
        ++i;
        continue;
      }
      int j = i;
      float peak = 0;
      while (j < n && p[j] > Rl(j)) peak = std::max(peak, p[j] - Rl(j)), ++j;
      if (j - i <= W + W / 8 && peak > D)
        for (int k = i; k < j; ++k) {
          if (pass == 0) nLight += p[k] > Rl(k) + D;
          else p[k] = 2 * Rl(k) - p[k];
        }
      i = j;
    }
    if (pass == 0) {
      if (detail::g_code128Debug >= 2)
        std::printf(" rectify n %d paper %.0f..%.0f band %.1f light %d dark %d\n", n, c0 - c1, c0 + c1, band, nLight, nDark);
      if (nLight * 33 < n || nDark * 33 < n) return false;
    }
  }
  return true;
}

// Moves each edge to the crossing of the local mid level (envelope midpoint) within the span
// bracketed by its neighbouring edges. Unbiased for symmetric blur where peak positions are not.
SE_NOINLINE void refineEdgesMidLevel(const float* s, const float* hi, const float* lo, int n, float* E, int ne) {
  for (int k = 0; k < ne; ++k) {
    const int c = int(E[k] + 0.5f);
    if (c <= 0 || c >= n - 1) continue;
    const float amp = hi[c] - lo[c];
    if (amp <= 1e-3f) continue;
    const float lim0 = k > 0 ? 0.5f * (E[k - 1] + E[k]) : E[k] - 6.f;
    const float lim1 = k + 1 < ne ? 0.5f * (E[k] + E[k + 1]) : E[k] + 6.f;
    const int a = lim0 < 1 ? 1 : int(lim0);
    const int b = lim1 > n - 2 ? n - 2 : int(lim1);
    float best = 1e30f, pos = E[k];
    for (int i = a; i < b; ++i) {
      const float t0 = s[i] - 0.5f * (hi[i] + lo[i]);
      const float t1 = s[i + 1] - 0.5f * (hi[i + 1] + lo[i + 1]);
      if ((t0 <= 0) == (t1 <= 0)) continue;
      const float x = i + t0 / (t0 - t1);
      const float d = std::fabs(x - E[k]);
      if (d < best) best = d, pos = x;
    }
    if (best < 1e29f) E[k] = pos;
  }
  // keep strictly increasing
  for (int k = 1; k < ne; ++k)
    if (E[k] <= E[k - 1] + 0.05f) E[k] = E[k - 1] + 0.05f;
}

// Removes "notches": a narrow element whose luminance never reaches its side of the local mid level
// (a speck or sparkle inside a bar or space, e.g. metallic / glare-textured ink), with both of its
// edges, so the neighbouring element becomes one. Polarity-agnostic: the element's side is given by
// its bounding edges, and the envelope mid level works for dark-on-light and light-on-dark alike.
// Returns the new edge count.
SE_NOINLINE int pruneNotches(const float* s, const float* hi, const float* lo, int n, float maxW, float* E, int8_t* pol,
                             float* strength, int ne) {
  int out = 0;
  for (int k = 0; k < ne; ++k) {
    if (k + 1 < ne && out > 0 && E[k + 1] - E[k] < maxW) {
      // element between E[k] and E[k + 1]: light if E[k] is dark->light (+1)
      const bool light = pol[k] > 0;
      const int a = std::max(0, int(std::ceil(E[k]))), b = std::min(n - 1, int(std::floor(E[k + 1])));
      if (b >= a) {
        float ext = light ? -1e30f : 1e30f;
        for (int i = a; i <= b; ++i) ext = light ? std::max(ext, s[i]) : std::min(ext, s[i]);
        const int c = std::clamp(int(0.5f * (E[k] + E[k + 1]) + 0.5f), 0, n - 1);
        const float amp = hi[c] - lo[c];
        // shallow: within 35% of the amplitude from the surrounding element's level (a blurred real
        // narrow element of a small-module code still swings further)
        const bool notch = light ? ext < lo[c] + 0.35f * amp : ext > hi[c] - 0.35f * amp;
        // not next to saturation: inside a glare halo the swing is compressed, not notched
        if (notch && amp > 1e-3f && hi[c] < 240.f) {
          ++k;  // drop E[k] and E[k + 1]
          continue;
        }
      }
    }
    E[out] = E[k], pol[out] = pol[k], strength[out] = strength[k];
    ++out;
  }
  return out;
}

// ---------------------------------------------------------------------------------------------
// Model-based (template) line decoder for heavy blur (level >= 1).
// The profile is modelled as  y(x) = a + c * (bars (x) blurred by K), K = Gaussian(sigma) (x) box(L),
// with (a, c) fitted by least squares per window. Symbols are decoded by comparing the residual of
// every candidate symbol, so it keeps working when blur has erased the narrow edges.
// ---------------------------------------------------------------------------------------------
constexpr int kKernTab = 256;

struct Kern {
  float tab[kKernTab];  // step response S(t), t in [-R, R]
  float R, inv;         // half range (samples), entries per sample
};

// Phi and its integral G(x) = x Phi(x) + phi(x), tabulated once (no erf/exp per kernel build).
struct NormTables {
  static constexpr int kN = 4097;
  static constexpr float kLim = 8.f;
  float phi[kN], G[kN];
  NormTables() {
    for (int i = 0; i < kN; ++i) {
      const double x = -kLim + 2.0 * kLim * i / (kN - 1);
      const double P = 0.5 * (1.0 + std::erf(x * 0.70710678118));
      phi[i] = float(P);
      G[i] = float(x * P + 0.39894228 * std::exp(-0.5 * x * x));
    }
  }
  static float lookup(const float* t, float x) {
    if (x <= -kLim) return t == nullptr ? 0.f : t[0];
    if (x >= kLim) return t[kN - 1] + (t == nullptr ? 0.f : 0.f);
    const float f = (x + kLim) * ((kN - 1) / (2.f * kLim));
    const int i = int(f);
    const float w = f - i;
    return t[i] + w * (t[i + 1] - t[i]);
  }
};

const NormTables& normTables() {
  static const NormTables t;
  return t;
}

inline float Phi(float x) { return x >= NormTables::kLim ? 1.f : NormTables::lookup(normTables().phi, x); }
inline float Gint(float x) {
  if (x >= NormTables::kLim) return x;      // G(x) -> x for large x
  if (x <= -NormTables::kLim) return 0.f;   // G(x) -> 0
  return NormTables::lookup(normTables().G, x);
}

void makeKern(float sig, float box, Kern* k) {  // in samples
  sig = sig < 0.25f ? 0.25f : sig;
  k->R = 0.5f * box + 3.f * sig + 0.5f;
  k->inv = float(kKernTab - 1) / (2.f * k->R);
  const float is = 1.f / sig;
  for (int i = 0; i < kKernTab; ++i) {
    const float t = -k->R + i / k->inv;
    float v;
    if (box < 0.05f) v = Phi(t * is);
    else v = sig / box * (Gint((t + 0.5f * box) * is) - Gint((t - 0.5f * box) * is));
    k->tab[i] = v < 0 ? 0 : (v > 1 ? 1 : v);
  }
}

inline float kernS(const Kern& k, float t) {
  if (t <= -k.R) return 0.f;
  if (t >= k.R) return 1.f;
  const float f = (t + k.R) * k.inv;
  const int i = int(f);
  const float w = f - i;
  return k.tab[i] + w * (k.tab[i + 1 < kKernTab ? i + 1 : i] - k.tab[i]);
}

// Least-squares fit of y ~ a + c * model over samples [wa, wb]; edges E (sorted) with signs sg
// (+1 = bar starts, -1 = bar ends), light before the first edge. Returns SSE (1e30 if c >= 0).
SE_NOINLINE float synthSSE(const float* y, const uint8_t* m, int n, int wa, int wb, const float* E, const int8_t* sg, int ne,
               const Kern& k, int* nUsed, int stride = 1) {
  wa = wa < 0 ? 0 : wa;
  wb = wb > n - 1 ? n - 1 : wb;
  double sy = 0, sb = 0, sbb = 0, syb = 0, syy = 0;
  int cnt = 0;
  int jFull = 0;    // edges with E < x - R contribute fully
  float base = 0;
  for (int x = wa; x <= wb; x += stride) {
    while (jFull < ne && E[jFull] < x - k.R) base += sg[jFull++];
    if (m[x]) continue;
    float b = base;
    for (int j = jFull; j < ne && E[j] <= x + k.R; ++j) b += sg[j] * kernS(k, x - E[j]);
    const double v = y[x];
    sy += v, sb += b, sbb += double(b) * b, syb += v * b, syy += v * v;
    ++cnt;
  }
  if (nUsed) *nUsed = cnt;
  if (cnt < 4) return 1e30f;
  const double mb = sb / cnt, my = sy / cnt;
  const double vb = sbb / cnt - mb * mb, cyb = syb / cnt - my * mb, vy = syy / cnt - my * my;
  if (vb < 1e-6) return 1e30f;
  const double c = cyb / vb;
  if (c >= 0) return 1e30f;
  const double sse = (vy - c * cyb) * cnt;
  return float(sse < 0 ? 0 : sse);
}

struct TemplEdges {
  float E[64];
  int8_t sg[64];
  int ne = 0;
  void addPattern(const uint8_t* w, int L, float x, float u) {  // starts with a bar at x
    for (int i = 0; i < L && ne < 64; ++i) {
      E[ne] = x;
      sg[ne++] = (i & 1) ? -1 : 1;
      x += w[i] * u;
    }
    if (ne < 64) {  // end of the pattern: back to light if it ended with a bar (odd length)
      if (L & 1) E[ne] = x, sg[ne++] = -1;
    }
  }
};

// Symbol windows: data symbol i (1-based) starts at x0 + 11 * i * u.
struct TemplateResult {
  bool ok = false;
  int startCode = 0;
  int N = 0;
  uint8_t sym[kC128MaxSymbols];
  float margin[kC128MaxSymbols];
  float minMargin = 0;
  float x0 = 0, x1 = 0, unit = 0;
  float fitRms = 0;  // residual rms / noise
};

void patternOf(int code, uint8_t* w, int* L) {
  if (code == kStop) {
    std::memcpy(w, kStopPattern, 7);
    *L = 7;
  } else {
    std::memcpy(w, kPatterns[code], 6);
    *L = 6;
  }
}

// Builds edges for codes [from, to] (indices into seq: 0 = start, 1..N data, N+1 = stop) plus,
// optionally, a 1-module bar after `to` (unknown right neighbour).
void buildEdges(const int* seq, int from, int to, float x0, float u, bool tailBar, TemplEdges* te) {
  te->ne = 0;
  for (int i = from; i <= to; ++i) {
    uint8_t w[7];
    int L;
    patternOf(seq[i], w, &L);
    // stop is 13 modules (7 elements, ends with a bar): addPattern closes it
    te->addPattern(w, L, x0 + 11.f * i * u, u);
    if (L == 6 && te->ne > 0) {
      // 6-element symbols end with a space: nothing to close
    }
  }
  if (tailBar && te->ne + 2 <= 64) {
    const float xs = x0 + 11.f * (to + 1) * u;
    te->E[te->ne] = xs, te->sg[te->ne++] = 1;
    te->E[te->ne] = xs + u, te->sg[te->ne++] = -1;
  }
}

// Resumable state of one templateDecode run (one scanline, one direction). Positions are samples in
// the traversal frame. Stored in Code128Resume between calls (see TmplStateBytes check below).
struct TmplState {
  uint8_t phase = 0;  // 0 = extent selection, 1 = kernel fit, 2 = kernel shifts it 0, 3 = shifts it 1,
                      // 4 = symbols
  int16_t ra = 0, rb = -1;  // selection: next cluster run (rb -1 = start of run ra)
  int16_t pass = 0, sym = 1;  // symbols: next (pass, symbol)
  int32_t evalBudget = 900;
  int32_t bestN = -1, bestStart = -1;
  float best = 1e30f, bestSig = 0, bestBox = 0;
  float x0e = 0, x1e = 0, x0 = 0, x1 = 0, u = 0;
  uint8_t seq[kC128MaxSymbols + 2];
  uint8_t nKeep[kC128MaxSymbols + 2];
  uint8_t keep[kC128MaxSymbols + 2][8];
  int32_t cntW[kC128MaxSymbols + 2];
  float sseBest[kC128MaxSymbols + 2], sse2[kC128MaxSymbols + 2];
  void shift(float d) { x0e += d, x1e += d, x0 += d, x1 += d; }
};

struct Poll {
  bool (*fn)(void*) = nullptr;
  void* ctx = nullptr;
  bool operator()() const { return fn && fn(ctx); }
};

// Returns false when suspended by poll() (state in *st, resume with the same st); true when done
// (out->ok says whether it read). st must start default-constructed.
SE_NOINLINE bool templateDecode(const float* y, const uint8_t* m, int n, const float* E, int ne, float uLo, float uHi,
                    float noise, int level, TmplState* st, const Poll& poll, TemplateResult* out) {
  out->ok = false;
  if (ne < 16) return true;
  static const float sigF[] = {0.25f, 0.5f, 0.8f, 1.2f};  // x unit
  static const float boxF[] = {0.f, 1.f, 1.5f, 2.f, 2.7f};  // x unit
  TmplState& S = *st;
  Kern kernObj;
  Kern* kern = &kernObj;
  int seq[kC128MaxSymbols + 2];
  TemplEdges te;
  // normalized (per-sample) residual of the start and stop windows
  auto endWindowsSSE = [&](int N, int sc, float x0, float x1, const Kern& k, int stride = 1) {
    const float u = (x1 - x0) / (11.f * N + 24.f);
    seq[0] = sc;
    seq[N + 1] = kStop;
    buildEdges(seq, 0, 0, x0, u, true, &te);
    int c1 = 0, c2 = 0;
    float sse = synthSSE(y, m, n, int(x0 - 4 * u), int(x0 + 11.5f * u), te.E, te.sg, te.ne, k, &c1, stride);
    te.ne = 0;
    te.addPattern(kStopPattern, 7, x1 - 13.f * u, u);
    sse += synthSSE(y, m, n, int(x1 - 13.5f * u), int(x1 + 4 * u), te.E, te.sg, te.ne, k, &c2, stride);
    return c1 + c2 > 0 ? sse / float(c1 + c2) : 1e30f;
  };
  // ---- stage 1: extent, N and start code (one Gaussian) ----
  if (S.phase == 0) {
    // ---- code extent candidates: contiguous runs of edge clusters (gaps > 7 modules split) ----
    // split generously (4 estimated modules): runs of clusters are searched below, so over-splitting
    // is harmless, while under-splitting would merge label/background edges into the code
    const float gapMax = 4.f * uLo / 0.4f;
    const float qzMin = 5.f * uLo;  // ~2-3 true modules: extents must be bounded by light gaps
    constexpr int kMaxClusters = 32;
    int cs[kMaxClusters], ce[kMaxClusters], nc = 0;
    {
      int a = 0;
      for (int i = 1; i <= ne && nc < kMaxClusters; ++i)
        if (i == ne || E[i] - E[i - 1] > gapMax) cs[nc] = a, ce[nc++] = i - 1, a = i;
    }
    if (detail::g_code128Debug && S.ra == 0 && S.rb < 0)
      std::printf("   tmpl clusters %d of %d edges  uLo %.2f uHi %.2f\n", nc, ne, uLo, uHi);
    // selection-stage kernels sigma = 0.5 u, cached in log-spaced u bins (5% apart)
    constexpr int kBins = 128;  // global log2-spaced u bins (5%), u in samples from ~0.1 to ~50
    static thread_local Kern binK[kBins];
    static thread_local bool binOk[kBins] = {};
    auto kernFor = [&](float u) -> const Kern& {
      int b = int(std::lround(std::log(u) / 0.05f)) + 46;
      b = b < 0 ? 0 : (b >= kBins ? kBins - 1 : b);
      if (!binOk[b]) makeKern(0.5f * std::exp(0.05f * (b - 46)), 0.f, &binK[b]), binOk[b] = true;
      return binK[b];
    };
    // hard budget on the selection stage (random textures produce many cluster runs);
    // poll every ~48 evaluations, between cluster runs
    int polled = S.evalBudget;
    for (int ra = S.ra; ra < nc && S.evalBudget > 0; ++ra) {
      if (ra > 0 && E[cs[ra]] - E[ce[ra - 1]] < qzMin) continue;  // needs a quiet zone before
      for (int rb = (ra == S.ra && S.rb >= 0) ? S.rb : ra; rb < nc; ++rb) {
        if (polled - S.evalBudget >= 48) {
          polled = S.evalBudget;
          if (poll()) {
            S.ra = int16_t(ra), S.rb = int16_t(rb);
            return false;
          }
        }
        if (rb + 1 < nc && E[cs[rb + 1]] - E[ce[rb]] < qzMin) continue;  // and after
        if (ce[rb] - cs[ra] < 12) continue;
        const float xa = E[cs[ra]], xb = E[ce[rb]];
        const float Lc = xb - xa;
        for (int N = 1; N <= kC128MaxSymbols - 2; ++N) {
          const float u = Lc / (11.f * N + 24.f);
          if (u < uLo || u > uHi) continue;
          const Kern& kN = kernFor(u);
          if ((S.evalBudget -= 3) < 0) break;
          for (int sc = kStartA; sc <= kStartC; ++sc) {
            const float e = endWindowsSSE(N, sc, xa, xb, kN, std::max(1, int(u / 2.f)));
            if (e < S.best) S.best = e, S.bestN = N, S.bestStart = sc, S.bestSig = 0.5f, S.x0e = xa, S.x1e = xb;
          }
        }
      }
    }
    if (S.bestN < 0) return true;
    S.u = (S.x1e - S.x0e) / (11.f * S.bestN + 24.f);
    S.x0 = S.x0e, S.x1 = S.x1e;
    S.phase = 1;
    if (poll()) return false;
  }
  const int N = S.bestN;
  // ---- stage 2: kernel (Gaussian x box) and outer-edge shifts ----
  while (S.phase >= 1 && S.phase <= 3) {
    const float u = S.u;
    if (S.phase == 1) {
      for (float sf : sigF)
        for (float bf : boxF) {
          makeKern(sf * u, bf * u, kern);
          const float e = endWindowsSSE(N, S.bestStart, S.x0, S.x1, *kern);
          if (e < S.best) S.best = e, S.bestSig = sf, S.bestBox = bf;
        }
    } else {
      makeKern(S.bestSig * u, S.bestBox * u, kern);
      float bx0 = S.x0, bx1 = S.x1;
      for (int d0 = -3; d0 <= 3; ++d0)
        for (int d1 = -3; d1 <= 3; ++d1) {
          const float e = endWindowsSSE(N, S.bestStart, S.x0 + d0 * 0.25f * u, S.x1 + d1 * 0.25f * u, *kern);
          if (e < S.best) S.best = e, bx0 = S.x0 + d0 * 0.25f * u, bx1 = S.x1 + d1 * 0.25f * u;
        }
      S.x0 = bx0, S.x1 = bx1;
      S.u = (S.x1 - S.x0) / (11.f * N + 24.f);
    }
    ++S.phase;
    if (S.phase == 4) {
      for (int i = 1; i <= N; ++i) S.seq[i] = 0;
      S.pass = 0, S.sym = 1;
    }
    if (poll()) return false;
  }
  const float u = S.u, x0 = S.x0, x1 = S.x1;
  makeKern(S.bestSig * u, S.bestBox * u, kern);
  // ---- stage 3: symbols, left-to-right with an assumed 1-module bar on the right ----
  for (int i = 0; i <= N + 1; ++i) seq[i] = S.seq[i];
  seq[0] = S.bestStart;
  seq[N + 1] = kStop;
  const int passes = level >= 2 ? 3 : 2;
  const int fine = u >= 6.f ? 2 : 1;          // ~3 samples per module are enough for the exact fit
  const int coarse = std::max(fine, int(u / 1.5f));
  // poll every ~4 symbols of pass 0 (103 coarse fits each) / ~16 of later passes
  int work = 0;
  for (int pass = S.pass; pass < passes; ++pass) {
    for (int i = pass == S.pass ? S.sym : 1; i <= N; ++i) {
      if (work >= 16) {
        work = 0;
        if (poll()) {
          for (int k = 1; k <= N; ++k) S.seq[k] = uint8_t(seq[k]);
          S.pass = int16_t(pass), S.sym = int16_t(i);
          return false;
        }
      }
      work += pass == 0 ? 4 : 1;
      const float xs = x0 + 11.f * i * u;
      const bool lastPass = pass > 0;
      const int wa = int(xs - 1.5f * u), wb = int(xs + (lastPass ? 12.5f : 11.5f) * u);
      float b1 = 1e30f, b2 = 1e30f;
      int bs = -1, cnt = 0;
      // coarse pre-screen (every `coarse`-th sample) keeps the best kKeep symbols, then exact fit
      constexpr int kKeep = 8;
      uint8_t* keep = S.keep[i];
      float keepE[kKeep];
      int nk = pass == 0 ? 0 : S.nKeep[i];
      for (int c = 0; c < kStartA && pass == 0; ++c) {
        seq[i] = c;
        buildEdges(seq, i - 1, lastPass ? i + 1 : i, x0, u, !lastPass, &te);
        const float e = synthSSE(y, m, n, wa, wb, te.E, te.sg, te.ne, *kern, nullptr, coarse);
        if (nk < kKeep || e < keepE[nk - 1]) {
          int p = nk < kKeep ? nk++ : kKeep - 1;
          while (p > 0 && keepE[p - 1] > e) keep[p] = keep[p - 1], keepE[p] = keepE[p - 1], --p;
          keep[p] = uint8_t(c), keepE[p] = e;
        }
      }
      S.nKeep[i] = uint8_t(nk);
      for (int q = 0; q < nk; ++q) {
        const int c = keep[q];
        seq[i] = c;
        buildEdges(seq, i - 1, lastPass ? i + 1 : i, x0, u, !lastPass, &te);
        int nu = 0;
        const float e = synthSSE(y, m, n, wa, wb, te.E, te.sg, te.ne, *kern, &nu, fine);
        if (e < b1) b2 = b1, b1 = e, bs = c, cnt = nu;
        else if (e < b2) b2 = e;
      }
      if (bs < 0) return true;
      seq[i] = bs;
      S.sseBest[i] = b1;
      S.sse2[i] = b2;
      S.cntW[i] = cnt;
    }
  }
  // ---- checksum on the best path only, margins relative to the fit residual ----
  int sum = seq[0];
  for (int i = 1; i < N; ++i) sum += i * seq[i];
  if (detail::g_code128Debug) {
    std::printf("   tmpl N %d start %d sig %.2f box %.2f u %.2f seq:", N, S.bestStart, S.bestSig, S.bestBox, u);
    for (int i = 1; i <= N; ++i) std::printf(" %d", seq[i]);
    std::printf("  ck %d\n", sum % 103 == seq[N]);
  }
  if (sum % 103 != seq[N]) return true;
  double sseTot = 0;
  int cntTot = 0;
  for (int i = 1; i <= N; ++i) sseTot += S.sseBest[i], cntTot += S.cntW[i];
  const float resVar = cntTot ? float(sseTot / cntTot) : 0.f;
  const float varEff = std::max(noise * noise, resVar);
  // Short code whose symbols fit but whose ends do not: a wrong fit that passes the checksum by chance (blurred
  // bad-checksum fake, soak seed 77 clip 389: 5-10, real codes of 1.2 px modules: 0.7-1.8). All lines make the same wrong fit,
  // so more of them prove nothing. Long defocused codes also have poor ends (l1_defocus.pgm)
  if (N <= 4 && S.best > kTmplEnds * varEff) return true;
  out->minMargin = 1e30f;
  for (int i = 1; i <= N; ++i) {
    out->sym[i - 1] = uint8_t(seq[i]);
    out->margin[i - 1] = (S.sse2[i] - S.sseBest[i]) / varEff;
    out->minMargin = std::min(out->minMargin, out->margin[i - 1]);
  }
  out->ok = true;
  out->startCode = S.bestStart;
  out->N = N;
  out->x0 = x0, out->x1 = x1, out->unit = u;
  out->fitRms = std::sqrt(resVar) / std::max(noise, 1e-3f);
  return true;
}

// Cross-frame re-alignment of a model-based run: the shift D (samples, forward traversal) with
// new = old + D, voted over same-polarity edge pairs within +-maxShift (hist: 2 * maxShift + 1 ints).
// False when the best shift is not supported by at least half of the edges (another scene / scale).
bool alignEdges(const float* Eo, const int8_t* Po, int no, const float* En, const int8_t* Pn, int nn, int maxShift,
                int32_t* hist, float* D) {
  if (no < 8 || nn < 8) return false;
  const int S = maxShift, nb = 2 * S + 1;
  for (int b = 0; b < nb; ++b) hist[b] = 0;
  int j0 = 0;
  for (int i = 0; i < no; ++i) {
    while (j0 < nn && En[j0] < Eo[i] - float(S)) ++j0;
    for (int j = j0; j < nn && En[j] <= Eo[i] + float(S); ++j)
      if (Pn[j] == Po[i]) ++hist[int(std::lround(En[j] - Eo[i])) + S];
  }
  int bestB = -1, bestV = 0;
  for (int b = 1; b + 1 < nb; ++b) {
    const int v = hist[b - 1] + hist[b] + hist[b + 1];
    if (v > bestV) bestV = v, bestB = b;
  }
  if (bestB < 0 || 2 * bestV < std::min(no, nn)) return false;
  // refine: mean offset of the pairs in the peak (nearest new edge per old edge)
  const float c = float(bestB - S);
  double sum = 0;
  int cnt = 0;
  j0 = 0;
  for (int i = 0; i < no; ++i) {
    float bd = 2.f;
    while (j0 < nn && En[j0] < Eo[i] + c - 1.5f) ++j0;
    for (int j = j0; j < nn && En[j] <= Eo[i] + c + 1.5f; ++j)
      if (Pn[j] == Po[i] && std::fabs(En[j] - Eo[i] - c) < std::fabs(bd)) bd = En[j] - Eo[i] - c;
    if (bd < 2.f) sum += bd, ++cnt;
  }
  *D = c + (cnt ? float(sum / cnt) : 0.f);
  return true;
}

// ---------------------------------------------------------------------------------------------
// Scratch layout
// ---------------------------------------------------------------------------------------------
constexpr int kMaxEdges = kC128MaxLineSamples / 2;
constexpr int kMaxRecords = kC128MaxScanlines * 2 * 4;

struct Record {
  int8_t line;
  int8_t orient;   // +1: code start at low u
  uint8_t mode;    // Mode
  uint8_t full;
  uint8_t strict;
  uint8_t merges;
  uint8_t alts;
  uint8_t est;     // sigma index * 2 + edge method
  uint8_t ckN, ckStart;  // PassResult::ckN / ckStart
  float minMargin;
  int16_t nSym;
  int16_t startCode;
  float wAnchor;   // o * u (px) of the anchor outer edge
  float wEnd;      // full only
  float unitPx;
  float cost, maxDev;
  uint8_t sym[kC128MaxSymbols];
  float symCost[kC128MaxSymbols];
};

struct Layout {
  size_t prof, mask, maskPrefF, maskPrefR, deriv, tmp, smooth, envHi, envLo, tmask, edgesE, edgesP, edgesS, revE, revP, states, cands,
      records, votes, total;
};

static_assert(sizeof(Record) <= kC128ResumeRecordBytes && alignof(Record) <= 8, "Code128Resume record storage");
static_assert(sizeof(TmplState) <= kC128TmplStateBytes && alignof(TmplState) <= 8, "Code128Resume run state storage");

inline size_t al64(size_t v) { return (v + 63) & ~size_t(63); }

Layout layoutFor(const Code128Options& opt) {
  Layout L{};
  const int B = std::clamp(opt.beamWidth, 1, kC128MaxBeam);
  const size_t S = kC128MaxLineSamples;
  size_t o = 0;
  L.prof = o;      o = al64(o + sizeof(float) * S);
  L.mask = o;      o = al64(o + S);
  L.maskPrefF = o; o = al64(o + sizeof(uint16_t) * (S + 1));
  L.maskPrefR = o; o = al64(o + sizeof(uint16_t) * (S + 1));
  L.deriv = o;     o = al64(o + sizeof(float) * S);
  L.tmp = o;       o = al64(o + sizeof(float) * S);
  L.smooth = o;    o = al64(o + sizeof(float) * S);
  L.envHi = o;     o = al64(o + sizeof(float) * S);
  L.envLo = o;     o = al64(o + sizeof(float) * S);
  L.tmask = o;     o = al64(o + S);
  L.edgesE = o;    o = al64(o + sizeof(float) * kMaxEdges);
  L.edgesP = o;    o = al64(o + kMaxEdges);
  L.edgesS = o;    o = al64(o + sizeof(float) * kMaxEdges);
  L.revE = o;      o = al64(o + sizeof(float) * kMaxEdges);
  L.revP = o;      o = al64(o + kMaxEdges);
  L.states = o;    o = al64(o + sizeof(State) * 2 * B);
  L.cands = o;     o = al64(o + sizeof(Cand) * B);
  L.records = o;   o = al64(o + sizeof(Record) * kMaxRecords);
  L.votes = o;     o = al64(o + sizeof(float) * (kC128MaxSymbols + 1) * 103);
  L.total = o + 64;
  return L;
}

void fillResultText(DecodeResult& res, const uint8_t* codes, int nCodes, const Code128Options& opt,
                    Code128Info* info) {
  int len = 0;
  bool gs1 = false, ri = false;
  detail::code128CodesToText(codes, nCodes, opt.gs1Prefix, res.text, kMaxTextBytes, &len, &gs1, &ri);
  res.textLen = len;
  if (info) {
    info->gs1 = gs1;
    info->readerInit = ri;
    info->nCodes = nCodes;
    std::memcpy(info->codes, codes, size_t(nCodes));
  }
}

}  // namespace

// ---------------------------------------------------------------------------------------------
// Public helpers
// ---------------------------------------------------------------------------------------------
namespace detail {

int g_code128Debug = 0;
int g_c128Notch = 0;  // off: +2 soak false reads per 100k (fake-code128), no real-clip read gained
int g_stitchStopCheck = 1;
int g_c128Erasure = 1;
int g_c128Rectify = 0;
int g_c128Wide = 1;
void (*g_c128AcceptHook)(const DecodeResult&, const Code128Info&) = nullptr;

float moduleFromEdges(const float* edges, int n, float* tmp) {
  if (n < 24) return 0;  // too few elements for a stable percentile
  for (int i = 0; i + 1 < n; ++i) tmp[i] = edges[i + 1] - edges[i];
  const int q = (n - 1) / 4;
  std::nth_element(tmp, tmp + q, tmp + n - 1);
  return tmp[q];
}

int makeDogKernel(float sigma, float* k) {
  if (sigma < 0.3f) sigma = 0.3f;
  int R = int(std::ceil(3.f * sigma));
  if (R < 1) R = 1;
  if (R > 12) R = 12;
  double norm = 0;
  for (int j = -R; j <= R; ++j) {
    const double g = std::exp(-0.5 * j * j / (double(sigma) * sigma));
    k[j + R] = float(j * g);
    norm += j * j * g;
  }
  for (int j = 0; j < 2 * R + 1; ++j) k[j] = float(k[j] / norm);
  return R;
}

void dogFilterScalar(const float* in, int n, const float* k, int R, float* out) {
  for (int i = 0; i < n; ++i) {
    float acc = 0;
    for (int j = -R; j <= R; ++j) {
      int idx = i + j;
      idx = idx < 0 ? 0 : (idx >= n ? n - 1 : idx);
      acc += k[j + R] * in[idx];
    }
    out[i] = acc;
  }
}

void dogFilter(const float* in, int n, const float* k, int R, float* out) {
#if defined(__wasm_simd128__)
  if (n < 2 * R + 8) {
    dogFilterScalar(in, n, k, R, out);
    return;
  }
  // borders with clamping: scalar (same summation order as the reference)
  for (int i = 0; i < R; ++i) {
    float acc = 0;
    for (int j = -R; j <= R; ++j) {
      int idx = i + j;
      idx = idx < 0 ? 0 : idx;
      acc += k[j + R] * in[idx];
    }
    out[i] = acc;
  }
  int i = R;
  for (; i + 4 <= n - R; i += 4) {
    v128_t acc = wasm_f32x4_splat(0.f);
    for (int j = -R; j <= R; ++j)
      acc = wasm_f32x4_add(acc, wasm_f32x4_mul(wasm_f32x4_splat(k[j + R]), wasm_v128_load(in + i + j)));
    wasm_v128_store(out + i, acc);
  }
  for (; i < n; ++i) {
    float acc = 0;
    for (int j = -R; j <= R; ++j) {
      int idx = i + j;
      idx = idx >= n ? n - 1 : idx;
      acc += k[j + R] * in[idx];
    }
    out[i] = acc;
  }
#else
  // same summation order as dogFilterScalar (bit-identical), but no index clamping in the interior
  if (n < 2 * R + 1) {
    dogFilterScalar(in, n, k, R, out);
    return;
  }
  for (int i = 0; i < n; ++i) {
    if (i == R) {
      for (; i < n - R; ++i) {
        float acc = 0;
        const float* p = in + i - R;
        for (int j = 0; j <= 2 * R; ++j) acc += k[j] * p[j];
        out[i] = acc;
      }
      if (i >= n) break;
    }
    float acc = 0;
    for (int j = -R; j <= R; ++j) {
      int idx = i + j;
      idx = idx < 0 ? 0 : (idx >= n ? n - 1 : idx);
      acc += k[j + R] * in[idx];
    }
    out[i] = acc;
  }
#endif
}

bool code128CodesToText(const uint8_t* codes, int nCodes, bool gs1Prefix, char* text, int cap, int* lenOut,
                        bool* gs1Out, bool* readerInit) {
  *lenOut = 0;
  *gs1Out = false;
  *readerInit = false;
  if (nCodes < 2) return false;
  const int start = codes[0];
  if (start < kStartA || start > kStartC) return false;
  int codeSet = 204 - start;  // 101 A, 100 B, 99 C
  bool shift = false, fnc4All = false, fnc4Next = false, havePosFnc1 = false;
  int len = 0;
  bool gs1 = false;
  auto put = [&](int ch) -> bool {
    if (ch >= 128) {  // Latin-1 -> UTF-8
      if (len + 2 > cap) return false;
      text[len++] = char(0xC0 | (ch >> 6));
      text[len++] = char(0x80 | (ch & 0x3F));
      return true;
    }
    if (len + 1 > cap) return false;
    text[len++] = char(ch);
    return true;
  };
  int dataChars = 0;  // characters emitted (excluding the ]C1 prefix)
  const int nData = nCodes - 1;  // excluding checksum
  for (int i = 1; i < nData; ++i) {
    const int code = codes[i];
    if (code >= kStartA) return false;
    auto fnc1 = [&](bool isC) -> bool {
      if (!havePosFnc1 && dataChars == 0) {
        gs1 = true;
        havePosFnc1 = true;
        if (gs1Prefix) {
          if (len + 3 > cap) return false;
          text[len++] = ']';
          text[len++] = 'C';
          text[len++] = '1';
        }
        return true;
      }
      if (!havePosFnc1 && ((isC && dataChars == 2) || (!isC && dataChars == 1))) {
        havePosFnc1 = true;  // AIM position (]C2): no data char
        return true;
      }
      ++dataChars;
      return put(29);
    };
    if (codeSet == kCodeC) {
      if (code < 100) {
        if (!put('0' + code / 10) || !put('0' + code % 10)) return false;
        dataChars += 2;
      } else if (code == kFnc1) {
        if (!fnc1(true)) return false;
      } else {
        codeSet = code;
      }
      continue;
    }
    const bool unshift = shift;
    switch (code) {
      case kFnc1:
        if (!fnc1(false)) return false;
        break;
      case kFnc2:
        break;
      case kFnc3:
        *readerInit = true;
        break;
      case kShift:
        if (shift) return false;
        shift = true;
        codeSet = codeSet == kCodeA ? kCodeB : kCodeA;
        break;
      case kCodeA:
      case kCodeB:
        if (codeSet == code) {
          if (fnc4Next) fnc4All = !fnc4All;
          fnc4Next = !fnc4Next;
        } else {
          codeSet = code;
        }
        break;
      case kCodeC:
        codeSet = kCodeC;
        break;
      default: {
        int off;
        if (codeSet == kCodeA && code >= 64)
          off = fnc4All == fnc4Next ? -64 : +64;
        else
          off = fnc4All == fnc4Next ? ' ' : ' ' + 128;
        if (!put(code + off)) return false;
        ++dataChars;
        fnc4Next = false;
      }
    }
    if (unshift) {
      codeSet = codeSet == kCodeA ? kCodeB : kCodeA;
      shift = false;
    }
  }
  *lenOut = len;
  *gs1Out = gs1;
  return true;
}

}  // namespace detail

size_t decodeCode128ScratchBytes(const Code128Options& opt) { return layoutFor(opt).total; }

// ---------------------------------------------------------------------------------------------
// Main entry
// ---------------------------------------------------------------------------------------------
DecodeResult decodeCode128(const ImageView& frame, const Candidate& cand, const Code128Options& optIn,
                           const uint8_t* glareMask, uint8_t* scratchIn, size_t scratchBytes, Code128Info* info) {
  DecodeResult res;
  res.status = Status::NotFound;
  if (info) *info = Code128Info{};
  if (!frame.data || frame.w < 8 || frame.h < 8) {
    res.status = Status::InvalidArgument;
    return res;
  }
  Code128Options opt = optIn;
  opt.numScanlines = std::clamp(opt.numScanlines, 1, kC128MaxScanlines);
  opt.beamWidth = std::clamp(opt.beamWidth, 1, kC128MaxBeam);
  opt.rowsPerLine = std::clamp(opt.rowsPerLine, 1, 7);
  const Layout L = layoutFor(opt);
  if (!scratchIn || scratchBytes < L.total) {
    res.status = Status::OutOfMemory;
    return res;
  }
  uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratchIn) + 63) & ~uintptr_t(63));
  float* prof = reinterpret_cast<float*>(base + L.prof);
  uint8_t* mask = base + L.mask;
  uint16_t* mprefF = reinterpret_cast<uint16_t*>(base + L.maskPrefF);
  uint16_t* mprefR = reinterpret_cast<uint16_t*>(base + L.maskPrefR);
  float* deriv = reinterpret_cast<float*>(base + L.deriv);
  float* tmp = reinterpret_cast<float*>(base + L.tmp);
  float* smooth = reinterpret_cast<float*>(base + L.smooth);
  float* envHi = reinterpret_cast<float*>(base + L.envHi);
  float* envLo = reinterpret_cast<float*>(base + L.envLo);
  uint8_t* tmask = base + L.tmask;
  float* EF = reinterpret_cast<float*>(base + L.edgesE);
  int8_t* PF = reinterpret_cast<int8_t*>(base + L.edgesP);
  float* SF = reinterpret_cast<float*>(base + L.edgesS);
  float* ER = reinterpret_cast<float*>(base + L.revE);
  int8_t* PR = reinterpret_cast<int8_t*>(base + L.revP);
  State* states = reinterpret_cast<State*>(base + L.states);
  Cand* cands = reinterpret_cast<Cand*>(base + L.cands);
  Record* recs = reinterpret_cast<Record*>(base + L.records);
  float* votes = reinterpret_cast<float*>(base + L.votes);
  BeamScratch bs{states, states + opt.beamWidth, cands, opt.beamWidth};
  const Tables& T = tables();

  // ---- geometry ----
  float dx = std::cos(cand.angleRad), dy = std::sin(cand.angleRad);
  const float bx = -dy, by = dx;
  float cx = 0, cy = 0;
  for (int i = 0; i < 4; ++i) cx += cand.quad.p[i].x, cy += cand.quad.p[i].y;
  cx *= 0.25f, cy *= 0.25f;
  float ulo = 1e30f, uhi = -1e30f, vlo = 1e30f, vhi = -1e30f;
  for (int i = 0; i < 4; ++i) {
    const float px = cand.quad.p[i].x - cx, py = cand.quad.p[i].y - cy;
    const float u = px * dx + py * dy, v = px * bx + py * by;
    ulo = std::min(ulo, u), uhi = std::max(uhi, u), vlo = std::min(vlo, v), vhi = std::max(vhi, v);
  }
  const float len = uhi - ulo;
  if (!(len > 4)) {
    res.status = Status::InvalidArgument;
    return res;
  }
  if (detail::g_code128Debug)
    std::printf("c128 cand c=(%.1f,%.1f) a=%.3f u=[%.1f,%.1f] v=[%.1f,%.1f] mod=%.2f\n", cx, cy, cand.angleRad, ulo, uhi, vlo,
                vhi, cand.moduleEstimatePx);
  const float modEst = cand.moduleEstimatePx > 0 ? cand.moduleEstimatePx : std::max(1.0f, len / 180.f);
  const float margin = std::max({opt.marginFrac * len, 14.f * modEst, 16.f});
  float u0 = ulo - margin;  // rectified variant: widened per line, restored after it
  const float u1 = uhi + margin;
  // the localizer's module estimate is coarse (often 1.5-2x high), so sample finely and measure the
  // module on the first scanline
  float step = modEst >= 6.f ? 1.0f : 0.5f;
  int n = int((u1 - u0) / step) + 1;
  if (n > kC128MaxLineSamples) {
    step = (u1 - u0) / (kC128MaxLineSamples - 1);
    n = kC128MaxLineSamples;
  }

  // ---- smoothing scales (in px), chosen from the module, blur and noise estimates ----
  float sigmas[2];
  int nSig = 1;
  float kernels[2][25];
  float gkernels[2][25];
  int radii[2], gradii[2];
  float kGain[2];
  auto setupScales = [&](float m) {
    nSig = 1;
    float s = std::clamp(0.35f * m, 0.5f, 1.2f);
    if (opt.blurSigmaPx > 0) s = std::max(s, std::min(0.5f * opt.blurSigmaPx, 0.6f * m));
    sigmas[0] = s;
    if (opt.level >= 2) sigmas[nSig++] = std::min(s * 1.8f, std::max(0.8f * m, s * 1.2f));
    for (int si = 0; si < nSig; ++si) {
      radii[si] = detail::makeDogKernel(sigmas[si] / step, kernels[si]);
      gradii[si] = makeGaussKernel(sigmas[si] / step, gkernels[si]);
      double g = 0;
      for (int j = 0; j < 2 * radii[si] + 1; ++j) g += double(kernels[si][j]) * kernels[si][j];
      kGain[si] = float(std::sqrt(g));
    }
  };
  setupScales(modEst);
  float moduleMeasured = 0;

  // ---- scanline offsets, center-out ----
  const int NL = opt.numScanlines;
  float lineV[kC128MaxScanlines];
  {
    const float h = vhi - vlo;
    const float vmid = 0.5f * (vlo + vhi);
    float tmpv[kC128MaxScanlines];
    for (int i = 0; i < NL; ++i) tmpv[i] = NL == 1 ? vmid : vmid + h * (-0.47f + 0.94f * i / (NL - 1));
    // order: center first, then alternating outwards
    int lo = (NL - 1) / 2, hi = lo + 1, o = 0;
    while (o < NL) {
      if (lo >= 0) lineV[o++] = tmpv[lo--];
      if (o < NL && hi < NL) lineV[o++] = tmpv[hi++];
    }
  }

  const float qz = opt.quietZoneModules;
  int nRec = 0;
  bool sawChecksumFail = false;
  bool timedOut = false;
  int bestStrictRec = -1;
  PassResult pr;

  uint8_t curEst = 0;
  auto addRecord = [&](int line, int trav /*+1 fwd, -1 rev*/, const PassResult& r) {
    if (!r.any || nRec >= kMaxRecords) return -1;
    Record& R = recs[nRec];
    R.line = int8_t(line);
    const int o = r.mode == Mode::FromStart ? trav : -trav;
    R.orient = int8_t(o);
    R.mode = uint8_t(r.mode);
    R.full = r.full;
    R.strict = r.strict;
    R.merges = uint8_t(std::min(r.merges, 255));
    R.alts = uint8_t(std::min(r.alts, 255));
    R.minMargin = r.minMargin;
    R.est = curEst;
    if (detail::g_code128Debug)
      std::printf("  line %d trav %d mode %d full %d strict %d nSym %d cost %.2f maxDev %.2f merges %d alts %d margin %.2f unit %.2f ck %d\n",
                  line, trav, int(r.mode), r.full, r.strict, r.nSym, r.cost, r.maxDev, r.merges, r.alts, r.minMargin,
                  r.unit * step, r.checksumFailed);
    if (detail::g_code128Debug > 1) {
      for (int i = 0; i < r.nSym; ++i) std::printf(" %d(%.2f)", r.sym[i], r.symCost[i]);
      std::printf("\n");
    }
    R.nSym = int16_t(r.nSym);
    R.startCode = int16_t(r.startCode);
    R.ckN = uint8_t(r.ckN), R.ckStart = uint8_t(r.ckStart);
    auto toU = [&](float pos) { return trav > 0 ? u0 + pos * step : u0 + (float(n - 1) - pos) * step; };
    R.wAnchor = float(o) * toU(r.anchorPos);
    R.wEnd = r.full ? float(o) * toU(r.endPos) : 0.f;
    if (r.mode == Mode::FromStop && r.full) std::swap(R.wAnchor, R.wEnd);  // keep wAnchor = start side for full
    if (detail::g_code128Debug > 1) std::printf("   anchor %.1f\n", R.wAnchor);
    R.unitPx = r.unit * step;
    R.cost = r.cost;
    R.maxDev = r.maxDev;
    std::memcpy(R.sym, r.sym, size_t(r.nSym));
    std::memcpy(R.symCost, r.symCost, sizeof(float) * size_t(r.nSym));
    return nRec++;
  };

  const int nLine = n;
  constexpr int kRectLines = 5;
  int rectLines = 0;
  int linesDone = 0;
  // level 1 is the model-based step alone (the cascade runs level 0 first); it only needs the
  // module measurement from one edge-stage line
  const int edgeLines = opt.level == 1 ? 1 : NL;
  // early rejection (staleLines): a line "makes progress" if it yields a full read or extends the
  // longest start- or stop-anchored partial seen so far. K consecutive lines without progress end
  // the edge stage (failing hard frames cost ~K lines instead of all of them).
  int bestFromStart = 0, bestFromStop = 0, stale = 0, recLineStart = 0;
  bool prevLineGlare = false;
  int glareLinesSeen = 0;
  float edgeDensity0 = 0;  // line-0 edges per expected element boundary
  Lean lean{};
  const float barH = vhi - vlo;
  const int wideLines = opt.level != 1 && detail::g_c128Wide && barH >= 12.f ? kWideLines : 0;
  for (int li = 0; li < edgeLines + wideLines && bestStrictRec < 0; ++li) {
    const bool wide = li >= edgeLines;
    if (li == edgeLines && wideLines) {  // only on code-like candidates
      int anchored = 0;
      for (int i = 0; i < nRec; ++i) anchored = std::max(anchored, int(recs[i].nSym));
      if (anchored < kWideMinAnchored) break;
    }
    // nothing anchored on the first 4 lines: not readable by the edge stage (heavy blur -> level 1)
    if (li == 4) {
      bool anchored = false;
      for (int i = 0; i < nRec && !anchored; ++i) anchored = recs[i].nSym >= 2;
      if (!anchored) break;
    }
    if (li > 0 && opt.staleLines > 0) {
      bool progress = false;
      for (int i = recLineStart; i < nRec; ++i) {
        const Record& R = recs[i];
        if (R.full) progress = true;  // soft full reads accumulate agreement across lines: never stale
        int& best = R.mode == uint8_t(Mode::FromStart) ? bestFromStart : bestFromStop;
        if (R.nSym >= best + 2) progress = true;  // +1 jitter from noise is not progress
        best = std::max(best, int(R.nSym));
      }
      // glare-touched lines never count as stale: the clean lines are often further out
      stale = progress || prevLineGlare ? 0 : stale + 1;
      if (stale >= opt.staleLines) break;
    }
    recLineStart = nRec;
    if (opt.timeUp && li > 0 && opt.timeUp(opt.timeUpCtx)) {
      if (detail::g_code128Debug) std::printf(" timeUp at line %d\n", li);
      timedOut = true;
      break;
    }
    ++linesDone;
    LineGeom g;
    const float lv = wide ? 0.f : lineV[li];
    g.ox = cx + dx * u0 + bx * lv;
    g.oy = cy + dy * u0 + by * lv;
    g.dx = dx * step;
    g.dy = dy * step;
    g.bx = bx;
    g.by = by;
    g.n = n;
    if (wide) {
      const float vmid = 0.5f * (vlo + vhi);
      g.ox = cx + dx * u0 + bx * vmid, g.oy = cy + dy * u0 + by * vmid;
      if (li == edgeLines)
        fitLean(frame, g, barH, step, moduleMeasured > 0 ? std::min(moduleMeasured, modEst) : modEst, tmp, mask, votes,
                (kC128MaxSymbols + 1) * 103, &lean);
      const int w = li - edgeLines;
      sampleWide(frame, glareMask, g, lean, dx, dy, barH * (w == 2 ? 0.f : -0.42f), barH * (w == 1 ? 0.f : 0.42f), prof, mask);
    } else {
      sampleLine(frame, glareMask, g, opt.rowsPerLine, prof, mask);
    }
    if (opt.invertPolarity)
      for (int i = 0; i < n; ++i) prof[i] = 255.f - prof[i];
    mprefF[0] = 0;
    int nGlare = 0;
    for (int i = 0; i < n; ++i) nGlare += mask[i] == 2;
    prevLineGlare = nGlare > 0;
    glareLinesSeen += nGlare > 0;
    auto buildPrefix = [&]() {
      mprefF[0] = 0;
      for (int i = 0; i < n; ++i) mprefF[i + 1] = uint16_t(mprefF[i] + (mask[i] != 0));
      mprefR[0] = 0;
      for (int i = 0; i < n; ++i) mprefR[i + 1] = uint16_t(mprefR[i] + (mask[n - 1 - i] != 0));
    };
    buildPrefix();
    const int sd = std::max(1, int(std::lround(1.f / step)));
    float sigP = profileNoise(prof, mask, n, sd, tmp);
    if (opt.noiseSigma > 0) sigP = std::max(sigP, 0.6f * opt.noiseSigma / std::sqrt(float(opt.rowsPerLine)));
    sigP = std::max(sigP, 0.3f);
    if (li == 0) {
      // module from the 25th percentile of element widths at a fine scale (Code 128: >= 1/3 of the
      // elements are 1 module wide)
      float k0[25];
      const int r0 = detail::makeDogKernel(0.6f / step, k0);
      double g0 = 0;
      for (int j = 0; j < 2 * r0 + 1; ++j) g0 += double(k0[j]) * k0[j];
      detail::dogFilter(prof, n, k0, r0, deriv);
      const float thr0 = std::max(kEdgeK * sigP * float(std::sqrt(g0)), 0.8f * step);
      const int ne0 = extractEdges(deriv, mask, n, thr0, EF, PF, SF, kMaxEdges);
      // a Code 128 symbol of len px has ~len / modEst / 11 * 6 element edges
      edgeDensity0 = float(ne0) / std::max(1.f, len / modEst * (6.f / 11.f));
      moduleMeasured = detail::moduleFromEdges(EF, ne0, tmp) * step;
      if (moduleMeasured > 0.6f && moduleMeasured < 2.f * modEst + 2.f) setupScales(std::min(moduleMeasured, modEst));
    }

    // profile variants: 0 = as sampled, 1 = folded about the paper level (glare polarity flip, see
    // rectifyProfile; only on lines with both light and dark bars, glare mask ignored)
    for (int rv = 0; rv < (detail::g_c128Rectify && !opt.invertPolarity && !wide ? 2 : 1) && bestStrictRec < 0; ++rv) {
    if (rv == 1) {
      // only on code-like candidates (an anchored partial of >= 3 symbols so far), at most kRectLines lines
      bool codeLike = false;
      for (int i = 0; i < nRec && !codeLike; ++i) codeLike = recs[i].nSym >= 3 && !recs[i].full;
      if (!codeLike || rectLines >= kRectLines) break;
      ++rectLines;
      // the localizer often covers only the dark-bar part: resample the line widened by the candidate
      // length on both sides (same step), then fold it (profile untouched unless it has both polarities)
      const int hw = std::max(4, int(4.5f * (moduleMeasured > 0 ? std::min(moduleMeasured, modEst) : modEst) / step));
      int32_t* dq = reinterpret_cast<int32_t*>(tmp);
      const int ext = std::min(int(len / step), (kC128MaxLineSamples - n) / 2);
      LineGeom gw = g;
      gw.ox -= dx * step * ext, gw.oy -= dy * step * ext, gw.n = n + 2 * ext;
      sampleLine(frame, glareMask, gw, opt.rowsPerLine, prof, mask);
      if (!rectifyProfile(prof, mask, gw.n, ext, ext + n, sigP, hw, envHi, envLo, dq)) break;
      u0 -= step * ext, n = gw.n;
      if (detail::g_code128Debug) std::printf(" line %d rectified n %d\n", li, n);
      if (detail::g_code128Debug >= 4) {
        std::printf(" rprof %d %.2f %.2f:", li, u0 - ulo, step);
        for (int i = 0; i < n; ++i) std::printf(" %.0f", prof[i]);
        std::printf("\n");
      }
      for (int i = 0; i < n; ++i) mask[i] = mask[i] == 2 ? 0 : mask[i];
      buildPrefix();
    }
    // mask modes: 0 = skip glare-masked samples, 1 = ignore the glare mask (bars often remain
    // visible at reduced contrast inside the glare halo)
    for (int mm = 0; mm < (nGlare > 0 && rv == 0 ? 2 : 1) && bestStrictRec < 0; ++mm) {
      if (mm == 1) {
        for (int i = 0; i < n; ++i) mask[i] = mask[i] == 2 ? 0 : mask[i];
        buildPrefix();
      }
      for (int si = 0; si < nSig && bestStrictRec < 0; ++si) {
        detail::dogFilter(prof, n, kernels[si], radii[si], deriv);
        const float thr = std::max(kEdgeK * sigP * kGain[si], 0.8f * step);
        bool haveSmooth = false;
        // edge estimators: 0 = local mid-level crossings, 1 = derivative peaks. Under blur their
        // biases on narrow elements have opposite signs, so agreement between them is strong evidence.
        bool needConfirm = !opt.midLevelEdges;
        for (int method = opt.midLevelEdges ? 0 : 1; method < 2 && bestStrictRec < 0; ++method) {
          // the peak-edge estimator only runs to confirm a soft full read of the mid-level one
          if (method == 1 && !needConfirm) break;
          const int recBefore = nRec;
          int ne = extractEdges(deriv, mask, n, thr, EF, PF, SF, kMaxEdges);
          if (detail::g_code128Debug)
            std::printf(" line %d sigma %.2f method %d thr %.2f sigP %.2f ne %d modMeas %.2f\n", li, sigmas[si], method,
                        thr, sigP, ne, moduleMeasured);
          if (ne < 20) break;
          if (method == 0) {
            if (!haveSmooth) {
              detail::dogFilter(prof, n, gkernels[si], gradii[si], smooth);
              const float mU = (moduleMeasured > 0 ? std::min(moduleMeasured, modEst) : modEst) / step;
              envelope(smooth, mask, n, std::max(4, int(5.f * mU)), envHi, envLo, reinterpret_cast<int32_t*>(tmp));
              haveSmooth = true;
            }
            refineEdgesMidLevel(smooth, envHi, envLo, n, EF, ne);
          }
          // notch pruning runs as a second variant of the line's edges (only if it removes any): blurred
          // real narrow elements can look like notches, so the unpruned edges always get their passes first
          // small modules (< 2.5 px): blur keeps real narrow elements shallow too -> no pruning
          const float mPx = moduleMeasured > 0 ? std::min(moduleMeasured, modEst) : modEst;
          for (int pv = 0; pv < 2 && bestStrictRec < 0; ++pv) {
          if (pv == 1) {
            if (!haveSmooth || !detail::g_c128Notch || mPx < 2.5f) break;
            const int ne2 = pruneNotches(smooth, envHi, envLo, n, 1.5f * mPx / step, EF, PF, SF, ne);
            if (ne2 == ne || ne2 < 20) break;
            ne = ne2;
          }
          curEst = uint8_t(si * 2 + method);
          if (detail::g_code128Debug >= 3) {
            std::printf("  edges(px,pol):");
            for (int i = 0; i < ne; ++i) std::printf(" %.1f%c", u0 + EF[i] * step - ulo, PF[i] < 0 ? 'v' : '^');
            std::printf("\n");
          }
          for (int i = 0; i < ne; ++i) {
            ER[i] = float(n - 1) - EF[ne - 1 - i];
            PR[i] = int8_t(-PF[ne - 1 - i]);
          }
          const Edges evF{EF, PF, ne, mprefF, n};
          const Edges evR{ER, PR, ne, mprefR, n};
          for (int pass = 0; pass < 2 && bestStrictRec < 0; ++pass) {
            if (pass == 1 && !opt.stitch) break;
            const Mode mode = pass == 0 ? Mode::FromStart : Mode::FromStop;
            for (int dir = 0; dir < (opt.tryBothDirections ? 2 : 1); ++dir) {
              const Edges& ev = dir == 0 ? evF : evR;
              beamPass(ev, pass == 0 ? T.fwd : T.rev, mode, opt, qz, bs, &pr);
              sawChecksumFail |= pr.checksumFailed;
              const int ri = addRecord(li, dir == 0 ? 1 : -1, pr);
              if (ri >= 0 && pr.full && pr.strict) {
                bestStrictRec = ri;
                break;
              }
            }
          }
          }
          for (int i = recBefore; i < nRec; ++i) needConfirm |= recs[i].full != 0;
        }
      }
    }
    }
    u0 = ulo - margin, n = nLine;
  }
  if (info) {
    info->linesTried = linesDone;
    info->bestAnchored = 0;
    info->softFull = 0;
    for (int i = 0; i < nRec; ++i) {
      info->bestAnchored = std::max(info->bestAnchored, int(recs[i].nSym));
      info->softFull += recs[i].full != 0;
      if (recs[i].mode == uint8_t(Mode::FromStop) && !recs[i].full && recs[i].nSym > info->nBestStop) {
        info->nBestStop = std::min(16, int(recs[i].nSym));
        std::memcpy(info->bestStop, recs[i].sym, size_t(info->nBestStop));
      }
    }
    info->checksumFailed = sawChecksumFail;
    info->glareLines = glareLinesSeen;
    info->edgeDensity = edgeDensity0;
    info->moduleMeasuredPx = moduleMeasured;
  }

  // Evidence that a stop / length is real needs independent scanlines: a full-height line contains every thin one, so
  // it adds none (soak seed 20261208 clip 2549: thin + full-height line agreed on a fake stop).
  auto structBit = [&](const Record& R) { return R.line < edgeLines ? 1u << R.line : 0u; };
  auto recCodes = [&](const Record& R, uint8_t* out) {
    out[0] = uint8_t(R.startCode);
    for (int i = 0; i < R.nSym; ++i)
      out[1 + i] = R.mode == uint8_t(Mode::FromStart) ? R.sym[i] : R.sym[R.nSym - 1 - i];
    return R.nSym + 1;
  };
  auto sameCodes = [&](const Record& a, const Record& b) {
    if (a.startCode != b.startCode || a.nSym != b.nSym || a.orient != b.orient) return false;
    uint8_t ca[kC128MaxSymbols + 2], cb[kC128MaxSymbols + 2];
    recCodes(a, ca);
    recCodes(b, cb);
    return std::memcmp(ca, cb, size_t(a.nSym + 1)) == 0;
  };

  // ---- model-based stage for heavy blur (level >= 1), on a few central lines ----
  // Chunked: timeUp() is polled before each line and inside templateDecode. With opt.resume the
  // progress survives an OutOfBudget return (see Code128Resume).
  const bool edgeStrict = bestStrictRec >= 0;
  Code128Resume* rs = opt.level >= 1 ? opt.resume : nullptr;
  bool suspended = false;
  if (!edgeStrict && opt.level >= 1 && opt.templateLines > 0 && !timedOut) {
    const int TL = std::min(opt.templateLines, NL);
    const int tmplRec0 = nRec;
    int tlStart = 0, dirStart = 0;
    TmplState* tsResume = nullptr;
    bool realign = false;
    int nOld = 0, nOldN = 0;
    float oldE[kC128ResumeEdges];
    int8_t oldP[kC128ResumeEdges];
    // run state: in the resume buffer when there is one (a suspension leaves it there), else local
    TmplState tsLocal;
    TmplState& ts = rs ? *reinterpret_cast<TmplState*>(rs->tmpl) : tsLocal;
    if (rs && rs->pending()) {
      const float da = std::remainder(cand.angleRad - rs->angleRad, 6.2831853f);
      if (std::fabs(da) < 0.15f && rs->line < TL && nRec + rs->nRec <= kMaxRecords) {
        // Same direction. The candidate follows the code (tracker), so saved positions are kept
        // relative to the candidate centre: reads unchanged, a run in progress re-based to this
        // call's sampling origin u0.
        for (int i = 0; i < rs->nRec; ++i) std::memcpy(&recs[nRec++], rs->recs[i], sizeof(Record));
        tlStart = rs->line;
        dirStart = rs->dir;
        if (rs->partial && rs->step == step) {
          tsResume = &ts;
          // maybe another frame (pixels / candidate): re-aligned on this line's edges below (on the
          // same frame and candidate the edges are identical and the shift is exactly 0)
          realign = true;
          nOld = std::min<int>(rs->nEdges, kC128ResumeEdges);
          nOldN = rs->n;
          std::memcpy(oldE, rs->edgeE, sizeof(float) * size_t(nOld));
          std::memcpy(oldP, rs->edgeP, size_t(nOld));
        }  // else (sampling step changed): the run restarts
        if (info) info->resumedFrom = 1 + tlStart * 2 + dirStart;
      }
    }
    if (rs) rs->reset();
    const Poll poll{opt.timeUp, opt.timeUpCtx};
    auto suspend = [&](int li, int dir, bool partial, int ne) {
      timedOut = true;
      if (!rs || nRec - tmplRec0 > kC128ResumeRecords || (li == 0 && dir == 0 && !partial)) return;
      rs->active = true;
      rs->partial = partial;
      rs->nEdges = partial ? std::min(ne, kC128ResumeEdges) : 0;
      std::memcpy(rs->edgeE, EF, sizeof(float) * size_t(rs->nEdges));
      std::memcpy(rs->edgeP, PF, size_t(rs->nEdges));
      rs->line = li, rs->dir = dir;
      rs->nRec = nRec - tmplRec0;
      rs->angleRad = cand.angleRad, rs->u0 = u0, rs->step = step, rs->n = n;
      for (int i = 0; i < rs->nRec; ++i) std::memcpy(rs->recs[i], &recs[tmplRec0 + i], sizeof(Record));
      suspended = true;
    };
    for (int li = tlStart; li < TL && !timedOut; ++li) {
      const bool resumingLine = li == tlStart && (dirStart > 0 || tsResume);
      if (!resumingLine && poll()) {
        suspend(li, 0, false, 0);
        break;
      }
      if (info) ++info->templateLines;
      LineGeom g;
      g.ox = cx + dx * u0 + bx * lineV[li];
      g.oy = cy + dy * u0 + by * lineV[li];
      g.dx = dx * step;
      g.dy = dy * step;
      g.bx = bx;
      g.by = by;
      g.n = n;
      sampleLine(frame, glareMask, g, opt.rowsPerLine, prof, mask);
      if (opt.invertPolarity)
        for (int i = 0; i < n; ++i) prof[i] = 255.f - prof[i];
      const int sd = std::max(1, int(std::lround(1.f / step)));
      float sigP = profileNoise(prof, mask, n, sd, tmp);
      if (opt.noiseSigma > 0) sigP = std::max(sigP, 0.6f * opt.noiseSigma / std::sqrt(float(opt.rowsPerLine)));
      sigP = std::max(sigP, 0.3f);
      const int si = nSig - 1;  // coarsest scale for the extent
      detail::dogFilter(prof, n, kernels[si], radii[si], deriv);
      const float thr = std::max(kEdgeK * sigP * kGain[si], 0.8f * step);
      const int ne = extractEdges(deriv, mask, n, thr, EF, PF, SF, kMaxEdges);
      for (int i = 0; i < ne; ++i) ER[i] = float(n - 1) - EF[ne - 1 - i];
      for (int i = 0; i < n; ++i) smooth[i] = prof[n - 1 - i], tmask[i] = mask[n - 1 - i];
      const float mA = moduleMeasured > 0 ? std::min(moduleMeasured, modEst) : modEst;
      const float mB = moduleMeasured > 0 ? std::max(moduleMeasured, modEst) : modEst;
      const float uLo = 0.4f * mA / step, uHi = 1.5f * mB / step;  // estimates run high under blur
      if (li == tlStart && realign) {
        // run in progress from another frame: shift it onto this frame's edges, or restart it
        float D = 0;
        const int maxShift = std::clamp(n / 8, 16, kC128MaxLineSamples / 2 - 1);
        if (alignEdges(oldE, oldP, nOld, EF, PF, std::min(ne, kC128ResumeEdges), maxShift,
                       reinterpret_cast<int32_t*>(tmp), &D))
          ts.shift(dirStart == 0 ? D : float(n - nOldN) - D);
        else
          tsResume = nullptr;
        if (info) info->realigned = tsResume == nullptr ? -1 : (D != 0.f ? 1 : 0);
      }
      bool lineOk = false;
      for (int dir = li == tlStart ? dirStart : 0; dir < (opt.tryBothDirections ? 2 : 1) && !lineOk; ++dir) {
        TemplateResult tr;
        // run state: the saved one when resuming this (line, dir), else fresh
        if (!(tsResume && li == tlStart && dir == dirStart)) ts = TmplState{};
        if (!templateDecode(dir == 0 ? prof : smooth, dir == 0 ? mask : tmask, n, dir == 0 ? EF : ER, ne, uLo, uHi,
                            sigP, opt.level, &ts, poll, &tr)) {
          suspend(li, dir, true, ne);
          break;
        }
        if (detail::g_code128Debug)
          std::printf(" template line %d dir %d ok %d N %d start %d minMargin %.1f fitRms %.2f unit %.2f\n", li, dir,
                      tr.ok, tr.N, tr.startCode, tr.minMargin, tr.fitRms, tr.unit * step);
        if (!tr.ok) continue;
        PassResult r;
        r.any = r.full = true;
        r.mode = Mode::FromStart;
        r.anchorPos = tr.x0;
        r.endPos = tr.x1;
        r.unit = tr.unit;
        r.cost = 0;
        r.maxDev = 0;
        r.merges = 0;
        r.alts = 0;
        r.minMargin = tr.minMargin;
        r.startCode = tr.startCode;
        r.nSym = tr.N;
        std::memcpy(r.sym, tr.sym, size_t(tr.N));
        std::memcpy(r.symCost, tr.margin, sizeof(float) * size_t(tr.N));
        curEst = 0x80;
        addRecord(li, dir == 0 ? 1 : -1, r);
        lineOk = tr.minMargin >= kTmplMargin;
      }
      // two agreeing confident model-based reads are enough
      int agree = 0;
      for (int i = 0; i < nRec && agree < 2; ++i) {
        if (!(recs[i].est & 0x80) || recs[i].minMargin < kTmplMargin) continue;
        agree = 0;
        for (int j = 0; j < nRec; ++j)
          if ((recs[j].est & 0x80) && recs[j].minMargin >= kTmplMargin && sameCodes(recs[i], recs[j])) ++agree;
      }
      if (agree >= 2) break;
    }
  }

  // suspended mid-stage: arbitrate once all lines are in (same records as one uninterrupted call)
  if (suspended) {
    res.status = Status::OutOfBudget;
    if (info) info->suspended = true;
    return res;
  }

  // ---- arbitration ----
  uint8_t codes[kC128MaxSymbols + 2];
  int nCodes = 0;
  int chosenOrient = 0;
  bool accepted = false;
  if (bestStrictRec >= 0) {
    nCodes = recCodes(recs[bestStrictRec], codes);
    chosenOrient = recs[bestStrictRec].orient;
    accepted = true;
    if (info) info->strict = true, info->acceptPath = 0;
  }
  // soft full reads: accepted when both edge estimators agree on the same codes, or when >= 2
  // scanlines agree and every symbol has a clear margin
  if (!accepted) {
    int bestI = -1;
    float bestScore = 0;
    // short codes (<= 3 data symbols) get one edit less: 2 merges on 4 symbols found a valid checksum in
    // a bad-checksum fake (soak 720p seed 20261208 clip 341 f5)
    auto softOk = [&](const Record& R) {
      return R.full && !(R.est & 0x80) && R.alts + R.merges <= (R.nSym <= 4 ? kMaxSoftEdits - 1 : kMaxSoftEdits);
    };
    for (int i = 0; i < nRec; ++i) {
      if (!softOk(recs[i])) continue;
      uint32_t lines = 0, linesConf = 0;
      int methods = 0;
      for (int j = 0; j < nRec; ++j) {
        if (!softOk(recs[j]) || !sameCodes(recs[i], recs[j])) continue;
        // full-height lines average the same pixels: on a short code they are not two independent reads (soak seed 777
        // clip 1341: a stop-less fake of 4 symbols, last bars + quiet zone taken for the stop)
        const uint32_t bit = recs[i].nSym <= 4 ? structBit(recs[j]) : 1u << recs[j].line;
        lines |= bit;
        methods |= 1 << (recs[j].est & 1);
        if (recs[j].minMargin >= kSoftMargin) linesConf |= bit;
      }
      const bool ok = (methods == 3 && __builtin_popcount(lines) >= 2) || __builtin_popcount(linesConf) >= 2;
      const float score = float(__builtin_popcount(lines)) - 0.01f * recs[i].cost;
      if (ok && (bestI < 0 || score > bestScore)) bestI = i, bestScore = score;
    }
    if (bestI >= 0) {
      nCodes = recCodes(recs[bestI], codes);
      chosenOrient = recs[bestI].orient;
      accepted = true;
      if (info) info->acceptPath = 1;
    }
  }
  // model-based reads: >= 2 lines agree, every symbol clearly better than its runner-up
  if (!accepted) {
    int bestI = -1, bestSupport = 0;
    for (int i = 0; i < nRec; ++i) {
      const Record& A = recs[i];
      if (!(A.est & 0x80) || A.minMargin < kTmplMargin) continue;
      uint32_t lines = 0;
      bool edgeAgrees = false;
      for (int j = 0; j < nRec; ++j) {
        if (!recs[j].full || !sameCodes(A, recs[j])) continue;
        if (recs[j].est & 0x80) {
          if (recs[j].minMargin >= kTmplMargin) lines |= 1u << recs[j].line;
        } else if (recs[j].alts + recs[j].merges <= kMaxSoftEdits) {
          edgeAgrees = true;
        }
      }
      const int support = __builtin_popcount(lines) + (edgeAgrees ? 1 : 0);
      if (support >= 2 && support > bestSupport) bestSupport = support, bestI = i;
    }
    if (bestI >= 0) {
      nCodes = recCodes(recs[bestI], codes);
      chosenOrient = recs[bestI].orient;
      accepted = true;
      if (info) info->acceptPath = 3;
    }
  }
  // >= 2 scanlines saw a complete start .. stop structure of another length than N, and its checksum failed: N counts the
  // stop pattern as one more symbol (or drops one), and a longer code passes the checksum by chance (soak seed 1 clip 1597)
  auto lengthContradicted = [&](int o, int N) {
    uint32_t same = 0, other = 0;
    for (int i = 0; i < nRec; ++i)
      if (recs[i].orient == o && recs[i].ckN > 0) (recs[i].ckN == N ? same : other) |= structBit(recs[i]);
    return __builtin_popcount(other) >= 2 && __builtin_popcount(other) > __builtin_popcount(same);
  };
  // stitching by per-position voting
  if (!accepted && opt.stitch) {
    for (int o = 1; o >= -1 && !accepted; o -= 2) {
      // N and unit
      float units[kMaxRecords], wS[kMaxRecords], wE[kMaxRecords];
      int nu = 0, ns = 0, nE = 0;
      int nFromFull = -1;
      // anchor geometry only from records that read past their anchor cleanly (>= 2 symbols, <= 1
      // merge) when any exist for that side: 1-symbol anchors on texture (metallic / glare ink) sit at
      // other positions and scales and skewed N (agent W)
      bool goodSide[2] = {false, false};
      auto geoOk = [&](const Record& R) { return R.full || (R.nSym >= 2 && R.merges <= 1); };
      for (int i = 0; i < nRec; ++i)
        if (recs[i].orient == o && !recs[i].full && geoOk(recs[i])) goodSide[recs[i].mode] = true;
      auto geoUse = [&](const Record& R) {
        return R.full || geoOk(R) || !goodSide[R.mode] || !detail::g_stitchStopCheck;
      };
      for (int i = 0; i < nRec; ++i) {
        const Record& R = recs[i];
        if (R.orient != o || !geoUse(R)) continue;
        units[nu++] = R.unitPx;
        if (R.full) {
          nFromFull = R.nSym;
          wS[ns++] = R.wAnchor;
          wE[nE++] = R.wEnd;
        } else if (R.mode == uint8_t(Mode::FromStart)) {
          wS[ns++] = R.wAnchor;
        } else {
          wE[nE++] = R.wAnchor;
        }
      }
      if (nu == 0) continue;
      int N = nFromFull;
      float wStart = 0;
      if (ns > 0) {
        std::nth_element(wS, wS + ns / 2, wS + ns);
        wStart = wS[ns / 2];
      }
      if (N < 0 && !detail::g_stitchStopCheck) {
        if (ns == 0 || nE == 0) continue;
        std::nth_element(units, units + nu / 2, units + nu);
        std::nth_element(wE, wE + nE / 2, wE + nE);
        N = int(std::lround(((wE[nE / 2] - wStart) / units[nu / 2] - 13.f) / 11.f)) - 1;
      }
      if (N < 0) {
        if (ns == 0 || nE == 0) continue;
        // no full read: the stop side is only known from stop-anchored partials. A spurious "stop"
        // (the last symbol of a stop-less pattern + quiet zone read at another scale) has a unit far
        // from the start side's: keep only stop anchors whose unit agrees with the start anchors'
        // (soak false reads, status/J.md).
        float uS[kMaxRecords];
        int nuS = 0;
        for (int i = 0; i < nRec; ++i)
          if (recs[i].orient == o && recs[i].mode == uint8_t(Mode::FromStart) && geoUse(recs[i])) uS[nuS++] = recs[i].unitPx;
        std::nth_element(uS, uS + nuS / 2, uS + nuS);
        const float uRef = uS[nuS / 2];
        nE = 0;
        nu = 0;
        uint32_t stopLines = 0;
        for (int i = 0; i < nRec; ++i) {
          const Record& R = recs[i];
          if (R.orient != o || !geoUse(R)) continue;
          if (R.mode == uint8_t(Mode::FromStop)) {
            // a stop anchor must be a real partial (>= 2 symbols) seen on >= 2 scanlines: a lone one is
            // the last symbol of a stop-less pattern (soak seed 20261208, clip 2549)
            if (R.nSym < 2 || R.merges > 1 || std::fabs(R.unitPx - uRef) > kStopUnitTol * uRef) continue;
            wE[nE++] = R.wAnchor;
            stopLines |= structBit(R);
          }
          units[nu++] = R.unitPx;
        }
        if (nE == 0 || __builtin_popcount(stopLines) < 2) continue;
        std::nth_element(units, units + nu / 2, units + nu);
        std::nth_element(wE, wE + nE / 2, wE + nE);
        const float unit = units[nu / 2];
        const float modules = (wE[nE / 2] - wStart) / unit;
        N = int(std::lround((modules - 13.f) / 11.f)) - 1;
      }
      if (detail::g_code128Debug) std::printf(" stitch o=%d N=%d ns=%d nE=%d full=%d\n", o, N, ns, nE, nFromFull);
      // N >= 3: a 1-data-symbol checksum is trivial (start A: check == data), a repeated symbol on a
      // texture passes it (soak default seed clip 1295 f13 read "\x10": codes 103 80 80)
      if (N < 3 || N > kC128MaxSymbols || lengthContradicted(o, N)) continue;
      std::memset(votes, 0, sizeof(float) * size_t(N + 1) * 103);
      int startVotes[3] = {0, 0, 0};
      for (int i = 0; i < nRec; ++i) {
        const Record& R = recs[i];
        if (R.orient != o || (R.est & 0x80)) continue;
        if (R.full && (R.nSym != N || R.alts + R.merges > kMaxSoftEdits || R.minMargin < kSoftMargin)) continue;
        for (int j = 0; j < R.nSym; ++j) {
          const int pos = R.mode == uint8_t(Mode::FromStart) ? j + 1 : N - j;
          if (pos < 1 || pos > N) continue;
          if (R.symCost[j] < kVoteMargin) continue;
          const float w = std::min(1.f, R.symCost[j] / 2.f);
          votes[pos * 103 + R.sym[j]] += w;
        }
      }
      // start code: from full reads and from-start anchors
      for (int i = 0; i < nRec; ++i) {
        const Record& R = recs[i];
        if (R.orient != o || R.startCode < kStartA) continue;
        startVotes[R.startCode - kStartA]++;
      }
      int sc = -1, scv = 0;
      for (int s = 0; s < 3; ++s)
        if (startVotes[s] > scv) scv = startVotes[s], sc = kStartA + s;
      if (sc < 0) continue;
      codes[0] = uint8_t(sc);
      bool ok = true;
      for (int p = 1; p <= N && ok; ++p) {
        int bi = -1;
        float bv = 0;
        for (int s = 0; s < 103; ++s)
          if (votes[p * 103 + s] > bv) bv = votes[p * 103 + s], bi = s;
        float second = 0;
        for (int s2 = 0; s2 < 103; ++s2)
          if (s2 != bi && votes[p * 103 + s2] > second) second = votes[p * 103 + s2];
        if (detail::g_code128Debug) std::printf("  pos %d best %d (%.2f) second %.2f\n", p, bi, bv, second);
        if (bi < 0 || bv < 2.f * second + 0.5f) ok = false;
        else {
          codes[p] = uint8_t(bi);
          // support: distinct lines
          uint32_t lines = 0;
          for (int i = 0; i < nRec; ++i) {
            const Record& R = recs[i];
            if (R.orient != o || (R.full && R.nSym != N)) continue;
            const int j = R.mode == uint8_t(Mode::FromStart) ? p - 1 : N - p;
            if (j >= 0 && j < R.nSym && R.sym[j] == bi && R.symCost[j] >= kVoteMargin) lines |= 1u << R.line;
          }
          if (__builtin_popcount(lines) < 2) ok = false;
        }
      }
      if (!ok) continue;
      if (!checksumOk(codes[0], codes + 1, N)) continue;
      int len;
      bool g, ri;
      char big[kMaxTextBytes];
      if (!detail::code128CodesToText(codes, N + 1, false, big, kMaxTextBytes, &len, &g, &ri)) continue;
      nCodes = N + 1;
      chosenOrient = o;
      accepted = true;
      if (info) info->stitched = true, info->acceptPath = 2;
    }
  }
  // cross-frame accumulation (agent W): this frame's anchored partials join the track's votes
  if (!accepted && opt.accum && opt.stitch && !timedOut) {
    Code128Accum& A = *opt.accum;
    if (!A.active || A.frame != opt.accumFrame) {
      // dominant orientation of this frame: most confident anchored symbols
      float conf[2] = {0, 0};
      for (int i = 0; i < nRec; ++i) {
        const Record& R = recs[i];
        if (R.est & 0x80) continue;
        for (int j = 0; j < R.nSym; ++j)
          if (R.symCost[j] >= kVoteMargin) conf[R.orient > 0] += 1.f;
      }
      const int o = conf[1] >= conf[0] ? 1 : -1;
      if (conf[o > 0] >= 3.f) {
        if (!A.active) {
          std::memset(A.w, 0, sizeof A.w);
          std::memset(A.f, 0, sizeof A.f);
          std::memset(A.nHist, 0, sizeof A.nHist);
          std::memset(A.startVotes, 0, sizeof A.startVotes);
          A.ax = float(o) * dx, A.ay = float(o) * dy;
          A.nFrames = 0;
          A.active = true;
        }
        if (float(o) * (dx * A.ax + dy * A.ay) > 0.7f) {  // same reading direction as the votes (else skip)
          A.frame = opt.accumFrame;
          ++A.nFrames;
          // per side / index: summed line weights of this frame -> the frame's best symbol only
          float* fv = votes;  // [2][kC128AccPos][103], scratch from the stitch stage
          std::memset(fv, 0, sizeof(float) * 2 * kC128AccPos * 103);
          float wS = 0, wE = 0, uS = 0, uE = 0;
          int nS = 0, nE2 = 0;
          uint32_t stopLines = 0;
          int sv[3] = {0, 0, 0};
          uint32_t ckLines[kC128AccPos + 1] = {};
          // per side, the anchor position most records agree on (texture / glitter fakes a start or stop
          // pattern elsewhere on the line: their partials would vote at shifted positions; agent C)
          float ref[2] = {0, 0};
          bool haveRef[2] = {false, false};
          if (detail::g_c128Rectify) {
            int best[2] = {0, 0};
            for (int i = 0; i < nRec; ++i) {
              const Record& R = recs[i];
              if (R.orient != o || (R.est & 0x80) || R.full || R.nSym < 2) continue;
              int sup = 0;
              for (int k = 0; k < nRec; ++k) {
                const Record& Q = recs[k];
                if (Q.orient == o && !(Q.est & 0x80) && !Q.full && Q.mode == R.mode && Q.nSym >= 2 &&
                    std::fabs(Q.wAnchor - R.wAnchor) <= 2.f * R.unitPx)
                  sup += Q.nSym;
              }
              if (sup > best[R.mode]) best[R.mode] = sup, ref[R.mode] = R.wAnchor, haveRef[R.mode] = true;
            }
          }
          auto atRef = [&](const Record& R) {
            return !haveRef[R.mode] || std::fabs(R.wAnchor - ref[R.mode]) <= 2.f * R.unitPx;
          };
          for (int i = 0; i < nRec; ++i) {
            const Record& R = recs[i];
            if (R.orient != o || (R.est & 0x80) || R.full || R.mode != uint8_t(Mode::FromStart) || R.nSym < 2 ||
                R.merges > 1 || !atRef(R))
              continue;
            wS += R.wAnchor, uS += R.unitPx, ++nS;
          }
          for (int i = 0; i < nRec; ++i) {
            const Record& R = recs[i];
            if (R.orient != o || (R.est & 0x80) || R.full || !atRef(R)) continue;
            const int side = R.mode == uint8_t(Mode::FromStart) ? 0 : 1;
            // stop anchors as in the stitch: unit agrees with the start side's, >= 2 scanlines (a lone one
            // is the last symbol of a stop-less pattern + quiet zone: soak seed 20261208, clip 2549)
            if (side == 1 && R.nSym >= 2 && R.merges <= 1 &&
                (nS == 0 || std::fabs(R.unitPx - uS / nS) <= kStopUnitTol * (uS / nS) || !detail::g_stitchStopCheck))
              wE += R.wAnchor, uE += R.unitPx, ++nE2, stopLines |= structBit(R);
            if (side == 0 && R.startCode >= kStartA && R.nSym >= 2 && R.symCost[0] >= kVoteMargin) sv[R.startCode - kStartA]++;
            if (detail::g_c128Rectify && R.ckN >= 2 && R.ckN <= kC128AccPos) ckLines[R.ckN] |= structBit(R);
            for (int j = 0; j < R.nSym && j < kC128AccPos; ++j)
              if (R.symCost[j] >= kVoteMargin) fv[(side * kC128AccPos + j) * 103 + R.sym[j]] += std::min(1.f, R.symCost[j] / 2.f);
          }
          for (int sc = 0; sc < 3; ++sc)
            if (sv[sc] >= 2 && A.startVotes[sc] < 255) ++A.startVotes[sc];
          for (int side = 0; side < 2; ++side)
            for (int j = 0; j < kC128AccPos; ++j) {
              const float* v = fv + (side * kC128AccPos + j) * 103;
              int bi = -1;
              float b1 = 0, b2 = 0;
              for (int sy = 0; sy < 103; ++sy) {
                if (v[sy] > b1) b2 = b1, b1 = v[sy], bi = sy;
                else if (v[sy] > b2) b2 = v[sy];
              }
              if (bi < 0 || b1 < 1.f || b1 < 1.5f * b2 + 0.25f) continue;  // >= 1 line-weight, clear in-frame
              A.w[side][j][bi] = uint16_t(std::min(60000.f, A.w[side][j][bi] + 16.f * std::min(b1, 2.f)));
              if (A.f[side][j][bi] < 255) ++A.f[side][j][bi];
            }
          if (nS > 0 && nE2 > 0 && (__builtin_popcount(stopLines) >= 2 || !detail::g_stitchStopCheck)) {
            const float unit = 0.5f * (uS / nS + uE / nE2);
            const float modules = (wE / nE2 - wS / nS) / unit;
            const int N = int(std::lround((modules - 13.f) / 11.f)) - 1;
            if (N >= 3 && N <= kC128AccPos && A.nHist[N] < 255 && !lengthContradicted(o, N)) ++A.nHist[N];  // N >= 3 as in the stitch
            if (detail::g_code128Debug) std::printf(" accN o=%d nS=%d nE=%d wS=%.1f wE=%.1f unit=%.2f N=%d\n", o, nS, nE2, wS / nS, wE / nE2, unit, N);
          } else {
            // no anchor geometry: N from complete structures whose checksum failed (most scanlines)
            int ckN = 0;
            for (int k = 3; k <= kC128AccPos; ++k)
              if (__builtin_popcount(ckLines[k]) > __builtin_popcount(ckLines[ckN])) ckN = k;
            // >= 2 scanlines, like stop anchors (one line's last symbol + quiet zone read as a stop on a
            // stop-less pattern: soak seed 20261208 clip 2549)
            if (ckN > 0 && __builtin_popcount(ckLines[ckN]) >= 2 && A.nHist[ckN] < 255) ++A.nHist[ckN];
            if (detail::g_code128Debug && ckN) std::printf(" accN o=%d from checksum-failed structures N=%d\n", o, ckN);
          }
        }
      }
    }
    // accept from the votes
    if (A.active && A.nFrames >= 2) {
      int N = -1, nb = 0;
      for (int k = 2; k <= kC128AccPos; ++k)
        if (A.nHist[k] > nb) nb = A.nHist[k], N = k;
      int sc = -1, scv = 0;
      for (int k = 0; k < 3; ++k)
        if (A.startVotes[k] > scv) scv = A.startVotes[k], sc = kStartA + k;
      bool ok = N > 0 && nb >= 2 && scv >= 2;
      for (int k = 2; k <= kC128AccPos && ok; ++k)  // N must be unambiguous
        if (k != N && A.nHist[k] * 2 > nb) ok = false;
      int erased = -1, erasedSym[103], nErasedSym = 0;  // one undecided position: checksum solve (below)
      if (ok) {
        codes[0] = uint8_t(sc);
        for (int p = 1; p <= N && (ok || detail::g_code128Debug > 1); ++p) {
          // position p = index p-1 from the start, index N-p from the stop
          int bi = -1, fb = 0;
          float b1 = 0, b2 = 0;
          for (int sy = 0; sy < 103; ++sy) {
            float w = 0;
            int fr = 0;
            if (p - 1 < kC128AccPos) w += A.w[0][p - 1][sy], fr += A.f[0][p - 1][sy];
            if (N - p < kC128AccPos) w += A.w[1][N - p][sy], fr += A.f[1][N - p][sy];
            if (w > b1) b2 = b1, b1 = w, bi = sy, fb = fr;
            else if (w > b2) b2 = w;
          }
          if (detail::g_code128Debug > 1) {
            std::printf("  acc pos %d best %d w %.0f f %d second %.0f [", p, bi, b1, fb, b2);
            for (int sy = 0; sy < 103; ++sy) {
              const int w = (p - 1 < kC128AccPos ? A.w[0][p - 1][sy] : 0) + (N - p < kC128AccPos ? A.w[1][N - p][sy] : 0);
              const int fr = (p - 1 < kC128AccPos ? A.f[0][p - 1][sy] : 0) + (N - p < kC128AccPos ? A.f[1][N - p][sy] : 0);
              if (w) std::printf(" %d:%d/%d", sy, w, fr);
            }
            std::printf(" ]\n");
          }
          if (bi >= 0 && fb >= 3 && b1 >= 2.f * b2 + 16.f) {
            codes[p] = uint8_t(bi);
          } else if (erased < 0 && detail::g_c128Erasure) {
            // undecided (glare polarity flip): candidates = symbols that were some frame's best here >= 2x
            erased = p;
            for (int sy = 0; sy < 103; ++sy) {
              int fr = 0;
              if (p - 1 < kC128AccPos) fr += A.f[0][p - 1][sy];
              if (N - p < kC128AccPos) fr += A.f[1][N - p][sy];
              if (fr >= 2) erasedSym[nErasedSym++] = sy;
            }
          } else {
            ok = false;
          }
        }
        if (ok && erased > 0) {
          // one erasure: the checksum fixes the symbol (no check left), so the solved symbol must also be
          // one this position was read as; stricter evidence elsewhere (N, start, frames)
          ok = nb >= 3 && scv >= 3 && A.nFrames >= 4;
          int solved = -1;
          for (int k = 0; k < nErasedSym && ok && solved < 0; ++k) {
            codes[erased] = uint8_t(erasedSym[k]);
            if (checksumOk(codes[0], codes + 1, N)) solved = erasedSym[k];
          }
          if (detail::g_code128Debug) std::printf(" accum erasure pos %d cands %d solved %d\n", erased, nErasedSym, solved);
          ok = ok && solved >= 0;
        }
        int len;
        bool g, ri;
        char big[kMaxTextBytes];
        if (ok && checksumOk(codes[0], codes + 1, N) &&
            detail::code128CodesToText(codes, N + 1, false, big, kMaxTextBytes, &len, &g, &ri)) {
          nCodes = N + 1;
          chosenOrient = (A.ax * dx + A.ay * dy) > 0 ? 1 : -1;
          accepted = true;
          if (info) info->stitched = true, info->acceptPath = erased > 0 ? 5 : 4;
          if (detail::g_code128Debug) std::printf(" accum accept N=%d frames=%d\n", N, A.nFrames);
        }
      }
      if (detail::g_code128Debug && !accepted) std::printf(" accum frames=%d N=%d(%d) start %d(%d)\n", A.nFrames, N, nb, sc, scv);
    }
  }
  if (!accepted) {
    res.status = timedOut ? Status::OutOfBudget : (sawChecksumFail ? Status::ChecksumFailed : Status::NotFound);
    return res;
  }
  // empty payload (start + checksum only): never printed in practice, and the model-based stage can fit
  // it on texture (negatives, agent W)
  if (nCodes < 3) {
    res.status = Status::NotFound;
    return res;
  }
  if (rs) rs->reset();  // read: nothing to resume

  // ---- result ----
  res.status = Status::Ok;
  res.symbology = Symbology::Code128;
  fillResultText(res, codes, nCodes, opt, info);
  {
    // geometry from records of the chosen orientation that agree with the result
    float ws = 0, we = 0;
    int nS = 0, nE = 0, full = 0;
    uint32_t fullLines = 0;
    float unitSum = 0;
    int nU = 0;
    for (int i = 0; i < nRec; ++i) {
      const Record& R = recs[i];
      if (R.orient != chosenOrient) continue;
      unitSum += R.unitPx, ++nU;
      if (R.full) {
        if (R.nSym + 1 != nCodes) continue;
        uint8_t cc[kC128MaxSymbols + 2];
        recCodes(R, cc);
        if (std::memcmp(cc, codes, size_t(nCodes)) != 0) continue;
        ws += R.wAnchor, we += R.wEnd, ++nS, ++nE, ++full;
        fullLines |= 1u << R.line;
      } else if (R.mode == uint8_t(Mode::FromStart)) {
        ws += R.wAnchor, ++nS;
      } else {
        we += R.wAnchor, ++nE;
      }
    }
    const float unit = nU ? unitSum / nU : modEst;
    const float total = (11.f * nCodes + 13.f) * unit;
    if (nS) ws /= nS;
    if (nE) we /= nE;
    if (!nS) ws = we - total;
    if (!nE) we = ws + total;
    const float o = float(chosenOrient);
    const float uS = o * ws, uE = o * we;
    const float rx = o * dx, ry = o * dy;  // reading direction
    const float nx = -ry, ny = rx;
    const float hH = 0.5f * (vhi - vlo);
    const float vmid = 0.5f * (vlo + vhi);
    const float sx = cx + dx * uS + bx * vmid, sy = cy + dy * uS + by * vmid;
    const float ex = cx + dx * uE + bx * vmid, ey = cy + dy * uE + by * vmid;
    res.quad.p[0] = {sx - nx * hH, sy - ny * hH};
    res.quad.p[1] = {ex - nx * hH, ey - ny * hH};
    res.quad.p[2] = {ex + nx * hH, ey + ny * hH};
    res.quad.p[3] = {sx + nx * hH, sy + ny * hH};
    if (info) info->linesFull = __builtin_popcount(fullLines);
    float conf = 0.6f;
    if (info && info->strict) conf = 0.95f;
    else conf = std::min(0.9f, 0.6f + 0.1f * __builtin_popcount(fullLines));
    res.confidence = conf;
  }
  if (detail::g_c128AcceptHook && info) detail::g_c128AcceptHook(res, *info);
  return res;
}

}  // namespace se

namespace se {
float estimateLevel1Worth(const Code128Info& l0) {
  // Empirical level-1 read fraction per level-0 outcome (bench_decode1d l1worth: 22 conditions x 20
  // GT candidates + 200 bar-pattern negatives, level-0 failures only):
  //   soft full read or checksum failure 43/50 | anchored partial 4-5 sym 12/25 | 2-3 sym 7/27 |
  //   >= 6 sym without a full read 14/76 (mostly bar-pattern negatives) | nothing anchored 7/115.
  if (l0.linesTried == 0) return 0.5f;
  if (l0.softFull > 0 || l0.checksumFailed) return 0.85f;
  if (l0.bestAnchored >= 6) return 0.25f;
  if (l0.bestAnchored >= 4) return 0.5f;
  if (l0.bestAnchored >= 2) return 0.3f;
  return 0.07f;
}
}  // namespace se
