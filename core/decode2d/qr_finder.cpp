#include "decode2d/qr_finder.h"
#include "decode2d/qr_geom.h"
#include "frame/frame_ops.h"
#include "simd/simd.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace se {
namespace qr {
extern int g_debug;
extern int g_fill2;
namespace {

constexpr int kMinContrast = 18;   // block range below this = flat (noise sigma ~3 stays below)
constexpr int kMaxClusters = 96;
constexpr float kTol = 0.5f;       // +-50 % per run (row scan)
constexpr float kTolCross = 0.65f; // vertical / horizontal re-check
// 2 finders + inferred third (glare over one finder): up to v21. Larger hypotheses were mostly
// glare / texture pairs whose huge quads cost ~50 ms each in the still cascade (status/N.md).
constexpr float kMax2FinderDim = 101.f;
constexpr float kInkMinModule = 1.8f;  // px: below this a run bias is quantisation, not ink
constexpr float kSolidRows = 2.2f;     // row hits per module of a real finder: its centre is 3 modules high
constexpr int kCutSeeds = 3;           // cut finders are searched around this many solid hits
constexpr float kCutReach = 40.f;      // modules around a seed: v4 corner to corner is 37
constexpr float kOddPairTiming = 0.8f;
constexpr float kCutMaxModule = 4.5f;  // px: larger centres swallow the 15x15 threshold window

inline size_t alignUp(size_t v) { return (v + 63) & ~size_t(63); }

struct Cluster {
  float x, y, module;
  float sx, sy, sm;  // sums
  int count;
  int lastRow;
};

struct Clusters {
  Cluster c[kMaxClusters];
  int n = 0;
  int rowStepHint = 1;
  // findFinderNear only: retry the cross-checks off the centre line (a scratch / fold through the
  // ring on real labels). Not in the frame-wide scan: there it turns half-glared finders into hits
  // with biased centres (qr_bench "glare over a finder" 98 -> 90 %).
  bool offCentreRetry = false;
  // findFinderNear last pass only: one outer dark ring may merge with a dark background (label cut at
  // the finder, no quiet zone: Foil-missing_limit, Glare_on_parte clips). Not in the frame-wide scan.
  bool openEnd = false;
  // rings printed too thin or too bold (ratioInk). Only where the nominal widths found nothing.
  bool ink = false;
  // fast path: does a recent cluster already cover this row hit?
  int findRecent(float cx, int y, float module) {
    for (int i = n - 1; i >= 0; --i) {
      Cluster& k = c[i];
      if (k.lastRow < y - 2 * rowStepHint) continue;
      if (std::fabs(cx - k.x) < 0.6f * k.module && std::fabs(module - k.module) < 0.4f * k.module) return i;
    }
    return -1;
  }
  void add(float x, float y, float module, int row) {
    for (int i = 0; i < n; ++i) {
      Cluster& k = c[i];
      const float lim = 1.5f * std::max(k.module, module);
      if (std::fabs(x - k.x) < lim && std::fabs(y - k.y) < lim &&
          std::max(k.module, module) < 1.7f * std::min(k.module, module)) {
        k.sx += x; k.sy += y; k.sm += module; ++k.count;
        k.x = k.sx / k.count; k.y = k.sy / k.count; k.module = k.sm / k.count;
        k.lastRow = row;
        return;
      }
    }
    if (n == kMaxClusters) {
      // replace the weakest single-hit cluster
      int w = -1;
      for (int i = 0; i < n; ++i)
        if (c[i].count == 1 && c[i].lastRow < row - 8) { w = i; break; }
      if (w < 0) return;
      c[w] = c[--n];
    }
    c[n++] = {x, y, module, x, y, module, 1, row};
  }
};

inline bool ratioOk(const int r[5], float tol, float* module) {
  const int total = r[0] + r[1] + r[2] + r[3] + r[4];
  if (total < 9) return false;  // module >= ~1.3 px
  const float m = total / 7.0f;
  const float d = m * tol;
  if (std::fabs(r[0] - m) > d || std::fabs(r[1] - m) > d || std::fabs(r[3] - m) > d || std::fabs(r[4] - m) > d)
    return false;
  if (std::fabs(r[2] - 3 * m) > 3 * d) return false;
  *module = m;
  return true;
}

// 1:1:3:1:1 printed too thin or too bold (QR on foil: rings of 0.5 module, gaps of 1.8). The bias moves both
// edges of every dark run, so the distances between like edges stay 2:4:4:2.
inline bool inkOff(int dist, int ref) { return std::abs(48 * dist - 4 * ref) > ref; }  // more than 1/4 off ref / 12
inline bool ratioInk(const int r[5], float* module) {
  const int s = r[0] + r[4] + 2 * (r[1] + r[2] + r[3]);  // 12 modules
  if (s < 12 * kInkMinModule) return false;
  if (inkOff(r[0] + r[1], 2 * s) || inkOff(r[3] + r[4], 2 * s) || inkOff(r[1] + r[2], 4 * s) || inkOff(r[2] + r[3], 4 * s))
    return false;
  if (std::min({r[0], r[1], r[3], r[4]}) * 48 < s || r[2] * 12 < s) return false;  // rings >= 1/4 module, centre >= 1
  *module = s / 12.0f;
  return true;
}

// 1:1:3:1:1 with one outer dark run open-ended (>= ~1 module): module from the inner 5 modules.
inline bool ratioOpen(const int r[5], float tol, float* module) {
  const int inner = r[1] + r[2] + r[3];
  if (inner < 7) return false;
  const float m = inner / 5.0f;
  const float d = m * tol;
  if (std::fabs(r[1] - m) > d || std::fabs(r[3] - m) > d || std::fabs(r[2] - 3 * m) > 3 * d) return false;
  if (r[0] < m - d || r[4] < m - d) return false;
  if (std::fabs(r[0] - m) > d && std::fabs(r[4] - m) > d) return false;  // only one side open
  *module = m;
  return true;
}

// ratioOpen + ratioInk: like-edge distances 4:4:2 towards the closed side.
inline bool ratioOpenInk(const int r[5], float* module) {
  for (int o = 0; o < 5; o += 4) {  // o: the open run
    const int far = r[4 - o], a = o ? r[1] : r[3], b = o ? r[3] : r[1];
    const int s = far + 2 * a + 2 * r[2] + b;  // 10 modules
    if (s < 10 * kInkMinModule || std::min({r[o], far, a, b}) * 40 < s || r[2] * 10 < s) continue;
    auto off = [s](int dist, int m) { return std::abs(10 * dist - m * s) * 4 > m * s; };
    if (off(far + a, 2) || off(a + r[2], 4) || off(r[2] + b, 4)) continue;
    *module = s / 10.0f;
    return true;
  }
  return false;
}

inline bool ratioAny(const int r[5], float tol, bool open, bool ink, float* module) {
  return ratioOk(r, tol, module) || (ink && ratioInk(r, module)) || (open && ratioOpen(r, tol, module)) ||
         (open && ink && ratioOpenInk(r, module));
}

// Walk from (x,y) along (dx,dy) collecting [centre-dark, light, dark] run lengths. Returns false
// if a run exceeds maxRun or the image border is hit before the outer dark run ends (open: the outer
// dark run may run on, it is clipped at maxRun).
template <class Dark>
bool walk(const Dark& dark, int w, int h, int x, int y, int dx, int dy, int maxRun, int runs[3], bool open = false) {
  runs[0] = runs[1] = runs[2] = 0;
  int state = 0;
  while (true) {
    if (x < 0 || y < 0 || x >= w || y >= h) return state == 2 && runs[2] > 0;
    const bool d = dark(x, y);
    if (state == 0) {
      if (!d) state = 1;
    } else if (state == 1) {
      if (d) state = 2;
    } else if (!d) {
      return true;
    }
    if (++runs[state] > maxRun) return open && state == 2;
    x += dx;
    y += dy;
  }
}

// Cross-check along direction (dx,dy) through (x,y). Returns centre offset (in steps) and total.
template <class Dark>
bool crossCheck(const Dark& dark, int w, int h, int x, int y, int dx, int dy, float expTotal, float tol,
                float* centreOff, float* total, bool open = false, bool ink = false) {
  const int maxRun = static_cast<int>(expTotal) + 4;
  int a[3], b[3];
  if (!dark(x, y)) return false;
  if (!walk(dark, w, h, x, y, -dx, -dy, maxRun, a, open)) return false;
  if (!walk(dark, w, h, x, y, dx, dy, maxRun, b, open)) return false;
  const int r[5] = {a[2], a[1], a[0] + b[0] - 1, b[1], b[2]};
  float m;
  if (!ratioAny(r, tol, open, ink, &m)) return false;
  const float t = 7 * m;
  if (t < 0.5f * expTotal || t > 2.0f * expTotal) return false;
  // centre of the centre run relative to (x,y): run spans [-(a0-1), b0-1]
  *centreOff = (static_cast<float>(b[0] - 1) - static_cast<float>(a[0] - 1)) * 0.5f;
  *total = t;
  return true;
}

struct BinDark {
  const uint8_t* bin;
  int w;
  bool operator()(int x, int y) const { return bin[static_cast<size_t>(y) * w + x] != 0; }
};

// A completed run ending at x (exclusive) on row y; runs[] holds the last 5 run lengths. If the
// last 5 runs (dark first) match 1:1:3:1:1, cross-check and add to the clusters.
template <class Dark>
inline void onPatternEnd(const Dark& dark, int w, int h, int x, int y, const int runs[5], float m, Clusters& cl) {
  const float total = 7 * m;
  const int c2start = x - runs[4] - runs[3] - runs[2];
  float cx = c2start + runs[2] * 0.5f;
  const int recent = cl.findRecent(cx, y, m);
  if (recent >= 0) {
    Cluster& k = cl.c[recent];
    k.lastRow = y;
    ++k.count;  // supporting hit, centre estimate already set by a full cross-check
    return;
  }
  float off, vt;
  int ix = static_cast<int>(cx);
  if (!crossCheck(dark, w, h, ix, y, 0, 1, total, kTolCross, &off, &vt, cl.openEnd, cl.ink)) {
    if (!cl.offCentreRetry) return;
    // same for the vertical check: columns 0.6 / 1.1 module off the run centre
    bool ok = false;
    for (float f : {-0.6f, 0.6f, -1.1f, 1.1f}) {
      const int xx = ix + static_cast<int>(std::lround(total * (f / 7.0f)));
      if (xx != ix && xx >= 0 && xx < w && crossCheck(dark, w, h, xx, y, 0, 1, total, kTolCross, &off, &vt, cl.openEnd, cl.ink)) {
        ok = true;
        break;
      }
    }
    if (!ok) return;
  }
  const float cy = y + 0.5f + off;
  float offh, ht;
  int iy = static_cast<int>(cy);
  if (!crossCheck(dark, w, h, ix, iy, 1, 0, total, kTolCross, &offh, &ht, cl.openEnd, cl.ink)) {
    if (!cl.offCentreRetry) return;
    // a scratch / fold / glare speck can cut the ring right on the centre row (real labels): retry the
    // horizontal check 0.6 / 1.1 module off centre (still inside the 3x3 centre); the vertical and
    // diagonal checks still apply
    bool ok = false;
    for (float f : {-0.6f, 0.6f, -1.1f, 1.1f}) {
      const int yy = iy + static_cast<int>(std::lround(total * (f / 7.0f)));
      if (yy != iy && yy >= 0 && yy < h && crossCheck(dark, w, h, ix, yy, 1, 0, total, kTolCross, &offh, &ht, cl.openEnd, cl.ink)) {
        ok = true;
        break;
      }
    }
    if (!ok) return;
  }
  cx = ix + 0.5f + offh;
  // chord midpoints of a rotated square drift: iterate v/h once more to converge
  float cy2 = cy;
  {
    float o2, t2;
    if (crossCheck(dark, w, h, static_cast<int>(cx), iy, 0, 1, vt, kTolCross, &o2, &t2, cl.openEnd, cl.ink)) {
      cy2 = iy + 0.5f + o2;
      vt = t2;
      float o3, t3;
      if (crossCheck(dark, w, h, static_cast<int>(cx), static_cast<int>(cy2), 1, 0, ht, kTolCross, &o3, &t3, cl.openEnd, cl.ink)) {
        cx = static_cast<int>(cx) + 0.5f + o3;
        ht = t3;
      }
    }
  }
  const float cyFinal = cy2;
  float offd, dt;
  // diagonal check (loose): the pattern must be present along at least one diagonal
  const bool diag = ht < 17.5f || vt < 17.5f ||  // < 2.5 px modules: too coarse for diagonals
                    crossCheck(dark, w, h, static_cast<int>(cx), iy, 1, 1, vt * 0.7071f, 0.75f, &offd, &dt, cl.openEnd, cl.ink) ||
                    crossCheck(dark, w, h, static_cast<int>(cx), iy, 1, -1, vt * 0.7071f, 0.75f, &offd, &dt, cl.openEnd, cl.ink);
  if (diag) cl.add(cx, cyFinal, (ht + vt) / 14.0f, y);
}

// Scan rows [y0,y1) x [x0,x1) for 1:1:3:1:1 runs, cross-check, and add to clusters.
template <class Dark>
void scanRegion(const Dark& dark, int w, int h, int x0, int y0, int x1, int y1, int rowStep, Clusters& cl) {
  for (int y = y0; y < y1; y += rowStep) {
    int runs[5] = {0, 0, 0, 0, 0};
    int nruns = 0;  // number of completed runs in the ring (max 5)
    bool cur = dark(x0, y);
    int curLen = 0;
    for (int x = x0; x <= x1; ++x) {
      const bool d = x < x1 ? dark(x, y) : !cur;
      if (d == cur) { ++curLen; continue; }
      // run [x - curLen, x) of colour cur completed
      if (nruns == 5) { for (int k = 0; k < 4; ++k) runs[k] = runs[k + 1]; runs[4] = curLen; }
      else runs[nruns++] = curLen;
      // a pattern ends with a dark run, starts with a dark run
      float m;
      if (cur && nruns == 5 && ratioAny(runs, kTol, cl.openEnd, cl.ink, &m))
        onPatternEnd(dark, w, h, x, y, runs, m, cl);
      cur = d;
      curLen = 1;
    }
  }
}

// Same result as scanRegion(BinDark, ...) over [x0,x1) x [y0,y1), but the run boundaries of a row
// are found 16 pixels at a time (SIMD compare of bin[x] vs bin[x+1] + bitmask), so flat stretches
// cost ~1 op per 16 px instead of a data-dependent branch per pixel. `bin` has row stride w.
// `rowMask` (optional, one byte per 8-row band) skips bands that hold no structure.
// fillIn (rowStep 2 only): after each scanned row, row y+1 is also scanned, but only around the
// patterns that passed the ratio test on row y (+- half a pattern width). This halves the scan cost
// while keeping (almost) every row through a finder centre. With g_fill2 the odd row is scanned
// around the hits of both even neighbours (a finder whose only clean rows are odd still needs one
// even-row hit within 1 row): no read-rate loss at 1.5-2 px modules (one-sided fill-in: -10 pts).
// cl.ink: ratioInk instead of the nominal widths, with cl.openEnd also one open end (every run is tested, no SIMD filter).
void scanRegionBin(const uint8_t* bin, int w, int h, int x0, int y0, int x1, int y1, int rowStep, Clusters& cl,
                   bool fillIn = false) {
  BinDark dark{bin, w};
  const bool ink = cl.ink;
  constexpr int kMaxT = 4096;
  // run boundaries of one row: T[0] = x0, ..., T[nt-1] = x1 (+ slack for unconditional stores)
  alignas(16) int T[kMaxT + 32];
  if (x1 - x0 > kMaxT) x1 = x0 + kMaxT;
  constexpr int kMaxHits = 64;
  int hitA[kMaxHits], hitB[kMaxHits], nHits = 0;
  bool record = false;
  auto handle = [&](int k, int nt, int y) {
    (void)nt;
    const int t0 = T[k - 4], t5 = T[k + 1];
    const int runs[5] = {T[k - 3] - t0, T[k - 2] - T[k - 3], T[k - 1] - T[k - 2], T[k] - T[k - 1], t5 - T[k]};
    float m;
    if (!(ink ? (cl.openEnd ? ratioAny(runs, kTol, true, true, &m) : ratioInk(runs, &m))
               : ratioOk(runs, kTol, &m)))
      return;
    if (record && nHits < kMaxHits) {
      hitA[nHits] = t0 - (t5 - t0) / 2;
      hitB[nHits] = t5 + (t5 - t0) / 2;
      ++nHits;
    }
    onPatternEnd(dark, w, h, t5, y, runs, m, cl);
  };
  auto scanRow = [&](int y, int x0, int x1) {
    const uint8_t* r = bin + static_cast<size_t>(y) * w;
    int nt = 0;
    T[nt++] = x0;
    int x = x0;  // transitions at positions t in (x0, x1): r[t] != r[t-1]
#if SE_SIMD
    for (; x + 17 <= x1; x += 16) {
      const v128_t a = wasm_v128_load(r + x), b = wasm_v128_load(r + x + 1);
      uint32_t mbits = static_cast<uint32_t>(wasm_i8x16_bitmask(wasm_i8x16_ne(a, b)));
      if (!mbits) continue;
      const int cnt = __builtin_popcount(mbits);
      // branch-light extraction: 8 unconditional stores, loop only for dense chunks
      int* o = T + nt;
      const int base = x + 1;
      for (int i = 0; i < 8; ++i) {
        o[i] = base + __builtin_ctz(mbits | 0x10000u);
        mbits &= mbits - 1;
      }
      for (int i = 8; i < cnt; ++i) {
        o[i] = base + __builtin_ctz(mbits);
        mbits &= mbits - 1;
      }
      nt += cnt;
    }
#endif
    for (; x + 1 < x1; ++x)
      if (r[x + 1] != r[x]) T[nt++] = x + 1;
    T[nt++] = x1;  // the run in progress ends at the region border
    // run k = [T[k], T[k+1]) has colour r[x0] ^ (k & 1). A pattern ends with dark run k >= 4.
    // Integer pre-filter, strictly looser than ratioOk's float test (|r - T/7| <= T/14, centre 3x):
    // |14 r - 2 tot| <= tot + 2 (outer runs), |14 r2 - 6 tot| <= 3 tot + 6, tot >= 9.
    const int darkParity = (r[x0] != 0) ? 0 : 1;  // k with (k & 1) == darkParity are dark runs
    int k = 4;
    if (ink && cl.openEnd) {
      for (k += darkParity; k + 1 < nt; k += 2) handle(k, nt, y);
      return;
    }
#if SE_SIMD
    for (int i = nt; i < nt + 8; ++i) T[i] = T[nt - 1];  // pad: zero-length runs never pass
    const uint32_t parMask = darkParity ? 0xAu : 0x5u;     // lanes k, k+1, k+2, k+3 (k even)
    const v128_t nine = wasm_i32x4_splat(8), two = wasm_i32x4_splat(2);
    auto inkNear = [](v128_t hi, v128_t lo, v128_t ref) {  // !inkOff: 3 ref <= 48 dist <= 5 ref
      const v128_t d = wasm_i32x4_sub(hi, lo), d48 = wasm_i32x4_shl(wasm_i32x4_add(wasm_i32x4_shl(d, 1), d), 4);
      const v128_t r4 = wasm_i32x4_shl(ref, 2);
      return wasm_v128_and(wasm_i32x4_ge(d48, wasm_i32x4_sub(r4, ref)), wasm_i32x4_le(d48, wasm_i32x4_add(r4, ref)));
    };
    for (; k + 1 < nt; k += 4) {
      const v128_t tA = wasm_v128_load(T + k - 4), tB = wasm_v128_load(T + k - 3), tC = wasm_v128_load(T + k - 2);
      const v128_t tD = wasm_v128_load(T + k - 1), tE = wasm_v128_load(T + k), tF = wasm_v128_load(T + k + 1);
      const v128_t tot = wasm_i32x4_sub(tF, tA);
      const v128_t t2 = wasm_i32x4_add(tot, tot), lim = wasm_i32x4_add(tot, two);
      const v128_t nlim = wasm_i32x4_neg(lim);
      auto r14 = [](v128_t hi, v128_t lo) {
        const v128_t d = wasm_i32x4_sub(hi, lo);
        return wasm_i32x4_sub(wasm_i32x4_shl(d, 4), wasm_i32x4_shl(d, 1));
      };
      auto within = [&](v128_t v, v128_t l, v128_t nl) {
        return wasm_v128_and(wasm_i32x4_gt(v, wasm_i32x4_sub(nl, wasm_i32x4_splat(1))), wasm_i32x4_lt(v, wasm_i32x4_add(l, wasm_i32x4_splat(1))));
      };
      v128_t ok = wasm_i32x4_gt(tot, nine);
      if (ink) {
        const v128_t s2 = wasm_i32x4_shl(wasm_i32x4_add(tot, wasm_i32x4_sub(tE, tB)), 1), s4 = wasm_i32x4_shl(s2, 1);
        ok = wasm_v128_and(ok, wasm_v128_and(wasm_v128_and(inkNear(tC, tA, s2), inkNear(tF, tD, s2)),
                                             wasm_v128_and(inkNear(tD, tB, s4), inkNear(tE, tC, s4))));
      } else {
        ok = wasm_v128_and(ok, within(wasm_i32x4_sub(r14(tB, tA), t2), lim, nlim));
        ok = wasm_v128_and(ok, within(wasm_i32x4_sub(r14(tC, tB), t2), lim, nlim));
        ok = wasm_v128_and(ok, within(wasm_i32x4_sub(r14(tE, tD), t2), lim, nlim));
        ok = wasm_v128_and(ok, within(wasm_i32x4_sub(r14(tF, tE), t2), lim, nlim));
        const v128_t lim3 = wasm_i32x4_add(wasm_i32x4_add(lim, lim), lim);
        ok = wasm_v128_and(ok, within(wasm_i32x4_sub(r14(tD, tC), wasm_i32x4_add(wasm_i32x4_add(t2, t2), t2)), lim3,
                                      wasm_i32x4_neg(lim3)));
      }
      uint32_t bits = static_cast<uint32_t>(wasm_i32x4_bitmask(ok)) & parMask;
      while (bits) {
        const int kk = k + __builtin_ctz(bits);
        bits &= bits - 1;
        if (kk + 1 < nt) handle(kk, nt, y);
      }
    }
#else
    k += darkParity;
    for (; k + 1 < nt; k += 2) {
      const int tot = T[k + 1] - T[k - 4];
      if (tot < 9) continue;
      const int t2 = 2 * tot, lim = tot + 2;
      auto bad = [&](int d, int ref, int l) { return std::abs(14 * d - ref) > l; };
      if (!ink && (bad(T[k - 3] - T[k - 4], t2, lim) || bad(T[k - 2] - T[k - 3], t2, lim) || bad(T[k] - T[k - 1], t2, lim) ||
          bad(T[k + 1] - T[k], t2, lim) || bad(T[k - 1] - T[k - 2], 3 * t2, 3 * lim)))
        continue;
      handle(k, nt, y);
    }
#endif
  };
  if (!fillIn || rowStep != 2) {
    for (int y = y0; y < y1; y += rowStep) scanRow(y, x0, x1);
    return;
  }
  if (g_fill2) {
    // two-sided fill-in: odd row y-1 is scanned around the pattern hits of both even neighbours
    // (y-2 and y), so a finder seen only on odd rows still needs one even-row hit within 1 row
    int pA[kMaxHits], pB[kMaxHits], np = 0;  // ranges of the previous even row
    for (int y = y0; y < y1; y += 2) {
      nHits = 0;
      record = true;
      scanRow(y, x0, x1);
      record = false;
      if (y - 1 > y0) {
        // merge previous + current ranges (both sorted by x), scan row y - 1 there
        int mA[2 * kMaxHits], mB[2 * kMaxHits], nm = 0, i = 0, j = 0;
        while (i < np || j < nHits) {
          const bool takeP = j >= nHits || (i < np && pA[i] <= hitA[j]);
          mA[nm] = takeP ? pA[i] : hitA[j];
          mB[nm] = takeP ? pB[i++] : hitB[j++];
          ++nm;
        }
        for (int k = 0; k < nm;) {
          int a = std::max(x0, mA[k]), b = std::min(x1, mB[k]);
          int l = k + 1;
          while (l < nm && mA[l] <= b) b = std::min(x1, std::max(b, mB[l++]));
          if (b - a >= 9) scanRow(y - 1, a, b);
          k = l;
        }
      }
      np = nHits;
      std::memcpy(pA, hitA, sizeof(int) * size_t(nHits));
      std::memcpy(pB, hitB, sizeof(int) * size_t(nHits));
    }
    // last odd row after the final even row
    const int yl = y0 + ((y1 - y0 - 1) & ~1) + 1;
    if (yl < y1)
      for (int k = 0; k < np; ++k) {
        const int a = std::max(x0, pA[k]), b = std::min(x1, pB[k]);
        if (b - a >= 9) scanRow(yl, a, b);
      }
    return;
  }
  for (int y = y0; y < y1; y += 2) {
    nHits = 0;
    record = true;
    scanRow(y, x0, x1);
    record = false;
    if (y + 1 >= y1) continue;
    for (int i = 0; i < nHits;) {  // hits are in increasing x: merge overlapping ranges
      int a = std::max(x0, hitA[i]), b = std::min(x1, hitB[i]);
      int j = i + 1;
      while (j < nHits && hitA[j] <= b) b = std::min(x1, std::max(b, hitB[j++]));
      if (b - a >= 9) scanRow(y + 1, a, b);
      i = j;
    }
  }
}

void mergeClusters(Clusters& cl) {
  for (int i = 0; i < cl.n; ++i)
    for (int j = i + 1; j < cl.n; ++j) {
      Cluster& a = cl.c[i];
      Cluster& b = cl.c[j];
      const float lim = 1.2f * std::max(a.module, b.module);
      if (std::fabs(a.x - b.x) < lim && std::fabs(a.y - b.y) < lim) {
        const int n = a.count + b.count;
        a.x = (a.x * a.count + b.x * b.count) / n;
        a.y = (a.y * a.count + b.y * b.count) / n;
        a.module = (a.module * a.count + b.module * b.count) / n;
        a.count = n;
        cl.c[j] = cl.c[--cl.n];
        --j;
      }
    }
}

struct ConstDark {
  const ImageView* img;
  int T;
  bool operator()(int x, int y) const { return img->at(x, y) < T; }
};

}  // namespace

}  // namespace qr

namespace {

using qr::alignUp;

struct Layout {
  size_t integral, range3, range7, bin, half, total;
  int bw, bh;
};

Layout layoutFor(int w, int h) {
  Layout L;
  L.bw = (w + 7) / 8;
  L.bh = (h + 7) / 8;
  size_t off = 0;
  L.integral = off; off = alignUp(off + static_cast<size_t>(w + 1) * (h + 1) * 4);
  L.range3 = off; off = alignUp(off + static_cast<size_t>(L.bw) * L.bh * 2);  // min,max scratch then range
  L.range7 = off; off = alignUp(off + static_cast<size_t>(L.bw) * L.bh * 2);
  L.bin = off; off = alignUp(off + static_cast<size_t>(w) * h);
  L.half = off; off = alignUp(off + static_cast<size_t>(w / 2) * (h / 2));  // pyramid level 1 image
  L.total = off + 64;
  return L;
}

}  // namespace

size_t localizeQRScratchBytes(int w, int h) { return layoutFor(w, h).total; }

namespace qr {

// Reference binarizer (wave 1, kept for the parity test): bin with the 15x15 integral mean,
// falling back to 45x45 in flat blocks.
static void binarizeRef(const ImageView& img, uint8_t* base, const Layout& L, uint8_t* bin) {
  const int w = img.w, h = img.h;
  uint32_t* I = reinterpret_cast<uint32_t*>(base + L.integral);
  const int iw = w + 1;
  std::memset(I, 0, sizeof(uint32_t) * iw);
  for (int y = 0; y < h; ++y) {
    const uint8_t* r = img.row(y);
    uint32_t* prev = I + static_cast<size_t>(y) * iw;
    uint32_t* cur = prev + iw;
    cur[0] = 0;
    uint32_t s = 0;
    for (int x = 0; x < w; ++x) {
      s += r[x];
      cur[x + 1] = prev[x + 1] + s;
    }
  }
  // block min/max -> range, then dilate 3x3 and 7x7
  const int bw = L.bw, bh = L.bh;
  uint8_t* mn = base + L.range3;           // bw*bh
  uint8_t* mx = mn + static_cast<size_t>(bw) * bh;
  for (int by = 0; by < bh; ++by)
    for (int bx = 0; bx < bw; ++bx) {
      int lo = 255, hi = 0;
      for (int y = by * 8; y < std::min(h, by * 8 + 8); ++y) {
        const uint8_t* r = img.row(y);
        for (int x = bx * 8; x < std::min(w, bx * 8 + 8); ++x) { lo = std::min<int>(lo, r[x]); hi = std::max<int>(hi, r[x]); }
      }
      mn[by * bw + bx] = static_cast<uint8_t>(lo);
      mx[by * bw + bx] = static_cast<uint8_t>(hi);
    }
  uint8_t* r3 = base + L.range7;            // 3x3 dilated range
  uint8_t* r7 = r3 + static_cast<size_t>(bw) * bh;  // 7x7 dilated range
  // separable min/max dilation of the block maps -> range maps (3x3 and 7x7 blocks)
  uint8_t* tmn = bin;  // bin is written later: use it as temporary storage (2 * bw * bh bytes)
  uint8_t* tmx = bin + static_cast<size_t>(bw) * bh;
  auto dil = [&](int rad, uint8_t* dst) {
    for (int by = 0; by < bh; ++by)
      for (int bx = 0; bx < bw; ++bx) {
        int lo = 255, hi = 0;
        for (int xx = std::max(0, bx - rad); xx <= std::min(bw - 1, bx + rad); ++xx) {
          lo = std::min<int>(lo, mn[by * bw + xx]);
          hi = std::max<int>(hi, mx[by * bw + xx]);
        }
        tmn[by * bw + bx] = static_cast<uint8_t>(lo);
        tmx[by * bw + bx] = static_cast<uint8_t>(hi);
      }
    for (int by = 0; by < bh; ++by)
      for (int bx = 0; bx < bw; ++bx) {
        int lo = 255, hi = 0;
        for (int yy = std::max(0, by - rad); yy <= std::min(bh - 1, by + rad); ++yy) {
          lo = std::min<int>(lo, tmn[yy * bw + bx]);
          hi = std::max<int>(hi, tmx[yy * bw + bx]);
        }
        dst[by * bw + bx] = static_cast<uint8_t>(hi - lo);
      }
  };
  dil(1, r3);
  dil(3, r7);
  // pass 1: 15x15 mean everywhere (branch-free interior, vectorisable)
  for (int y = 0; y < h; ++y) {
    const uint8_t* r = img.row(y);
    uint8_t* o = bin + static_cast<size_t>(y) * w;
    const int ya = std::max(0, y - 7), yb = std::min(h, y + 8);
    const uint32_t* Ia = I + static_cast<size_t>(ya) * iw;
    const uint32_t* Ib = I + static_cast<size_t>(yb) * iw;
    const uint32_t hgt = static_cast<uint32_t>(yb - ya);
    const int x0 = std::min(7, w), x1 = std::max(x0, w - 7);
    for (int x = 0; x < x0; ++x) {
      const int xa = 0, xb = std::min(w, x + 8);
      const uint32_t s = Ib[xb] - Ib[xa] - Ia[xb] + Ia[xa];
      o[x] = static_cast<uint32_t>(r[x]) * (static_cast<uint32_t>(xb - xa) * hgt) < s;
    }
    const uint32_t area = 15 * hgt;
    for (int x = x0; x < x1; ++x) {
      const uint32_t s = Ib[x + 8] - Ib[x - 7] - Ia[x + 8] + Ia[x - 7];
      o[x] = static_cast<uint32_t>(r[x]) * area < s;
    }
    for (int x = x1; x < w; ++x) {
      const int xa = std::max(0, x - 7), xb = w;
      const uint32_t s = Ib[xb] - Ib[xa] - Ia[xb] + Ia[xa];
      o[x] = static_cast<uint32_t>(r[x]) * (static_cast<uint32_t>(xb - xa) * hgt) < s;
    }
  }
  // pass 2: flat blocks -> 45x45 mean, or "no structure" (light) if flat at that scale too
  for (int by = 0; by < bh; ++by)
    for (int bx = 0; bx < bw; ++bx) {
      if (r3[by * bw + bx] >= kMinContrast) continue;
      const bool wide = r7[by * bw + bx] >= kMinContrast;
      for (int y = by * 8; y < std::min(h, by * 8 + 8); ++y) {
        const uint8_t* r = img.row(y);
        uint8_t* o = bin + static_cast<size_t>(y) * w;
        if (!wide) {
          for (int x = bx * 8; x < std::min(w, bx * 8 + 8); ++x) o[x] = 0;
          continue;
        }
        const int Ya = std::max(0, y - 22), Yb = std::min(h, y + 23);
        const uint32_t* JA = I + static_cast<size_t>(Ya) * iw;
        const uint32_t* JB = I + static_cast<size_t>(Yb) * iw;
        const int xs = bx * 8, xe = std::min(w, bx * 8 + 8);
        if (xs >= 22 && xe + 23 <= w) {
          const uint32_t ar = static_cast<uint32_t>(45 * (Yb - Ya));
          for (int x = xs; x < xe; ++x) {
            const uint32_t s = JB[x + 23] - JB[x - 22] - JA[x + 23] + JA[x - 22];
            o[x] = static_cast<uint32_t>(r[x]) * ar < s;
          }
        } else {
          for (int x = xs; x < xe; ++x) {
            const int xa = std::max(0, x - 22), xb = std::min(w, x + 23);
            const uint32_t s = JB[xb] - JB[xa] - JA[xb] + JA[xa];
            const uint32_t ar = static_cast<uint32_t>((xb - xa) * (Yb - Ya));
            o[x] = static_cast<uint32_t>(r[x]) * ar < s ? 1 : 0;
          }
        }
      }
    }
}

// Fast binarizer (wave 2). Same 15x15-mean rule as binarizeRef (bit-exact on blocks with local
// contrast), but no integral image:
//  - the 15x15 window sums come from a vertical running column sum (u16, one fused add/sub pass per
//    row) and a horizontal 3+5-tap box (u16: max 225 * 255 = 57375); zero padding around the column
//    sums makes border windows clamped windows;
//  - the pixel compare r * area < sum runs 16 px per step, and is skipped on 16-px chunks whose two
//    blocks are flat (their output is overwritten below);
//  - flat blocks (8x8 block range dilated 3x3 < kMinContrast) use the mean of the 5x5 surrounding
//    blocks (40x40 px, from 8x8 block sums) instead of binarizeRef's per-pixel 45x45 mean, or 0 if
//    flat at that scale too (7x7 blocks). This is the only intended difference from binarizeRef.
// kSimd = false is the scalar reference of the same algorithm (parity test).
template <bool kSimd>
static void binarizeFastT(const ImageView& img, uint8_t* base, const Layout& L, uint8_t* bin) {
  const int w = img.w, h = img.h;
  const int bw = L.bw, bh = L.bh;
  constexpr int kPad = 16;  // >= 9 (15 window radius + H3 reach) + vector overrun
  uint16_t* c15 = reinterpret_cast<uint16_t*>(base + L.integral);
  uint16_t* h3 = c15 + (w + 2 * kPad);
  uint16_t* bsum = h3 + (w + 2 * kPad);           // bw * bh block sums (u16: 64 * 255)
  uint32_t* fmean = reinterpret_cast<uint32_t*>(bsum + ((static_cast<size_t>(bw) * bh + 7) & ~size_t(7)));  // bw * 2
  int32_t* wideBx = reinterpret_cast<int32_t*>(fmean + 2 * bw);  // bw
  uint8_t* keep = reinterpret_cast<uint8_t*>(wideBx + bw);       // bw * 8 (+ pad)
  int nWide = 0;
  bool bandFlat = false;
  uint32_t* hsum = reinterpret_cast<uint32_t*>(keep + bw * 8 + 64);  // bw * bh: 5-block horizontal sums
  uint32_t* colW = hsum + static_cast<size_t>(bw) * bh;             // pixel width of 5 blocks around bx
  uint32_t* rowH = colW + bw;                                       // pixel height of 5 block rows around by
  std::memset(c15, 0, sizeof(uint16_t) * 2 * (w + 2 * kPad));
  uint16_t* C15 = c15 + kPad;
  uint16_t* H3 = h3 + kPad;

  // block min / max / sum: vertical over the 8 rows of a band, then an 8-wide horizontal reduce
  uint8_t* mn = base + L.range3;
  uint8_t* mx = mn + static_cast<size_t>(bw) * bh;
  {
    uint8_t* vmn = bin;  // bin is written later; use 4 * w bytes of it as temporary rows
    uint8_t* vmx = bin + w;
    uint16_t* vs = reinterpret_cast<uint16_t*>(bin + 2 * w + (w & 1));
    for (int by = 0; by < bh; ++by) {
      const int ya = by * 8, yb = std::min(h, by * 8 + 8);
      int x = 0;
#if SE_SIMD
      if constexpr (kSimd) {
        for (; x + 16 <= w; x += 16) {
          v128_t a = wasm_v128_load(img.row(ya) + x), b = a;
          v128_t sl = wasm_u16x8_extend_low_u8x16(a), sh = wasm_u16x8_extend_high_u8x16(a);
          for (int y = ya + 1; y < yb; ++y) {
            const v128_t v = wasm_v128_load(img.row(y) + x);
            a = wasm_u8x16_min(a, v);
            b = wasm_u8x16_max(b, v);
            sl = wasm_i16x8_add(sl, wasm_u16x8_extend_low_u8x16(v));
            sh = wasm_i16x8_add(sh, wasm_u16x8_extend_high_u8x16(v));
          }
          wasm_v128_store(vmn + x, a);
          wasm_v128_store(vmx + x, b);
          wasm_v128_store(vs + x, sl);
          wasm_v128_store(vs + x + 8, sh);
        }
      }
#endif
      for (; x < w; ++x) {
        uint8_t lo = 255, hi = 0;
        uint16_t sm = 0;
        for (int y = ya; y < yb; ++y) {
          const uint8_t v = img.row(y)[x];
          lo = std::min(lo, v);
          hi = std::max(hi, v);
          sm = static_cast<uint16_t>(sm + v);
        }
        vmn[x] = lo;
        vmx[x] = hi;
        vs[x] = sm;
      }
      for (int bx = 0; bx < bw; ++bx) {
        uint8_t lo = 255, hi = 0;
        uint16_t sm = 0;
        for (int xx = bx * 8; xx < std::min(w, bx * 8 + 8); ++xx) {
          lo = std::min(lo, vmn[xx]);
          hi = std::max(hi, vmx[xx]);
          sm = static_cast<uint16_t>(sm + vs[xx]);
        }
        mn[by * bw + bx] = lo;
        mx[by * bw + bx] = hi;
        bsum[by * bw + bx] = sm;
      }
    }
  }
  uint8_t* r3 = base + L.range7;
  uint8_t* r7 = r3 + static_cast<size_t>(bw) * bh;
  {
    // separable min/max dilation (radius 1 and 3) of the block maps into range maps. Horizontal
    // pass on padded rows (pad 255 for min, 0 for max) so the inner loops are branch-free.
    const int pw = bw + 8;
    uint8_t* pmn = bin;                    // padded row copies
    uint8_t* pmx = pmn + pw;
    uint8_t* h1n = pmx + pw;               // horizontal results, radius 1 and 3: bw * bh each
    uint8_t* h1x = h1n + static_cast<size_t>(bw) * bh;
    uint8_t* h3n = h1x + static_cast<size_t>(bw) * bh;
    uint8_t* h3x = h3n + static_cast<size_t>(bw) * bh;
    for (int by = 0; by < bh; ++by) {
      std::memset(pmn, 255, pw);
      std::memset(pmx, 0, pw);
      std::memcpy(pmn + 4, mn + by * bw, bw);
      std::memcpy(pmx + 4, mx + by * bw, bw);
      const size_t o = static_cast<size_t>(by) * bw;
      int bx = 0;
#if SE_SIMD
      if constexpr (kSimd) {
        for (; bx + 16 <= bw; bx += 16) {
          const uint8_t* a = pmn + bx + 4;
          const uint8_t* b = pmx + bx + 4;
          const v128_t n1 = wasm_u8x16_min(wasm_u8x16_min(wasm_v128_load(a - 1), wasm_v128_load(a)), wasm_v128_load(a + 1));
          const v128_t x1 = wasm_u8x16_max(wasm_u8x16_max(wasm_v128_load(b - 1), wasm_v128_load(b)), wasm_v128_load(b + 1));
          wasm_v128_store(h1n + o + bx, n1);
          wasm_v128_store(h1x + o + bx, x1);
          wasm_v128_store(h3n + o + bx, wasm_u8x16_min(wasm_u8x16_min(n1, wasm_u8x16_min(wasm_v128_load(a - 3), wasm_v128_load(a - 2))),
                                                       wasm_u8x16_min(wasm_v128_load(a + 2), wasm_v128_load(a + 3))));
          wasm_v128_store(h3x + o + bx, wasm_u8x16_max(wasm_u8x16_max(x1, wasm_u8x16_max(wasm_v128_load(b - 3), wasm_v128_load(b - 2))),
                                                       wasm_u8x16_max(wasm_v128_load(b + 2), wasm_v128_load(b + 3))));
        }
      }
#endif
      for (; bx < bw; ++bx) {
        const uint8_t* a = pmn + bx + 4;
        const uint8_t* b = pmx + bx + 4;
        const uint8_t n1 = std::min(std::min(a[-1], a[0]), a[1]);
        const uint8_t x1 = std::max(std::max(b[-1], b[0]), b[1]);
        h1n[o + bx] = n1;
        h1x[o + bx] = x1;
        h3n[o + bx] = std::min(std::min(n1, std::min(a[-3], a[-2])), std::min(a[2], a[3]));
        h3x[o + bx] = std::max(std::max(x1, std::max(b[-3], b[-2])), std::max(b[2], b[3]));
      }
    }
    for (int by = 0; by < bh; ++by) {
      const int a1 = std::max(0, by - 1), b1 = std::min(bh - 1, by + 1);
      const int a3 = std::max(0, by - 3), b3 = std::min(bh - 1, by + 3);
      int bx = 0;
#if SE_SIMD
      if constexpr (kSimd) {
        for (; bx + 16 <= bw; bx += 16) {
          v128_t lo = wasm_v128_load(h1n + a1 * bw + bx), hi = wasm_v128_load(h1x + a1 * bw + bx);
          for (int yy = a1 + 1; yy <= b1; ++yy) {
            lo = wasm_u8x16_min(lo, wasm_v128_load(h1n + yy * bw + bx));
            hi = wasm_u8x16_max(hi, wasm_v128_load(h1x + yy * bw + bx));
          }
          wasm_v128_store(r3 + by * bw + bx, wasm_i8x16_sub(hi, lo));
          lo = wasm_v128_load(h3n + a3 * bw + bx);
          hi = wasm_v128_load(h3x + a3 * bw + bx);
          for (int yy = a3 + 1; yy <= b3; ++yy) {
            lo = wasm_u8x16_min(lo, wasm_v128_load(h3n + yy * bw + bx));
            hi = wasm_u8x16_max(hi, wasm_v128_load(h3x + yy * bw + bx));
          }
          wasm_v128_store(r7 + by * bw + bx, wasm_i8x16_sub(hi, lo));
        }
      }
#endif
      for (; bx < bw; ++bx) {
        uint8_t lo = 255, hi = 0;
        for (int yy = a1; yy <= b1; ++yy) { lo = std::min(lo, h1n[yy * bw + bx]); hi = std::max(hi, h1x[yy * bw + bx]); }
        r3[by * bw + bx] = static_cast<uint8_t>(hi - lo);
        lo = 255; hi = 0;
        for (int yy = a3; yy <= b3; ++yy) { lo = std::min(lo, h3n[yy * bw + bx]); hi = std::max(hi, h3x[yy * bw + bx]); }
        r7[by * bw + bx] = static_cast<uint8_t>(hi - lo);
      }
    }
  }
  // 5-block box sums of the block sums (for the flat-block mean): pixel counts are separable
  for (int bx = 0; bx < bw; ++bx) {
    uint32_t cw = 0;
    for (int xx = std::max(0, bx - 2); xx <= std::min(bw - 1, bx + 2); ++xx) cw += static_cast<uint32_t>(std::min(w, xx * 8 + 8) - xx * 8);
    colW[bx] = cw;
  }
  {
    uint32_t* pr = reinterpret_cast<uint32_t*>(bin);  // padded u32 row: 2 zeros on each side (+ overrun)
    for (int by = 0; by < bh; ++by) {
      uint32_t rh = 0;
      for (int yy = std::max(0, by - 2); yy <= std::min(bh - 1, by + 2); ++yy) rh += static_cast<uint32_t>(std::min(h, yy * 8 + 8) - yy * 8);
      rowH[by] = rh;
      const uint16_t* bs = bsum + by * bw;
      uint32_t* hs = hsum + by * bw;
      pr[0] = pr[1] = 0;
      for (int bx = 0; bx < bw; ++bx) pr[bx + 2] = bs[bx];
      for (int k = 0; k < 8; ++k) pr[bw + 2 + k] = 0;
      int bx = 0;
#if SE_SIMD
      if constexpr (kSimd)
        for (; bx + 4 <= bw; bx += 4)
          wasm_v128_store(hs + bx, wasm_i32x4_add(wasm_i32x4_add(wasm_i32x4_add(wasm_v128_load(pr + bx), wasm_v128_load(pr + bx + 1)),
                                                                 wasm_i32x4_add(wasm_v128_load(pr + bx + 3), wasm_v128_load(pr + bx + 4))),
                                                  wasm_v128_load(pr + bx + 2)));
#endif
      for (; bx < bw; ++bx) hs[bx] = pr[bx] + pr[bx + 1] + pr[bx + 2] + pr[bx + 3] + pr[bx + 4];
    }
  }
  // C15 += row(add) - row(sub) (either may be null)
  auto updRow = [&](const uint8_t* add, const uint8_t* sub) {
    int x = 0;
#if SE_SIMD
    if constexpr (kSimd) {
      if (add && sub) {
        for (; x + 16 <= w; x += 16) {
          const v128_t va = wasm_v128_load(add + x), vb = wasm_v128_load(sub + x);
          const v128_t dl = wasm_i16x8_sub(wasm_u16x8_extend_low_u8x16(va), wasm_u16x8_extend_low_u8x16(vb));
          const v128_t dh = wasm_i16x8_sub(wasm_u16x8_extend_high_u8x16(va), wasm_u16x8_extend_high_u8x16(vb));
          wasm_v128_store(C15 + x, wasm_i16x8_add(wasm_v128_load(C15 + x), dl));
          wasm_v128_store(C15 + x + 8, wasm_i16x8_add(wasm_v128_load(C15 + x + 8), dh));
        }
      }
    }
#endif
    for (; x < w; ++x) C15[x] = static_cast<uint16_t>(C15[x] + (add ? add[x] : 0) - (sub ? sub[x] : 0));
  };
  int a15 = 0, b15 = 0;  // current row window [a, b)
  for (int y = 0; y < h; ++y) {
    const int ya = std::max(0, y - 7), yb = std::min(h, y + 8);
    while (b15 < yb || a15 < ya) {
      const uint8_t* add = b15 < yb ? img.row(b15++) : nullptr;
      const uint8_t* sub = a15 < ya ? img.row(a15++) : nullptr;
      updRow(add, sub);
    }
    const uint8_t* r = img.row(y);
    uint8_t* o = bin + static_cast<size_t>(y) * w;
    const uint16_t hgt = static_cast<uint16_t>(yb - ya);
    const uint16_t area = static_cast<uint16_t>(15 * hgt);
    const int by = y >> 3;
    const uint8_t* r3row = r3 + by * bw;
    const uint8_t* r7row = r7 + by * bw;
    // H3[i] = C[i-1] + C[i] + C[i+1] for i in [-8, w + 8)
    int i = -8;
#if SE_SIMD
    if constexpr (kSimd) {
      for (; i + 8 <= w + 8; i += 8)
        wasm_v128_store(H3 + i, wasm_i16x8_add(wasm_i16x8_add(wasm_v128_load(C15 + i - 1), wasm_v128_load(C15 + i)),
                                               wasm_v128_load(C15 + i + 1)));
    }
#endif
    for (; i < w + 8; ++i) H3[i] = static_cast<uint16_t>(C15[i - 1] + C15[i] + C15[i + 1]);
    int x = 0;
#if SE_SIMD
    if constexpr (kSimd) {
      const v128_t vArea = wasm_i16x8_splat(static_cast<int16_t>(area));
      const v128_t one = wasm_i8x16_splat(1);
      auto sum15 = [&](int xx) {
        return wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_add(wasm_v128_load(H3 + xx - 6), wasm_v128_load(H3 + xx - 3)),
                                             wasm_i16x8_add(wasm_v128_load(H3 + xx), wasm_v128_load(H3 + xx + 3))),
                              wasm_v128_load(H3 + xx + 6));
      };
      for (; x + 16 <= w; x += 16) {
        if (r3row[x >> 3] < kMinContrast && r3row[(x >> 3) + 1] < kMinContrast) continue;  // overwritten below
        const v128_t v = wasm_v128_load(r + x);
        const v128_t p0 = wasm_i16x8_mul(wasm_u16x8_extend_low_u8x16(v), vArea);
        const v128_t p1 = wasm_i16x8_mul(wasm_u16x8_extend_high_u8x16(v), vArea);
        const v128_t m0 = wasm_u16x8_lt(p0, sum15(x)), m1 = wasm_u16x8_lt(p1, sum15(x + 8));
        wasm_v128_store(o + x, wasm_v128_and(wasm_i8x16_narrow_i16x8(m0, m1), one));
      }
    }
#endif
    for (; x < w; ++x) {
      const uint32_t s = static_cast<uint32_t>(H3[x - 6]) + H3[x - 3] + H3[x] + H3[x + 3] + H3[x + 6];
      o[x] = static_cast<uint32_t>(r[x]) * area < s;
    }
    // border columns: the clamped window has a smaller area
    for (int xx = 0; xx < std::min(7, w); ++xx) {
      const uint32_t s = static_cast<uint32_t>(H3[xx - 6]) + H3[xx - 3] + H3[xx] + H3[xx + 3] + H3[xx + 6];
      const uint32_t ar = static_cast<uint32_t>(std::min(w, xx + 8)) * hgt;
      o[xx] = static_cast<uint32_t>(r[xx]) * ar < s;
    }
    for (int xx = std::max(7, w - 7); xx < w; ++xx) {
      const uint32_t s = static_cast<uint32_t>(H3[xx - 6]) + H3[xx - 3] + H3[xx] + H3[xx + 3] + H3[xx + 6];
      const uint32_t ar = static_cast<uint32_t>(w - std::max(0, xx - 7)) * hgt;
      o[xx] = static_cast<uint32_t>(r[xx]) * ar < s;
    }
    // flat blocks of this band: mean of the 5x5 surrounding blocks, or 0 ("no structure").
    // Per band: a keep mask (0 on flat pixels) and the list of flat blocks with a usable mean.
    if ((y & 7) == 0) {
      nWide = 0;
      for (int bx = 0; bx < bw; ++bx) {
        const bool flat = r3row[bx] < kMinContrast;
        std::memset(keep + bx * 8, flat ? 0 : 1, 8);
        if (!flat || r7row[bx] < kMinContrast) continue;
        uint32_t sm = 0;
        for (int yy = std::max(0, by - 2); yy <= std::min(bh - 1, by + 2); ++yy) sm += hsum[yy * bw + bx];
        const uint32_t np = rowH[by] * colW[bx];
        wideBx[nWide] = bx;
        fmean[2 * nWide] = sm;
        fmean[2 * nWide + 1] = np;
        ++nWide;
      }
      bandFlat = false;
      for (int bx = 0; bx < bw; ++bx) bandFlat |= r3row[bx] < kMinContrast;
    }
    if (bandFlat) {
      int xx = 0;
#if SE_SIMD
      if constexpr (kSimd)
        for (; xx + 16 <= w; xx += 16) wasm_v128_store(o + xx, wasm_v128_and(wasm_v128_load(o + xx), wasm_v128_load(keep + xx)));
#endif
      for (; xx < w; ++xx) o[xx] &= keep[xx];
      for (int k = 0; k < nWide; ++k) {
        const int xs = wideBx[k] * 8, xe = std::min(w, xs + 8);
        const uint32_t sm = fmean[2 * k], np = fmean[2 * k + 1];
        for (int x2 = xs; x2 < xe; ++x2) o[x2] = static_cast<uint32_t>(r[x2]) * np < sm;
      }
    }
  }
}

static void binarizeFast(const ImageView& img, uint8_t* base, const Layout& L, uint8_t* bin) {
  binarizeFastT<true>(img, base, L, bin);
}

bool findFinderNear(const ImageView& img, float px, float py, float moduleEst, float radiusMod, FinderHit* out,
                    bool thinInk) {
  if (moduleEst <= 0) return false;
  const float half = (radiusMod + 4.5f) * moduleEst + 2;
  const int x0 = std::max(0, static_cast<int>(px - half)), x1 = std::min(img.w, static_cast<int>(px + half) + 1);
  const int y0 = std::max(0, static_cast<int>(py - half)), y1 = std::min(img.h, static_cast<int>(py + half) + 1);
  if (x1 - x0 < 7 || y1 - y0 < 7) return false;
  // window threshold from a sparse histogram, ignoring saturated pixels (glare)
  int hist[256] = {0};
  const int step = std::max(1, static_cast<int>(std::sqrt((x1 - x0) * static_cast<float>(y1 - y0) / 4096.f)));
  int n = 0;
  for (int y = y0; y < y1; y += step) {
    const uint8_t* r = img.row(y);
    for (int x = x0; x < x1; x += step)
      if (r[x] < 250) { ++hist[r[x]]; ++n; }
  }
  if (n < 16) return false;
  int lo = 0, hi = 255, acc = 0;
  for (int i = 0; i < 256; ++i) { acc += hist[i]; if (acc >= n / 20) { lo = i; break; } }
  acc = 0;
  for (int i = 255; i >= 0; --i) { acc += hist[i]; if (acc >= n / 20) { hi = i; break; } }
  if (hi - lo < 8) return false;
  ConstDark dark{&img, (lo + hi + 1) / 2};
  const float maxD = std::max(radiusMod * moduleEst, 2.0f);
  // pass 0: centre-line cross-checks only; pass 1 (nothing found): off-centre retries, stricter
  // acceptance (rotated data texture also passes off-centre checks: qr_18 golden)
  for (int pass = 0; pass < 3; ++pass) {
    Clusters cl;
    cl.offCentreRetry = pass >= 1;
    cl.openEnd = pass == 2;
    cl.ink = pass == 2 && thinInk;
    scanRegion(dark, img.w, img.h, x0, y0, x1, y1, 1, cl);
    mergeClusters(cl);
    int best = -1;
    float bestScore = 0;
    for (int i = 0; i < cl.n; ++i) {
      const Cluster& k = cl.c[i];
      if (pass == 0 && (k.module < 0.5f * moduleEst || k.module > 2.0f * moduleEst)) continue;
      if (pass >= 1 && (k.module < 0.8f * moduleEst || k.module > 1.25f * moduleEst || k.count < 4)) continue;
      const float d = std::hypot(k.x - px, k.y - py);
      if (d > maxD) continue;
      const float s = k.count / (1.0f + d / moduleEst);
      if (s > bestScore) { bestScore = s; best = i; }
    }
    if (g_debug && pass == 1 && best >= 0)
      std::printf("  findFinderNear retry hit %.1f,%.1f m=%.2f n=%d\n", cl.c[best].x, cl.c[best].y, cl.c[best].module, cl.c[best].count);
    if (best < 0) continue;
    out->x = cl.c[best].x;
    out->y = cl.c[best].y;
    out->module = cl.c[best].module;
    out->count = cl.c[best].count;
    return true;
  }
  return false;
}

// Debug / bench knobs (0 in production):
int g_reference = 0;  // 1: wave-1 scalar binarizer + per-pixel scan (parity tests / A-B benches)
// bit 0: level-0 rows step 2 + fill-in, bit 1: same at level 1. Default 1 with g_fill2 (agent N):
// level-0 scan ~-45%, finder -16% (0.56 -> 0.47 ms, 640x360), qr_bench read rates within 1 image / 60.
int g_rowMode = 1;
int g_fill2 = 1;      // fill-in from both even neighbours (0: only from the row above, loses small codes)
int g_stageMask = 0;  // profiling: 1 = skip row scan, 2 = skip pyramid level 1, 4 = skip grouping, 8 = no early exit

static int findFindersImpl(const ImageView& img, uint8_t* base, const Layout& L, FinderHit* out, int maxOut,
                           int rowStep = 1, bool fillIn = false) {
  uint8_t* bin = base + L.bin;
  static_assert(sizeof(Clusters) < 8192, "clusters on stack");
  Clusters local;
  Clusters* cl = &local;
  cl->rowStepHint = rowStep;
  if (g_reference) {
    binarizeRef(img, base, L, bin);
    BinDark dark{bin, img.w};
    scanRegion(dark, img.w, img.h, 0, 0, img.w, img.h, rowStep, *cl);
  } else {
    binarizeFast(img, base, L, bin);
    if (!(g_stageMask & 1)) scanRegionBin(bin, img.w, img.h, 0, 0, img.w, img.h, rowStep, *cl, fillIn);
  }

  mergeClusters(*cl);
  // sort by count desc
  std::sort(cl->c, cl->c + cl->n, [](const Cluster& a, const Cluster& b) { return a.count > b.count; });
  int n = 0;
  for (int i = 0; i < cl->n && n < maxOut; ++i) {
    if (cl->c[i].count < 2) continue;
    out[n].x = cl->c[i].x;
    out[n].y = cl->c[i].y;
    out[n].module = cl->c[i].module;
    out[n].count = cl->c[i].count;
    ++n;
  }
  return n;
}

// Second look at the binary image of findFindersImpl when its hits form no triple; appends to hits[nh), at most
// maxHits in all, returns the new count. First the whole image with ratioInk. Then, from *nWhole on, finders cut by
// the label edge (their outer ring runs into the dark background): one outer run may stay open, only around solid hits,
// the code's other finders. cold: built for size, the scans it calls are not.
__attribute__((cold)) static int findOddFinders(const ImageView& img, const uint8_t* bin, FinderHit* hits, int nh, int maxHits, int* nWhole) {
  auto append = [&](const Clusters& cl, float mLo, float mHi) {
    for (int k = 0; k < cl.n && nh < maxHits; ++k) {
      const Cluster& c = cl.c[k];
      if (c.count < std::max(3.0f, kSolidRows * c.module) || c.module < mLo || c.module > mHi) continue;
      bool dup = false;
      for (int j = 0; j < nh; ++j) dup |= std::hypot(hits[j].x - c.x, hits[j].y - c.y) < 1.5f * c.module;
      if (!dup) hits[nh++] = {c.x, c.y, c.module, c.count};
    }
  };
  Clusters cl;
  cl.ink = true;
  cl.rowStepHint = 2;
  scanRegionBin(bin, img.w, img.h, 0, 0, img.w, img.h, 2, cl, true);
  mergeClusters(cl);
  append(cl, 0, 1e9f);
  *nWhole = nh;
  int seeds = 0;
  for (int i = 0; i < *nWhole && seeds < kCutSeeds; ++i) {
    const FinderHit f = hits[i];
    if (f.count < kSolidRows * f.module || f.module > kCutMaxModule) continue;
    ++seeds;
    const float reach = kCutReach * f.module;
    cl.n = 0;
    cl.rowStepHint = 1;
    cl.openEnd = true;
    scanRegionBin(bin, img.w, img.h, std::max(0, static_cast<int>(f.x - reach)),
               std::max(0, static_cast<int>(f.y - reach)), std::min(img.w, static_cast<int>(f.x + reach)),
               std::min(img.h, static_cast<int>(f.y + reach)), 1, cl);
    mergeClusters(cl);
    append(cl, f.module / 1.5f, f.module * 1.5f);
  }
  return nh;
}

}  // namespace qr

// ---------------------------------------------------------------------------------------------
// Grouping
namespace {

using qr::FinderHit;

struct Cand {
  Candidate c;
};

inline float dist(const FinderHit& a, const FinderHit& b) { return std::hypot(a.x - b.x, a.y - b.y); }

}  // namespace

namespace qr {
// Row/column run lengths through a finder rotated by `angle` are stretched by 1/cos(folded angle).
float rotationRunCorrection(float dx, float dy) {
  float a = std::fabs(std::atan2(dy, dx));
  a = std::fmod(a, 1.5707963f);
  if (a > 0.7853982f) a = 1.5707963f - a;
  return std::cos(a);
}
}  // namespace qr

namespace {

// Quad from TL/TR/BL finder centres (image coords) and the module count `dim`.
void quadFromFinders(const PointF& tl, const PointF& tr, const PointF& bl, float dim, float s, Quad* q) {
  const float k = 3.5f / (dim - 7);
  const PointF u{(tr.x - tl.x) * k, (tr.y - tl.y) * k};  // 3.5 modules along the TL->TR axis
  const PointF v{(bl.x - tl.x) * k, (bl.y - tl.y) * k};
  const PointF br{tr.x + bl.x - tl.x, tr.y + bl.y - tl.y};
  q->p[0] = {(tl.x - u.x - v.x) * s, (tl.y - u.y - v.y) * s};
  q->p[1] = {(tr.x + u.x - v.x) * s, (tr.y + u.y - v.y) * s};
  q->p[2] = {(br.x + u.x + v.x) * s, (br.y + u.y + v.y) * s};
  q->p[3] = {(bl.x - u.x + v.x) * s, (bl.y - u.y + v.y) * s};
}

// Run-based timing check between two finder centres (already shifted onto the timing row).
// mA, mB: module size along the line at each end (px). Returns a score in [0,1]: the fraction of
// interior runs with a plausible length, 0 if the run count is inconsistent with dimEst.
// lenient: for 2-finder hypotheses (glare): saturated samples are skipped, the run count and the
// dark ends are not checked, only the regularity of the visible runs.
float timingScore(const ImageView& img, PointF a, PointF b, float mA, float mB, float dimEst, int* dimOut = nullptr,
                  bool lenient = false) {
  if (dimOut) *dimOut = 0;
  const float len = std::hypot(b.x - a.x, b.y - a.y);
  const float step = std::max({0.33f, 0.25f * std::min(mA, mB), len / 1024.0f});
  int n = std::min(1024, static_cast<int>(len / step));
  if (n < 16) return 0;
  uint8_t bits[1024];
  float vals[1024];
  for (int i = 0; i < n; ++i) {
    const float t = static_cast<float>(i) / (n - 1);
    const float x = a.x + (b.x - a.x) * t, y = a.y + (b.y - a.y) * t;
    if (x < 0 || y < 0 || x >= img.w || y >= img.h) return 0;
    vals[i] = qr::sampleBilinear(img, x, y);
  }
  int nv = n;
  if (lenient) {  // drop saturated samples (glare)
    nv = 0;
    for (int i = 0; i < n; ++i)
      if (vals[i] < 250) vals[nv++] = vals[i];
    if (nv < 16) return 0;
  }
  const int nAll = n;
  (void)nAll;
  n = nv;
  int hist[64] = {0};
  for (int i = 0; i < n; ++i) ++hist[std::min(63, static_cast<int>(vals[i]) >> 2)];
  int p10i = 0, p90i = 63, acc = 0;
  for (int i = 0; i < 64; ++i) { acc += hist[i]; if (acc * 10 >= n) { p10i = i; break; } }
  acc = 0;
  for (int i = 63; i >= 0; --i) { acc += hist[i]; if (acc * 10 >= n) { p90i = i; break; } }
  const float p10 = p10i * 4.0f + 2, p90 = p90i * 4.0f + 2;
  const float T = 0.5f * (p10 + p90);
  for (int i = 0; i < n; ++i) bits[i] = vals[i] < T;
  const float vmin = p10, vmax = p90;
  if (vmax - vmin < 8) return 0;
  // runs; a run shorter than 0.35 module is absorbed into the previous run, and a following run of
  // the same colour as that previous run is merged into it as well
  int lenR[600], colR[600], nr = 0;
  int cur = bits[0], cs = 0;
  for (int i = 1; i <= n; ++i) {
    if (i < n && bits[i] == cur) continue;
    const int l = i - cs;
    const float t = (cs + i) * 0.5f / n;
    const float m = mA + (mB - mA) * t;
    if (nr > 0 && (l * step < 0.35f * m || colR[nr - 1] == cur)) {
      lenR[nr - 1] += l;
    } else if (nr < 600) {
      lenR[nr] = l;
      colR[nr] = cur;
      ++nr;
    }
    cs = i;
    if (i < n) cur = bits[i];
  }
  const int dim = nr + 12;
  if (dimOut) *dimOut = dim;
  if (nr < 5) return 0;
  if (lenient) {
    if (nr - 2 < 0.4f * (dimEst - 14)) return 0;
  } else {
    if (std::fabs(dim - dimEst) > 4.5f + 0.15f * dimEst) return 0;
    if (colR[0] != 1 || colR[nr - 1] != 1) return 0;  // must start and end inside the dark finder rows
  }
  int good = 0;
  float pos = static_cast<float>(lenR[0]);
  for (int r = 1; r + 1 < nr; ++r) {
    const float t = (pos + lenR[r] * 0.5f) / n;
    const float m = mA + (mB - mA) * t;
    const float l = lenR[r] * step;
    if (l > 0.45f * m && l < 1.7f * m) ++good;
    pos += lenR[r];
  }
  return static_cast<float>(good) / (nr - 2);
}

}  // namespace

namespace qr {
int timingRunDim(const ImageView& img, PointF a, PointF b, float mA, float mB, float dimEst, float* score) {
  int d = 0;
  const float s = timingScore(img, a, b, mA, mB, dimEst, &d);
  if (score) *score = s;
  if (s < 0.6f || d < 21 || d > 177 || (d - 17) % 4 != 0) return 0;
  return d;
}
}  // namespace qr

constexpr float kEarlyTriple = 0.55f;  // groupHits triple score for the level-1 skip
// 2-finder candidate score per unit of timing score (alt >= 0.75 -> 0.6-0.8, capped below every triple of the same image).
// Was 0.3: live, fake Code 128 candidates on the QR's own module texture (score ~1) pushed the
// QR out of the top-N on real labels (Bent clip: QR decoded on 3 of 57 frames). status/Q.md.
constexpr float kTwoFinderScore = 0.8f;

// Triples (timing-verified) + 2-finder candidates from the merged finder hits. *bestTriple = best
// triple score (geo * support), -1 if none. Hits from nNominal on are weaker (findOddFinders): a pair
// with one needs a cleaner timing pattern. From nWhole on they are cut finders, not paired with each other.
__attribute__((cold)) static int groupHits(const ImageView& img, float scaleToFull, FinderHit* hits, int nh, Candidate* out, int maxOut,
                     float* bestTriple, int nNominal = 99, int nWhole = 99) {
  constexpr int kMaxHits = 24;
  const float s = scaleToFull;

  struct Tri { int a, b, c; float score, dim, module; };  // a = TL, b = TR, c = BL
  Tri tris[64];
  int nt = 0;
  // hits are sorted by support; single/double-row hits are mostly texture and never form triples
  int timingBudget = 32;  // timing checks are the expensive part
  for (int i = 0; i < nh; ++i) {
    if (hits[i].count < 3) continue;
    for (int j = i + 1; j < nh; ++j) {
      if (hits[j].count < 3) continue;
      for (int k = j + 1; k < nh; ++k) {
        if (hits[k].count < 3) continue;
        const int idx[3] = {i, j, k};
        const float mmax = std::max({hits[i].module, hits[j].module, hits[k].module});
        const float mmin = std::min({hits[i].module, hits[j].module, hits[k].module});
        if (mmax > 2.6f * mmin) continue;
        // pick the vertex opposite the longest side as TL
        const float dij = dist(hits[i], hits[j]), dik = dist(hits[i], hits[k]), djk = dist(hits[j], hits[k]);
        int tl, p, q;
        float hyp;
        if (djk >= dij && djk >= dik) { tl = 0; p = 1; q = 2; hyp = djk; }
        else if (dik >= dij) { tl = 1; p = 0; q = 2; hyp = dik; }
        else { tl = 2; p = 0; q = 1; hyp = dij; }
        const FinderHit& T = hits[idx[tl]];
        const FinderHit& P = hits[idx[p]];
        const FinderHit& Q = hits[idx[q]];
        const float a = dist(T, P), b = dist(T, Q);
        if (std::max(a, b) > 2.0f * std::min(a, b)) continue;
        const float cosA = ((P.x - T.x) * (Q.x - T.x) + (P.y - T.y) * (Q.y - T.y)) / (a * b);
        if (std::fabs(cosA) > 0.5f) continue;
        (void)hyp;
        const float m = (hits[i].module + hits[j].module + hits[k].module) / 3 *
                        0.5f * (qr::rotationRunCorrection(P.x - T.x, P.y - T.y) + qr::rotationRunCorrection(Q.x - T.x, Q.y - T.y));
        const float dim = (a + b) * 0.5f / m + 7;
        if (dim < 17 || dim > 190) continue;
        const float cross = (P.x - T.x) * (Q.y - T.y) - (P.y - T.y) * (Q.x - T.x);
        int tr = idx[p], bl = idx[q];
        if (cross < 0) std::swap(tr, bl);
        // timing patterns: row 6 (TL->TR shifted 3 modules towards BL) and column 6
        const FinderHit& TRh = hits[tr];
        const FinderHit& BLh = hits[bl];
        // offsets of ~3 modules use each finder's own module size (perspective), clamped to the
        // triple's median, and a small offset search (the run-length module of a sheared finder is biased)
        const float rc = qr::rotationRunCorrection(TRh.x - T.x, TRh.y - T.y);
        const float lb = std::hypot(BLh.x - T.x, BLh.y - T.y), lr = std::hypot(TRh.x - T.x, TRh.y - T.y);
        const PointF uB{(BLh.x - T.x) / lb, (BLh.y - T.y) / lb}, uR{(TRh.x - T.x) / lr, (TRh.y - T.y) / lr};
        const float med = std::max(std::min(T.module, TRh.module), std::min(std::max(T.module, TRh.module), BLh.module));
        auto clampM = [&](float mm) { return std::clamp(mm, 0.65f * med, 1.35f * med) * rc; };
        const float mT = clampM(T.module), mR = clampM(TRh.module), mB = clampM(BLh.module);
        if (--timingBudget < 0) continue;
        float altA = 0, altB = 0;
        int dA = 0, dB = 0;
        for (float fo : {3.0f, 2.6f, 3.4f}) {
          int d1 = 0, d2 = 0;
          const float a1 = timingScore(img, {T.x + uB.x * fo * mT, T.y + uB.y * fo * mT},
                                       {TRh.x + uB.x * fo * mR, TRh.y + uB.y * fo * mR}, mT, mR, dim, &d1);
          const float a2 = timingScore(img, {T.x + uR.x * fo * mT, T.y + uR.y * fo * mT},
                                       {BLh.x + uR.x * fo * mB, BLh.y + uR.y * fo * mB}, mT, mB, dim, &d2);
          if (a1 > altA) { altA = a1; dA = d1; }
          if (a2 > altB) { altB = a2; dB = d2; }
          if (altA > 0.9f && altB > 0.9f) break;
        }
        const float alt = 0.5f * (altA + altB);
        if (qr::g_debug && i < 4 && j < 4 && k < 4)
          std::printf("  tri %d%d%d TL=%d dim=%.1f altA=%.2f altB=%.2f dA=%d dB=%d m=%.2f %.2f %.2f\n", i, j, k, idx[tl], dim, altA, altB, dA, dB, T.module, TRh.module, BLh.module);
        if (altA + altB < 1.5f || std::min(altA, altB) < 0.6f) continue;
        // both timing patterns agree; or (S6, glare streak / logo across one timing row: Foil clips) one
        // of them matches the geometric dimension, at half the score
        float agree = 1.0f;
        if (std::abs(dA - dB) > 2 + static_cast<int>(dim) / 20) {
          const int dimV = 17 + 4 * static_cast<int>(std::lround((dim - 17) / 4));
          if (std::min(std::abs(dA - dimV), std::abs(dB - dimV)) > 0 || std::min(altA, altB) < 0.75f) continue;
          agree = 0.5f;
        }
        const float geo = (1 - std::fabs(cosA)) * (std::min(a, b) / std::max(a, b)) * (mmin / mmax) * alt * agree;
        const float support = static_cast<float>(std::min({hits[i].count, hits[j].count, hits[k].count}));
        if (nt < 64) tris[nt++] = {idx[tl], tr, bl, geo * std::min(1.0f, 0.3f + support / 8.0f), dim, m};
      }
    }
  }
  std::sort(tris, tris + nt, [](const Tri& x, const Tri& y) { return x.score > y.score; });
  *bestTriple = nt ? tris[0].score : -1.f;
  // each finder may appear in up to two triples (a spurious hit inside a code can form a
  // better-scoring wrong triple with real finders; the decoder rejects it cheaply)
  int usedCnt[kMaxHits] = {};
  bool used[kMaxHits] = {};
  float twoFinderCap = 1.0f;  // 2-finder candidates rank below every triple of this image
  int n = 0;
  for (int t = 0; t < nt && n < maxOut; ++t) {
    const Tri& T = tris[t];
    if (usedCnt[T.a] >= 2 || usedCnt[T.b] >= 2 || usedCnt[T.c] >= 2) continue;
    if (usedCnt[T.a] && usedCnt[T.b] && usedCnt[T.c]) continue;
    ++usedCnt[T.a]; ++usedCnt[T.b]; ++usedCnt[T.c];
    used[T.a] = used[T.b] = used[T.c] = true;
    Candidate& c = out[n++];
    const PointF tl{hits[T.a].x, hits[T.a].y}, tr{hits[T.b].x, hits[T.b].y}, bl{hits[T.c].x, hits[T.c].y};
    quadFromFinders(tl, tr, bl, T.dim, s, &c.quad);
    c.kind = CandidateKind::Matrix2D;
    c.score = std::min(1.0f, 0.4f + 0.6f * T.score);
    twoFinderCap = std::min(twoFinderCap, c.score - 0.01f);
    c.angleRad = std::atan2(tr.y - tl.y, tr.x - tl.x);
    c.moduleEstimatePx = T.module * s;
  }

  // 2 finders + inferred third
  for (int i = 0; i < nh && n < maxOut; ++i) {
    if (used[i] || i >= nWhole) continue;
    for (int j = i + 1; j < nh && n < maxOut; ++j) {
      if (used[j]) continue;
      const float minAlt = j >= nNominal ? qr::kOddPairTiming : 0.75f;
      const FinderHit& A = hits[i];
      const FinderHit& B = hits[j];
      if (std::max(A.module, B.module) > 1.5f * std::min(A.module, B.module)) continue;
      if (A.count < 3 || B.count < 3) continue;
      if (n >= maxOut) break;
      const float d = dist(A, B);
      const float mRaw = (A.module + B.module) * 0.5f;
      const float m = mRaw * qr::rotationRunCorrection(B.x - A.x, B.y - A.y);  // side case; diagonal is 45 deg off
      const float mDiag = mRaw * qr::rotationRunCorrection(B.x - A.x + (B.y - A.y), B.y - A.y - (B.x - A.x));
      const PointF dAB{B.x - A.x, B.y - A.y};
      const PointF perp{-dAB.y, dAB.x};
      float bestScore = 0;
      Candidate best;
      // hypotheses: AB is a side (A=TL,B=TR / B=TL,A=TR / A=TL,B=BL / B=TL,A=BL) -> third on either side
      const float dimSide = d / m + 7;
      if (dimSide >= 21 && dimSide <= qr::kMax2FinderDim) {
        for (int sideSign = -1; sideSign <= 1; sideSign += 2) {
          const PointF third{A.x + sideSign * perp.x, A.y + sideSign * perp.y};
          const PointF third2{B.x + sideSign * perp.x, B.y + sideSign * perp.y};
          // timing row: 3 modules from the centres towards the inferred side
          const float rc = qr::rotationRunCorrection(dAB.x, dAB.y);
          const float ka = 3.0f * A.module * rc / d * sideSign, kb = 3.0f * B.module * rc / d * sideSign;
          const PointF ta{A.x + perp.x * ka, A.y + perp.y * ka}, tb{B.x + perp.x * kb, B.y + perp.y * kb};
          const float alt = timingScore(img, ta, tb, A.module * rc, B.module * rc, dimSide, nullptr, true);
          if (alt < minAlt) continue;
          for (int who = 0; who < 2; ++who) {
            // who=0: A is TL (third below A), who=1: B is TL (third below B)
            const PointF tl = who == 0 ? PointF{A.x, A.y} : PointF{B.x, B.y};
            const PointF other = who == 0 ? PointF{B.x, B.y} : PointF{A.x, A.y};
            const PointF thr = who == 0 ? third : third2;
            const float cross = (other.x - tl.x) * (thr.y - tl.y) - (other.y - tl.y) * (thr.x - tl.x);
            PointF trp = other, blp = thr;
            if (cross < 0) std::swap(trp, blp);
            Candidate c;
            quadFromFinders(tl, trp, blp, dimSide, s, &c.quad);
            bool inside = true;
            for (auto& p : c.quad.p)
              if (p.x < -m * s * 2 || p.y < -m * s * 2 || p.x > (img.w + 2 * m) * s || p.y > (img.h + 2 * m) * s) inside = false;
            if (!inside) continue;
            const float sc = kTwoFinderScore * alt;
            if (sc > bestScore) {
              bestScore = sc;
              best = c;
              best.moduleEstimatePx = m * s;
              best.angleRad = std::atan2(trp.y - tl.y, trp.x - tl.x);
            }
          }
        }
      }
      if (bestScore > 0 && n < maxOut) {
        best.kind = CandidateKind::Matrix2D;
        best.score = std::min(bestScore, twoFinderCap);
        out[n++] = best;
      }
      bestScore = 0;
      // AB is the diagonal (TR, BL): TL on either side of the midpoint
      const float dimDiag = d / (mDiag * 1.41421356f) + 7;
      if (dimDiag >= 21 && dimDiag <= qr::kMax2FinderDim) {
        const PointF mid{(A.x + B.x) * 0.5f, (A.y + B.y) * 0.5f};
        for (int sideSign = -1; sideSign <= 1; sideSign += 2) {
          const PointF tl{mid.x + sideSign * perp.x * 0.5f, mid.y + sideSign * perp.y * 0.5f};
          PointF trp{A.x, A.y}, blp{B.x, B.y};
          const float cross = (trp.x - tl.x) * (blp.y - tl.y) - (trp.y - tl.y) * (blp.x - tl.x);
          if (cross < 0) std::swap(trp, blp);
          // timing rows from TR and BL towards TL
          const float k = 3.0f / (dimDiag - 7);
          const PointF ta{trp.x + (blp.x - tl.x) * k, trp.y + (blp.y - tl.y) * k};
          const PointF tb{tl.x + (blp.x - tl.x) * k, tl.y + (blp.y - tl.y) * k};
          const float alt = timingScore(img, ta, tb, mDiag, mDiag, dimDiag, nullptr, true);
          if (alt < minAlt) continue;
          Candidate c;
          quadFromFinders(tl, trp, blp, dimDiag, s, &c.quad);
          const float sc = kTwoFinderScore * alt;
          if (sc > bestScore) {
            bestScore = sc;
            best = c;
            best.moduleEstimatePx = mDiag * s;
            best.angleRad = std::atan2(trp.y - tl.y, trp.x - tl.x);
          }
        }
      }
      if (bestScore > 0 && n < maxOut) {
        best.kind = CandidateKind::Matrix2D;
        best.score = std::min(bestScore, twoFinderCap);
        out[n++] = best;
      }
    }
  }
  return n;
}

int localizeQR(const ImageView& img, float scaleToFull, Candidate* out, int maxOut, uint8_t* scratch,
               size_t scratchBytes, int rowMode, bool thinInk) {
  if (!img.data || img.w < 21 || img.h < 21 || maxOut <= 0 || !scratch) return 0;
  const Layout L = layoutFor(img.w, img.h);
  uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratch) + 63) & ~uintptr_t(63));
  if (scratchBytes < L.total || static_cast<size_t>(base - scratch) + L.total - 64 > scratchBytes) return 0;

  constexpr int kMaxHits = 24;
  FinderHit hits[kMaxHits];
  // every row: row step 2 halves the scan cost but loses ~8 pts at 1.5-2 px modules
  const int rm = rowMode >= 0 ? rowMode : qr::g_rowMode;
  int nh = qr::findFindersImpl(img, base, L, hits, 16, (rm & 1) ? 2 : 1, (rm & 1) != 0);
  // multi-scale: level 1 = 2x2 box downsample, for large modules whose centre run swallows the
  // 15x15 threshold window. Hits are merged (scaled back to level-0 coordinates).
  // Early exit (agent K): a strong timing-verified triple at level 0 means the code's finders are
  // already measured there; level 1 (~25% of the cost) only adds large finders (module >= 3 px).
  // Single-code v1: skip it then. Weak / no triples: run level 1 and group again on all hits.
  if (!(qr::g_stageMask & 4) && !(qr::g_stageMask & 8) && img.w >= 84 && img.h >= 84) {
    float best = -1;
    float maxModule = 0;
    for (int i = 0; i < nh; ++i) maxModule = std::max(maxModule, hits[i].module);
    if (maxModule < 4.5f) {
      const int n0 = groupHits(img, scaleToFull, hits, nh, out, maxOut, &best);
      if (best >= kEarlyTriple) return n0;
    }
  }
  if (img.w >= 84 && img.h >= 84 && !(qr::g_stageMask & 2)) {
    const int hw = img.w / 2, hh = img.h / 2;
    uint8_t* half = base + L.half;
    const ImageView hv{half, hw, hh, hw};
    downsample2x(img, hv);  // (sum of 4 + 2) >> 2, SIMD
    const Layout L1 = layoutFor(hw, hh);  // fits inside level 0's integral image: L.bin survives
    FinderHit h1[12];
    const int n1 = qr::findFindersImpl(hv, base, L1, h1, 12, (rm & 2) ? 2 : 1, (rm & 2) != 0);
    for (int i = 0; i < n1; ++i) {
      FinderHit u = h1[i];
      u.x *= 2;
      u.y *= 2;
      u.module *= 2;
      if (u.module < 3.0f) continue;  // small finders are better measured at level 0
      bool dup = false;
      for (int k = 0; k < nh; ++k)
        if (std::hypot(hits[k].x - u.x, hits[k].y - u.y) < 1.5f * u.module) {
          dup = true;
          if (u.count * 2 > hits[k].count) { u.count *= 2; hits[k] = u; }
          break;
        }
      if (!dup && nh < kMaxHits) { u.count *= 2; hits[nh++] = u; }
    }
  }
  if (qr::g_debug)
    for (int i = 0; i < nh; ++i) std::printf("  hit %.1f,%.1f m=%.2f n=%d\n", hits[i].x, hits[i].y, hits[i].module, hits[i].count);
  if (qr::g_stageMask & 4) return 0;
  float best = -1;
  int n = groupHits(img, scaleToFull, hits, nh, out, maxOut, &best);
  if (thinInk && best < 0) {
    int nWhole = nh;
    const int nAll = qr::findOddFinders(img, base + L.bin, hits, nh, kMaxHits, &nWhole);
    if (nAll > nh) n = groupHits(img, scaleToFull, hits, nAll, out, maxOut, &best, nh, nWhole);
  }
  return n;
}

int localizeQRInRois(const ImageView& img, float scaleToFull, const Candidate* rois, int nRois, Candidate* out,
                     int maxOut, uint8_t* scratch, size_t scratchBytes, float padFrac, Arena* upsampleArena, int rowMode) {
  if (!img.data || !rois || nRois <= 0 || maxOut <= 0 || !scratch || scaleToFull <= 0) return 0;
  int n = 0;
  for (int r = 0; r < nRois && n < maxOut; ++r) {
    float x0 = 1e9f, y0 = 1e9f, x1 = -1e9f, y1 = -1e9f;
    for (const PointF& p : rois[r].quad.p) {
      x0 = std::min(x0, p.x / scaleToFull); x1 = std::max(x1, p.x / scaleToFull);
      y0 = std::min(y0, p.y / scaleToFull); y1 = std::max(y1, p.y / scaleToFull);
    }
    // pad (quiet zone + ML box error); at least 16 px so the 15x15 threshold window has context
    const float pad = std::max(16.0f, padFrac * std::max(x1 - x0, y1 - y0));
    const int ix0 = std::max(0, static_cast<int>(x0 - pad)), iy0 = std::max(0, static_cast<int>(y0 - pad));
    const int ix1 = std::min(img.w, static_cast<int>(x1 + pad) + 1), iy1 = std::min(img.h, static_cast<int>(y1 + pad) + 1);
    if (ix1 - ix0 < 21 || iy1 - iy0 < 21) continue;
    const ImageView sub{img.data + static_cast<ptrdiff_t>(iy0) * img.stride + ix0, ix1 - ix0, iy1 - iy0, img.stride};
    Candidate tmp[8];
    int k = 0;
    if (upsampleArena) {  // small modules: bicubic 2x of the ROI, finder at 2x (docs/04 §3)
      ArenaScope scope(*upsampleArena);
      const ImageView up = upsampleArena->allocImage(2 * sub.w, 2 * sub.h);
      if (!up.data || upsample2xBicubic(sub, up, *upsampleArena) != Status::Ok) continue;
      k = localizeQR(up, 0.5f * scaleToFull, tmp, std::min(8, maxOut), scratch, scratchBytes, rowMode);
    } else {
      k = localizeQR(sub, scaleToFull, tmp, std::min(8, maxOut), scratch, scratchBytes, rowMode);
    }
    for (int i = 0; i < k && n < maxOut; ++i) {
      Candidate c = tmp[i];
      float cx = 0, cy = 0;
      for (PointF& p : c.quad.p) {
        p.x += ix0 * scaleToFull;
        p.y += iy0 * scaleToFull;
        cx += p.x * 0.25f;
        cy += p.y * 0.25f;
      }
      bool dup = false;  // overlapping ROIs find the same code twice
      for (int j = 0; j < n && !dup; ++j) {
        float ox = 0, oy = 0;
        for (const PointF& p : out[j].quad.p) { ox += p.x * 0.25f; oy += p.y * 0.25f; }
        dup = std::hypot(ox - cx, oy - cy) < 4.0f * std::max(1.0f, c.moduleEstimatePx);
      }
      if (!dup) out[n++] = c;
    }
  }
  return n;
}

namespace qr {
void binarizeForTest(const ImageView& img, uint8_t* scratch, size_t scratchBytes, uint8_t* bin, int mode) {
  const Layout L = layoutFor(img.w, img.h);
  uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratch) + 63) & ~uintptr_t(63));
  if (static_cast<size_t>(base - scratch) + L.total - 64 > scratchBytes) return;
  uint8_t* b = base + L.bin;
  if (mode == 0) binarizeFastT<true>(img, base, L, b);
  else if (mode == 1) binarizeFastT<false>(img, base, L, b);
  else binarizeRef(img, base, L, b);
  std::memcpy(bin, b, static_cast<size_t>(img.w) * img.h);
}
}  // namespace qr

}  // namespace se
