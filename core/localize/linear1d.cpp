// Structure-tensor 1D localizer. See linear1d.h and docs/04-vision-pipeline.md §2b.
//
// Pipeline (all on the small image):
//  1. Sobel gx, gy; accumulate gx^2, gxgy, gy^2 per 8x8 cell (int32, exact).            [SIMD]
//  2. 16x16 blocks at stride 8 = 2x2 cells. Noise-subtract 12*sigma^2 from each diagonal term.
//     Block is "linear" if coherence > minCoherence and energy > max(minEnergy, K*24*sigma^2).
//  3. 8-connected components of linear blocks with consistent orientation (vs component mean).
//  4. Oriented rectangle per component (summed tensor orientation, projected block extents).
//     Collinear fragments (e.g. split by glare) are merged.
//  5. Refine: extend/shrink along the scan direction to the quiet zones (gradient profile with a
//     gap rule), then along the bar direction until the bar energy drops. Module estimate from the
//     edge count along the center line.
#include "localize/linear1d.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#endif

namespace se {
namespace {

constexpr int kMaxComps = 128;
constexpr int kMaxRefine = 12;
constexpr int kMaxRefineLarge = 16;
constexpr int kBandMinBlocks = 24;    // components smaller than this keep their rect
constexpr float kBandMaxFill = 0.4f;  // blocks / rect area below which a component is split
constexpr float kPi = 3.14159265358979f;

struct Comp {
  double sxx, sxy, syy;
  float cohSum;
  int count;
  int qStart, qEnd;  // range in the BFS queue holding the block indices
  // oriented rect (small-image coords)
  float theta;       // scan direction (gradient direction)
  float cx, cy;      // frame origin
  float ulo, uhi, vlo, vhi;
  float score;
  float moduleSmall;
  int nEdges;
  bool alive;
};

struct ScratchLayout {
  size_t cells, blocks, flags, labels, queue, comps, prof, total;
};

inline size_t alignUp64(size_t v) { return (v + 63) & ~size_t(63); }

ScratchLayout layoutFor(int w, int h) {
  ScratchLayout L{};
  const int cw = (w + 7) / 8, ch = (h + 7) / 8;
  const int nb = cw > 1 && ch > 1 ? (cw - 1) * (ch - 1) : 1;
  size_t off = 0;
  L.cells = off;  off = alignUp64(off + sizeof(int32_t) * 3 * size_t(cw) * ch);
  L.blocks = off; off = alignUp64(off + sizeof(float) * 4 * size_t(nb));   // cos2t, sin2t, coh, energy
  L.flags = off;  off = alignUp64(off + size_t(nb));
  L.labels = off; off = alignUp64(off + sizeof(int32_t) * size_t(nb));
  L.queue = off;  off = alignUp64(off + sizeof(int32_t) * size_t(nb));
  L.comps = off;  off = alignUp64(off + sizeof(Comp) * kMaxComps);
  L.prof = off;   off = alignUp64(off + sizeof(float) * size_t(4 * (w + h) + 64));
  L.total = off + 64;  // alignment slack
  return L;
}

inline float sampleBilinear(const ImageView& img, float x, float y) {
  if (x < 0) x = 0;
  if (y < 0) y = 0;
  if (x > img.w - 1.001f) x = img.w - 1.001f;
  if (y > img.h - 1.001f) y = img.h - 1.001f;
  const int x0 = int(x), y0 = int(y);
  const float fx = x - x0, fy = y - y0;
  const uint8_t* r0 = img.row(y0) + x0;
  const uint8_t* r1 = r0 + img.stride;
  const float a = r0[0] + fx * (r0[1] - r0[0]);
  const float b = r1[0] + fx * (r1[1] - r1[0]);
  return a + fy * (b - a);
}

inline bool inside(const ImageView& img, float x, float y) {
  return x >= 1 && y >= 1 && x <= img.w - 2 && y <= img.h - 2;
}

// Directional derivative magnitude of the image along (dx,dy) at (x,y).
inline float gradAlong(const ImageView& img, float x, float y, float dx, float dy) {
  return std::fabs(sampleBilinear(img, x + dx, y + dy) - sampleBilinear(img, x - dx, y - dy)) * 0.5f;
}

[[maybe_unused]] inline void accumPixelScalar(const uint8_t* r0, const uint8_t* r1, const uint8_t* r2, int x, int32_t* c) {
  const int gx = (r0[x + 1] - r0[x - 1]) + 2 * (r1[x + 1] - r1[x - 1]) + (r2[x + 1] - r2[x - 1]);
  const int gy = (r2[x - 1] + 2 * r2[x] + r2[x + 1]) - (r0[x - 1] + 2 * r0[x] + r0[x + 1]);
  c[0] += gx * gx;
  c[1] += gx * gy;
  c[2] += gy * gy;
}

}  // namespace

namespace detail {

int g_linearDebug = 0;
int g_linearAxis = 1;
int g_linearBand = 1;

void cellTensorsScalar(const ImageView& img, int32_t* cells) {
  const int cw = (img.w + 7) / 8, ch = (img.h + 7) / 8;
  std::memset(cells, 0, sizeof(int32_t) * 3 * size_t(cw) * ch);
  for (int y = 1; y < img.h - 1; ++y) {
    const uint8_t* r0 = img.row(y - 1);
    const uint8_t* r1 = img.row(y);
    const uint8_t* r2 = img.row(y + 1);
    int32_t* crow = cells + 3 * size_t(cw) * (y >> 3);
    // per 8-pixel cell with local sums (vectorizable; integer sums, so order does not matter)
    for (int cx = 0; cx < cw; ++cx) {
      const int xa = cx * 8 < 1 ? 1 : cx * 8;
      const int xb = cx * 8 + 8 < img.w - 1 ? cx * 8 + 8 : img.w - 1;
      int32_t sxx = 0, sxy = 0, syy = 0;
      for (int x = xa; x < xb; ++x) {
        const int gx = (r0[x + 1] - r0[x - 1]) + 2 * (r1[x + 1] - r1[x - 1]) + (r2[x + 1] - r2[x - 1]);
        const int gy = (r2[x - 1] + 2 * r2[x] + r2[x + 1]) - (r0[x - 1] + 2 * r0[x] + r0[x + 1]);
        sxx += gx * gx;
        sxy += gx * gy;
        syy += gy * gy;
      }
      crow[3 * cx] += sxx;
      crow[3 * cx + 1] += sxy;
      crow[3 * cx + 2] += syy;
    }
  }
}

__attribute__((noinline)) void cellTensors(const ImageView& img, int32_t* cells) {
#if defined(__wasm_simd128__)
  const int cw = (img.w + 7) / 8, ch = (img.h + 7) / 8;
  constexpr int kMaxCw = 320;
  if (cw > kMaxCw || img.w < 18) {
    cellTensorsScalar(img, cells);
    return;
  }
  std::memset(cells, 0, sizeof(int32_t) * 3 * size_t(cw) * ch);
  v128_t acc[3 * kMaxCw];
  // Interior cells: x0 >= 1 and x0 + 8 <= w - 1  <=> cx in [1, (w-9)/8]
  const int cxLast = (img.w - 9) / 8;
  for (int cy = 0; cy < ch; ++cy) {
    for (int i = 0; i < 3 * cw; ++i) acc[i] = wasm_i32x4_splat(0);
    int32_t* crow = cells + 3 * size_t(cw) * cy;
    const int yBeg = cy * 8 < 1 ? 1 : cy * 8;
    const int yEnd = (cy * 8 + 8 < img.h - 1) ? cy * 8 + 8 : img.h - 1;
    for (int y = yBeg; y < yEnd; ++y) {
      const uint8_t* r0 = img.row(y - 1);
      const uint8_t* r1 = img.row(y);
      const uint8_t* r2 = img.row(y + 1);
      // scalar edge cells
      for (int x = 1; x < 8 && x < img.w - 1; ++x) accumPixelScalar(r0, r1, r2, x, crow);
      for (int x = (cxLast + 1) * 8; x < img.w - 1; ++x) accumPixelScalar(r0, r1, r2, x, crow + 3 * (x >> 3));
      for (int cx = 1; cx <= cxLast; ++cx) {
        const int x = cx * 8;
        const v128_t a0 = wasm_u16x8_load8x8(r0 + x - 1), a1 = wasm_u16x8_load8x8(r0 + x), a2 = wasm_u16x8_load8x8(r0 + x + 1);
        const v128_t b0 = wasm_u16x8_load8x8(r1 + x - 1), b2 = wasm_u16x8_load8x8(r1 + x + 1);
        const v128_t c0 = wasm_u16x8_load8x8(r2 + x - 1), c1 = wasm_u16x8_load8x8(r2 + x), c2 = wasm_u16x8_load8x8(r2 + x + 1);
        const v128_t gx = wasm_i16x8_add(wasm_i16x8_add(wasm_i16x8_sub(a2, a0), wasm_i16x8_sub(c2, c0)),
                                         wasm_i16x8_shl(wasm_i16x8_sub(b2, b0), 1));
        const v128_t gy = wasm_i16x8_sub(wasm_i16x8_add(wasm_i16x8_add(c0, c2), wasm_i16x8_shl(c1, 1)),
                                         wasm_i16x8_add(wasm_i16x8_add(a0, a2), wasm_i16x8_shl(a1, 1)));
        v128_t* A = acc + 3 * cx;
        A[0] = wasm_i32x4_add(A[0], wasm_i32x4_dot_i16x8(gx, gx));
        A[1] = wasm_i32x4_add(A[1], wasm_i32x4_dot_i16x8(gx, gy));
        A[2] = wasm_i32x4_add(A[2], wasm_i32x4_dot_i16x8(gy, gy));
      }
    }
    for (int cx = 1; cx <= cxLast; ++cx)
      for (int k = 0; k < 3; ++k) {
        const v128_t v = acc[3 * cx + k];
        crow[3 * cx + k] += wasm_i32x4_extract_lane(v, 0) + wasm_i32x4_extract_lane(v, 1) +
                            wasm_i32x4_extract_lane(v, 2) + wasm_i32x4_extract_lane(v, 3);
      }
  }
#else
  cellTensorsScalar(img, cells);
#endif
}

}  // namespace detail

size_t localizeLinearScratchBytes(int w, int h) { return layoutFor(w, h).total; }

namespace {

// Gradient-along-d profile over [t0, t1] (integer steps) averaged over the given v offsets.
__attribute__((noinline)) void gradProfile(const ImageView& img, float ox, float oy, float dx, float dy, const float* vs, int nv, int t0,
                 int t1, float* out) {
  const float bx = -dy, by = dx;
  for (int t = t0; t <= t1; ++t) {
    float s = 0;
    int n = 0;
    for (int i = 0; i < nv; ++i) {
      const float x = ox + dx * t + bx * vs[i], y = oy + dy * t + by * vs[i];
      if (!inside(img, x, y)) continue;
      s += gradAlong(img, x, y, dx, dy);
      ++n;
    }
    out[t - t0] = n ? s / n : 0.f;
  }
}

// Refines the scan angle by cross-correlating signed derivative profiles of two parallel lines.
__attribute__((noinline)) void refineAngle(const ImageView& img, Comp& c, float* buf, int cap) {
  const float hgt = c.vhi - c.vlo;
  if (hgt < 6) return;
  const float dx = std::cos(c.theta), dy = std::sin(c.theta);
  const float bx = -dy, by = dx;
  const float vmid = 0.5f * (c.vlo + c.vhi);
  const float dv = 0.6f * hgt;
  const int t0 = int(c.ulo), t1 = int(c.uhi);
  const int n = t1 - t0 + 1;
  const int S = int(std::ceil(dv * 0.18f)) + 1;  // +-10 degrees
  if (n < 16 || 2 * n > cap) return;
  float* fa = buf;
  float* fb = buf + n;
  for (int k = 0; k < 2; ++k) {
    const float v = vmid + (k ? 0.5f : -0.5f) * dv;
    float* f = k ? fb : fa;
    for (int t = 0; t < n; ++t) {
      const float x = dx * (t0 + t) + bx * v, y = dy * (t0 + t) + by * v;
      f[t] = inside(img, x, y) ? sampleBilinear(img, x + dx, y + dy) - sampleBilinear(img, x - dx, y - dy) : 0.f;
    }
  }
  float best = -1e30f, cm = 0, cp = 0;
  int bs = 0;
  float prev = 0, cur = 0;
  for (int sh = -S; sh <= S; ++sh) {
    double acc = 0;
    for (int t = 0; t < n; ++t) {
      const int u = t + sh;
      if (u < 0 || u >= n) continue;
      acc += double(fa[t]) * fb[u];
    }
    const float a = float(acc);
    if (a > best) {
      best = a;
      bs = sh;
      cm = prev;
      cp = 0;
      cur = a;
    } else if (sh == bs + 1) {
      cp = a;
    }
    prev = a;
  }
  if (best <= 0 || bs == -S || bs == S) return;
  const float den = cm - 2 * cur + cp;
  const float off = den < 0 ? 0.5f * (cm - cp) / den : 0.f;
  const float shift = bs + std::fmax(-0.5f, std::fmin(0.5f, off));
  // re-express the rect (center + half sizes) in the rotated frame
  const float um = 0.5f * (c.ulo + c.uhi), hu = 0.5f * (c.uhi - c.ulo);
  const float hv = 0.5f * hgt;
  const float px = dx * um + bx * vmid, py = dy * um + by * vmid;
  c.theta -= std::atan2(shift, dv);
  const float ndx = std::cos(c.theta), ndy = std::sin(c.theta);
  const float nu = px * ndx + py * ndy, nv = -px * ndy + py * ndx;
  c.ulo = nu - hu, c.uhi = nu + hu, c.vlo = nv - hv, c.vhi = nv + hv;
}

__attribute__((noinline)) void refineComp(const ImageView& img, float noiseSigma, const LinearLocalizerParams& P, Comp& c, float* prof,
                int profCap) {
  const float dx = std::cos(c.theta), dy = std::sin(c.theta);
  const float bx = -dy, by = dx;
  const float len = c.uhi - c.ulo;
  const float hgt = c.vhi - c.vlo;
  const float vmid = 0.5f * (c.vlo + c.vhi);
  // ---- along the scan direction ----
  {
    const float ext = std::fmax(16.f, P.maxExtendFrac * len);
    int t0 = int(std::floor(c.ulo - ext)), t1 = int(std::ceil(c.uhi + ext));
    if (t1 - t0 + 1 > profCap) {
      const int mid = (t0 + t1) / 2;
      t0 = mid - profCap / 2 + 1;
      t1 = t0 + profCap - 2;
    }
    const float vs[3] = {vmid - 0.25f * hgt, vmid, vmid + 0.25f * hgt};
    const float ox = c.cx, oy = c.cy;
    gradProfile(img, ox, oy, dx, dy, vs, 3, t0, t1, prof);
    const int n = t1 - t0 + 1;
    const int cl = int(c.ulo) - t0, cr = int(c.uhi) - t0;
    double mean = 0;
    int nm = 0;
    for (int i = cl > 0 ? cl : 0; i <= cr && i < n; ++i) mean += prof[i], ++nm;
    mean = nm ? mean / nm : 0;
    // the profile is a half-difference averaged over 3 lines: its noise is ~0.4 sigma
    const float thr = std::fmax(1.2f * noiseSigma, std::fmax(2.0f, 0.25f * float(mean)));
    int nEdges = 0;
    for (int i = (cl > 1 ? cl : 1); i <= cr && i < n - 1; ++i)
      if (prof[i] > thr && prof[i] >= prof[i - 1] && prof[i] > prof[i + 1]) ++nEdges;
    const float spacing = nEdges > 0 ? float(cr - cl) / nEdges : 4.f;
    const float gapLen = std::fmax(4.f, 3.5f * spacing);
    // right end
    int last = -1;
    for (int i = cr - 12 > (cl + cr) / 2 ? cr - 12 : (cl + cr) / 2; i < n; ++i) {
      if (prof[i] > thr) last = i;
      else if (last >= 0 && i - last > gapLen) break;
      else if (last < 0 && i > cr + gapLen) break;
    }
    const float newHi = last >= 0 ? float(last + t0) + 1.f : c.uhi;
    int first = -1;
    for (int i = cl + 12 < (cl + cr) / 2 ? cl + 12 : (cl + cr) / 2; i >= 0; --i) {
      if (prof[i] > thr) first = i;
      else if (first >= 0 && first - i > gapLen) break;
      else if (first < 0 && i < cl - gapLen) break;
    }
    const float newLo = first >= 0 ? float(first + t0) - 1.f : c.ulo;
    if (newHi - newLo > 4) {
      c.uhi = newHi;
      c.ulo = newLo;
    }
    // module estimate: edges over the refined span (Code 128: 6 elements per 11 modules)
    int ne = 0;
    for (int i = int(c.ulo) - t0 + 1; i < int(c.uhi) - t0 && i < n - 1; ++i)
      if (i > 0 && prof[i] > thr && prof[i] >= prof[i - 1] && prof[i] > prof[i + 1]) ++ne;
    c.moduleSmall = ne >= 6 ? (c.uhi - c.ulo) / (ne * 11.f / 6.f) : 0.f;
    c.nEdges = ne;
  }
  // ---- along the bar direction ----
  {
    const int ns = 16;
    const float vext = std::fmax(12.f, 0.5f * hgt);
    int v0 = int(std::floor(c.vlo - vext)), v1 = int(std::ceil(c.vhi + vext));
    if (v1 - v0 + 1 > profCap) return;
    const float span = c.uhi - c.ulo;
    for (int v = v0; v <= v1; ++v) {
      float s = 0;
      int k = 0;
      for (int i = 0; i < ns; ++i) {
        const float u = c.ulo + span * (i + 0.5f) / ns;
        const float x = c.cx + dx * u + bx * v, y = c.cy + dy * u + by * v;
        if (!inside(img, x, y)) continue;
        // alternate the sampling phase by half a pixel so sparse samples do not alias with the bars
        const float ph = (i & 1) ? 0.5f : 0.f;
        s += gradAlong(img, x + dx * ph, y + dy * ph, dx, dy);
        ++k;
      }
      prof[v - v0] = k ? s / k : 0.f;
    }
    const int n = v1 - v0 + 1;
    const int cl = int(c.vlo) - v0, cr = int(c.vhi) - v0;
    float ref = 0;
    for (int i = cl > 0 ? cl : 0; i <= cr && i < n; ++i) ref = prof[i] > ref ? prof[i] : ref;
    const float thr = 0.35f * ref;
    const int mid = (cl + cr) / 2;
    int hi = mid, lo = mid;
    for (int i = mid; i < n; ++i) {
      if (prof[i] >= thr) hi = i;
      else if (i - hi > 2) break;
    }
    for (int i = mid; i >= 0; --i) {
      if (prof[i] >= thr) lo = i;
      else if (lo - i > 2) break;
    }
    if (hi > lo) {
      c.vlo = float(lo + v0) - 0.5f;
      c.vhi = float(hi + v0) + 0.5f;
    }
  }
}

// Sheared codes (steep perspective): the bars are not perpendicular to the code axis, so a scanline
// along the gradient direction drifts off the (short) bars. Measures the bar-extent centre in 4
// segments along the scan direction, fits a line through them and, when the code axis is tilted
// against the scan direction by > ~3 deg, turns the scan direction onto the axis (bars stay crossed:
// the decoder only needs to stay inside them). The rect is re-expressed around the same centre.
__attribute__((noinline)) bool refineAxis(const ImageView& img, Comp& c, float* prof, int profCap) {
  const float len = c.uhi - c.ulo, hgt = c.vhi - c.vlo;
  if (len < 4 * hgt || len < 48 || hgt < 4) return false;  // only long, short-barred codes drift off
  const float dx = std::cos(c.theta), dy = std::sin(c.theta);
  const float bx = -dy, by = dx;
  const float vext = std::fmax(8.f, 0.3f * hgt);
  const int v0 = int(std::floor(c.vlo - vext)), v1 = int(std::ceil(c.vhi + vext));
  const int n = v1 - v0 + 1;
  if (n > profCap || n < 8) return false;
  constexpr int kSeg = 4, ns = 8;
  float uc[kSeg], vc[kSeg], hh[kSeg];
  int nOk = 0;
  for (int s = 0; s < kSeg; ++s) {
    const float ua = c.ulo + len * (s + 0.1f) / kSeg, ub = c.ulo + len * (s + 0.9f) / kSeg;
    for (int v = v0; v <= v1; ++v) {
      float acc = 0;
      int k = 0;
      for (int i = 0; i < ns; ++i) {
        const float u = ua + (ub - ua) * (i + 0.5f) / ns;
        const float x = c.cx + dx * u + bx * v, y = c.cy + dy * u + by * v;
        if (!inside(img, x, y)) continue;
        const float ph = (i & 1) ? 0.5f : 0.f;
        acc += gradAlong(img, x + dx * ph, y + dy * ph, dx, dy);
        ++k;
      }
      prof[v - v0] = k ? acc / k : 0.f;
    }
    // strongest run (by integral) above 40% of the segment peak, inside the current rect
    const int ia = std::max(0, int(c.vlo - 0.25f * hgt) - v0), ib = std::min(n - 1, int(c.vhi + 0.25f * hgt) - v0);
    float ref = 0;
    for (int i = ia; i <= ib; ++i) ref = std::fmax(ref, prof[i]);
    if (ref <= 0) continue;
    const float thr = 0.4f * ref;
    int lo = -1, hi = -1;
    float bestSum = 0;
    for (int i = ia; i <= ib;) {
      if (prof[i] < thr) {
        ++i;
        continue;
      }
      int j = i, gap = 0;
      float sum = 0;
      int last = i;
      for (; j <= ib; ++j) {
        if (prof[j] >= thr) sum += prof[j], last = j, gap = 0;
        else if (++gap > 2) break;
      }
      if (sum > bestSum) bestSum = sum, lo = i, hi = last;
      i = j + 1;
    }
    if (lo < 0 || hi - lo < 2) continue;
    uc[nOk] = 0.5f * (ua + ub);
    vc[nOk] = 0.5f * float(lo + hi) + v0;
    hh[nOk] = 0.5f * float(hi - lo + 1);
    ++nOk;
  }
  if (nOk < 4) return false;  // all segments: a glare stripe / occlusion in one segment fakes a tilt
  float hmin = hh[0], hmax = hh[0];
  for (int i = 1; i < nOk; ++i) hmin = std::fmin(hmin, hh[i]), hmax = std::fmax(hmax, hh[i]);
  if (hmax > 2.5f * hmin) return false;  // bar extents must roughly agree (perspective changes them ~2x at most)
  float mu = 0, mv = 0;
  for (int i = 0; i < nOk; ++i) mu += uc[i], mv += vc[i];
  mu /= nOk, mv /= nOk;
  float suu = 0, suv = 0;
  for (int i = 0; i < nOk; ++i) suu += (uc[i] - mu) * (uc[i] - mu), suv += (uc[i] - mu) * (vc[i] - mv);
  if (suu <= 0) return false;
  const float b = suv / suu;
  float res = 0, hm = 0;
  for (int i = 0; i < nOk; ++i) {
    const float r = vc[i] - (mv + b * (uc[i] - mu));
    res = std::fmax(res, std::fabs(r));
    hm += hh[i];
  }
  hm /= nOk;
  if (detail::g_linearDebug)
    std::printf("lin axis nOk %d b %.3f res %.2f hm %.2f th %.1f\n", nOk, b, res, hm, c.theta * 57.3f);
  // straight axis (centres on a line within 0.4 bar half-heights), tilt 3..25 deg
  if (res > 0.4f * hm + 1.f || std::fabs(b) < 0.05f || std::fabs(b) > 0.47f) return false;
  // new frame (comp origin cx, cy = 0): same centre, on the fitted axis
  const float umid = 0.5f * (c.ulo + c.uhi), vmidA = mv + b * (umid - mu);
  const float px = dx * umid + bx * vmidA, py = dy * umid + by * vmidA;
  const float sq = std::sqrt(1.f + b * b);
  const float hu = 0.5f * len * sq;
  c.theta += std::atan(b);
  const float ndx = std::cos(c.theta), ndy = std::sin(c.theta);
  const float nu = px * ndx + py * ndy, nv = -px * ndy + py * ndx;
  // half height across the new axis: the bar half-extent (measured along the old bar normal)
  const float hv = hm / sq + 1.f;
  c.ulo = nu - hu, c.uhi = nu + hu, c.vlo = nv - hv, c.vhi = nv + hv;
  return true;
}

inline float angleDiff(float a, float b) {  // orientation difference modulo pi, in [0, pi/2]
  float d = std::fmod(std::fabs(a - b), kPi);
  return d > kPi / 2 ? kPi - d : d;
}

}  // namespace

static int localizeLinearImpl(const ImageView& small, float scaleToFull, float noiseSigma, Candidate* out, int maxOut,
                              uint8_t* scratchIn, size_t scratchBytes, const LinearLocalizerParams* params);

int localizeLinear(const ImageView& small, float scaleToFull, float noiseSigma, Candidate* out, int maxOut,
                   uint8_t* scratchIn, size_t scratchBytes, const LinearLocalizerParams* params) {
  if (!params || params->lowTierNoiseK <= 0 || noiseSigma <= 0)
    return localizeLinearImpl(small, scaleToFull, noiseSigma, out, maxOut, scratchIn, scratchBytes, params);
  // low-contrast tier: its extra candidates rank after the normal ones (they would otherwise crowd
  // out the true one in the top-N on normal frames)
  LinearLocalizerParams p1 = *params;
  p1.lowTierNoiseK = 0;
  const int n = localizeLinearImpl(small, scaleToFull, noiseSigma, out, maxOut, scratchIn, scratchBytes, &p1);
  if (n < 0 || n >= maxOut) return n;
  // append the extra low-tier candidates after the normal ones (lower rank)
  Candidate extra[16];
  const int m = localizeLinearImpl(small, scaleToFull, noiseSigma, extra, 16, scratchIn, scratchBytes, params);
  int k = n;
  for (int i = 0; i < m && k < maxOut; ++i) {
    float ex = 0, ey = 0;
    for (const PointF& q : extra[i].quad.p) ex += 0.25f * q.x, ey += 0.25f * q.y;
    bool dup = false;
    for (int j = 0; j < n && !dup; ++j) {
      float ox = 0, oy = 0;
      for (const PointF& q : out[j].quad.p) ox += 0.25f * q.x, oy += 0.25f * q.y;
      dup = std::hypot(ex - ox, ey - oy) < 8.f * scaleToFull;
    }
    if (!dup) out[k++] = extra[i];
  }
  return k;
}

static int localizeLinearImpl(const ImageView& small, float scaleToFull, float noiseSigma, Candidate* out, int maxOut,
                              uint8_t* scratchIn, size_t scratchBytes, const LinearLocalizerParams* params) {
  if (!small.data || small.w < 24 || small.h < 24 || !out || maxOut <= 0) return small.data ? 0 : -1;
  const LinearLocalizerParams P = params ? *params : LinearLocalizerParams{};
  const ScratchLayout L = layoutFor(small.w, small.h);
  if (!scratchIn || scratchBytes < L.total) return -1;
  uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratchIn) + 63) & ~uintptr_t(63));

  int32_t* cells = reinterpret_cast<int32_t*>(base + L.cells);
  float* blocks = reinterpret_cast<float*>(base + L.blocks);
  uint8_t* flags = base + L.flags;
  int32_t* labels = reinterpret_cast<int32_t*>(base + L.labels);
  int32_t* queue = reinterpret_cast<int32_t*>(base + L.queue);
  Comp* comps = reinterpret_cast<Comp*>(base + L.comps);
  float* prof = reinterpret_cast<float*>(base + L.prof);
  const int profCap = 4 * (small.w + small.h) + 64;

  detail::cellTensors(small, cells);

  const int cw = (small.w + 7) / 8, ch = (small.h + 7) / 8;
  const int bw = cw - 1, bh = ch - 1;
  const int nb = bw * bh;
  const float s2 = noiseSigma * noiseSigma;
  const float noiseDiag = 12.f * s2;
  // with a noise estimate the absolute floor drops to minEnergyNoisy (low-contrast codes on clean
  // frames); the noise-relative gate K * 24 sigma^2 still rejects noise
  const float floorE = noiseSigma > 0 && P.minEnergyNoisy > 0 ? std::fmin(P.minEnergy, P.minEnergyNoisy) : P.minEnergy;
  const float eThr = std::fmax(floorE, P.energyNoiseK * 24.f * s2);
  const float eThrLow = P.lowTierNoiseK > 0 && noiseSigma > 0 ? std::fmax(P.lowTierMinEnergy, P.lowTierNoiseK * 24.f * s2) : 1e30f;
  for (int by = 0; by < bh; ++by) {
    for (int bx = 0; bx < bw; ++bx) {
      const int32_t* c00 = cells + 3 * (by * cw + bx);
      const int32_t* c10 = c00 + 3;
      const int32_t* c01 = c00 + 3 * cw;
      const int32_t* c11 = c01 + 3;
      const float inv = 1.f / 256.f;
      float jxx = float(c00[0] + c10[0] + c01[0] + c11[0]) * inv - noiseDiag;
      const float jxy = float(c00[1] + c10[1] + c01[1] + c11[1]) * inv;
      float jyy = float(c00[2] + c10[2] + c01[2] + c11[2]) * inv - noiseDiag;
      if (jxx < 0) jxx = 0;
      if (jyy < 0) jyy = 0;
      const float e = jxx + jyy;
      const int bi = by * bw + bx;
      float* B = blocks + 4 * bi;
      labels[bi] = -1;
      flags[bi] = 0;
      if (e <= 1e-3f) {
        B[0] = B[1] = B[2] = B[3] = 0;
        continue;
      }
      const float dxx = jxx - jyy;
      const float coh = (dxx * dxx + 4 * jxy * jxy) / (e * e);
      const float r = std::sqrt(dxx * dxx + 4 * jxy * jxy) + 1e-9f;
      B[0] = dxx / r;      // cos(2 theta)
      B[1] = 2 * jxy / r;  // sin(2 theta)
      B[2] = coh;
      B[3] = e;
      // second, noise-relative tier for low-contrast codes: weaker energy, but bar-like coherence
      flags[bi] = ((coh > P.minCoherence && e > eThr) || (coh > P.lowTierCoherence && e > eThrLow)) ? 1 : 0;
    }
  }

  // ---- connected components with orientation consistency ----
  const float cosTol = std::cos(2.f * P.orientTolDeg * kPi / 180.f);
  int nComps = 0;
  int qTop = 0;
  for (int seed = 0; seed < nb && nComps < kMaxComps; ++seed) {
    if (!flags[seed] || labels[seed] >= 0) continue;
    Comp& c = comps[nComps];
    std::memset(&c, 0, sizeof(Comp));
    c.qStart = qTop;
    queue[qTop++] = seed;
    labels[seed] = nComps;
    double m2c = 0, m2s = 0;  // energy-weighted doubled-angle mean
    for (int qi = c.qStart; qi < qTop; ++qi) {
      const int bi = queue[qi];
      const float* B = blocks + 4 * bi;
      m2c += B[0] * B[3];
      m2s += B[1] * B[3];
      c.cohSum += B[2];
      ++c.count;
      const int bx = bi % bw, by = bi / bw;
      const double mn = std::sqrt(m2c * m2c + m2s * m2s) + 1e-12;
      const float mc = float(m2c / mn), ms = float(m2s / mn);
      for (int oy = -1; oy <= 1; ++oy)
        for (int ox = -1; ox <= 1; ++ox) {
          const int nx = bx + ox, ny = by + oy;
          if ((ox | oy) == 0 || nx < 0 || ny < 0 || nx >= bw || ny >= bh) continue;
          const int ni = ny * bw + nx;
          if (!flags[ni] || labels[ni] >= 0) continue;
          const float* N = blocks + 4 * ni;
          if (N[0] * mc + N[1] * ms < cosTol) continue;
          labels[ni] = nComps;
          queue[qTop++] = ni;
        }
    }
    c.qEnd = qTop;
    if (c.count < P.minBlocks) continue;  // slot reused; labels stay set so the blocks are not re-seeded
    // rect from the summed tensor of the component's blocks
    auto fitRect = [&]() {
      double sxx = 0, sxy = 0, syy = 0;
      for (int qi = c.qStart; qi < c.qEnd; ++qi) {
        const int bi = queue[qi];
        const int bx = bi % bw, by = bi / bw;
        const int32_t* c00 = cells + 3 * (by * cw + bx);
        const int32_t* c10 = c00 + 3;
        const int32_t* c01 = c00 + 3 * cw;
        const int32_t* c11 = c01 + 3;
        sxx += double(c00[0]) + c10[0] + c01[0] + c11[0];
        sxy += double(c00[1]) + c10[1] + c01[1] + c11[1];
        syy += double(c00[2]) + c10[2] + c01[2] + c11[2];
      }
      c.sxx = sxx, c.sxy = sxy, c.syy = syy;
      c.theta = 0.5f * float(std::atan2(2 * sxy, sxx - syy));
      const float dx = std::cos(c.theta), dy = std::sin(c.theta);
      c.cx = c.cy = 0;
      c.ulo = c.vlo = 1e30f;
      c.uhi = c.vhi = -1e30f;
      for (int qi = c.qStart; qi < c.qEnd; ++qi) {
        const int bi = queue[qi];
        const float px = (bi % bw) * 8 + 7.5f, py = (bi / bw) * 8 + 7.5f;
        const float u = px * dx + py * dy, v = -px * dy + py * dx;
        c.ulo = u < c.ulo ? u : c.ulo;
        c.uhi = u > c.uhi ? u : c.uhi;
        c.vlo = v < c.vlo ? v : c.vlo;
        c.vhi = v > c.vhi ? v : c.vhi;
      }
      c.ulo -= 6, c.uhi += 6, c.vlo -= 6, c.vhi += 6;
    };
    fitRect();
    // A sparse rect is a code joined to parallel edges beside its bars (rotated text, bag folds): the scan
    // lines would miss the code. Keep the densest band across the bars.
    if (detail::g_linearBand && c.count >= kBandMinBlocks &&
        float(c.count) * 64.f < kBandMaxFill * (c.uhi - c.ulo) * (c.vhi - c.vlo)) {
      constexpr int kBins = 128;
      const float dx = std::cos(c.theta), dy = std::sin(c.theta);
      const float bin = std::fmax(8.f, (c.vhi - c.vlo) / kBins);
      auto binOf = [&](int bi) {
        const float v = -((bi % bw) * 8 + 7.5f) * dy + ((bi / bw) * 8 + 7.5f) * dx;
        return std::clamp(int((v - c.vlo) / bin), 0, kBins - 1);
      };
      int hist[kBins] = {};
      for (int qi = c.qStart; qi < c.qEnd; ++qi) ++hist[binOf(queue[qi])];
      const int pk = int(std::max_element(hist, hist + kBins) - hist);
      int lo = pk, hi = pk;
      while (lo > 0 && 2 * hist[lo - 1] >= hist[pk]) --lo;
      while (hi < kBins - 1 && 2 * hist[hi + 1] >= hist[pk]) ++hi;
      int q = c.qStart;
      c.cohSum = 0;
      for (int qi = c.qStart; qi < c.qEnd; ++qi) {
        const int k = binOf(queue[qi]);
        if (k < lo || k > hi) continue;
        queue[q++] = queue[qi];
        c.cohSum += blocks[4 * size_t(queue[qi]) + 2];
      }
      c.qEnd = q, c.count = q - c.qStart;
      fitRect();
    }
    const float coh = c.cohSum / c.count;
    c.score = coh * (c.count >= 8 ? 1.f : 0.5f + c.count / 16.f);
    c.alive = true;
    if (detail::g_linearDebug)
      std::printf("lin comp %d n %d th %.1f u [%.0f %.0f] v [%.0f %.0f] coh %.2f score %.2f\n", nComps, c.count,
                  c.theta * 57.3f, c.ulo, c.uhi, c.vlo, c.vhi, coh, c.score);
    ++nComps;
  }

  // ---- merge collinear fragments (e.g. a code split by a glare blob) ----
  for (bool changed = true; changed;) {
    changed = false;
    for (int i = 0; i < nComps; ++i) {
      if (!comps[i].alive) continue;
      for (int j = 0; j < nComps; ++j) {
        if (i == j || !comps[j].alive) continue;
        Comp& a = comps[i];
        Comp& b = comps[j];
        if (angleDiff(a.theta, b.theta) > 8.f * kPi / 180.f) continue;
        const float dx = std::cos(a.theta), dy = std::sin(a.theta);
        // b's rect corners projected into a's frame
        const float bdx = std::cos(b.theta), bdy = std::sin(b.theta);
        float ulo = a.ulo, uhi = a.uhi, vlo = a.vlo, vhi = a.vhi;
        float bulo = 1e30f, buhi = -1e30f, bvlo = 1e30f, bvhi = -1e30f;
        for (int k = 0; k < 4; ++k) {
          const float uu = (k & 1) ? b.uhi : b.ulo, vv = (k & 2) ? b.vhi : b.vlo;
          const float px = bdx * uu - bdy * vv, py = bdy * uu + bdx * vv;
          const float u = px * dx + py * dy, v = -px * dy + py * dx;
          bulo = u < bulo ? u : bulo, buhi = u > buhi ? u : buhi;
          bvlo = v < bvlo ? v : bvlo, bvhi = v > bvhi ? v : bvhi;
        }
        const float ha = vhi - vlo, hb = bvhi - bvlo;
        const float vOverlap = std::fmin(vhi, bvhi) - std::fmax(vlo, bvlo);
        if (vOverlap < 0.5f * std::fmin(ha, hb)) continue;
        const float gap = std::fmax(bulo - uhi, ulo - buhi);
        const float maxLen = std::fmax(uhi - ulo, buhi - bulo);
        if (gap > 0.6f * maxLen) continue;
        a.ulo = std::fmin(ulo, bulo), a.uhi = std::fmax(uhi, buhi);
        a.vlo = std::fmin(vlo, bvlo), a.vhi = std::fmax(vhi, bvhi);
        a.score = std::fmax(a.score, b.score);
        a.count += b.count;
        b.alive = false;
        changed = true;
      }
    }
  }

  // ---- refine (best pre-scores first), then rank by score x edge evidence and emit ----
  int refined = 0;
  // 720p+ images (pipeline full-res fallback): ~4x the blocks of the 1/2 frame, so more step-edge / text comps
  // outrank a perspective code by coherence (Hard_angle clip: code comp 13th-15th). Not on <= 640x480 images:
  // there the extra fakes push real codes out of the top N (quick bench)
  const int maxRefine = small.w * small.h >= 1280 * 720 ? kMaxRefineLarge : kMaxRefine;
  for (; refined < maxRefine; ++refined) {
    int best = -1;
    for (int i = 0; i < nComps; ++i)
      if (comps[i].alive && (best < 0 || comps[i].score > comps[best].score)) best = i;
    if (best < 0) break;
    Comp& c = comps[best];
    c.alive = false;
    refineAngle(small, c, prof, profCap);
    refineComp(small, noiseSigma, P, c, prof, profCap);
    // ends found along the old bar normal stop where the sheared code drifts off it: redo them on the axis
    if (c.nEdges >= P.minEdges && detail::g_linearAxis && refineAxis(small, c, prof, profCap))
      refineComp(small, noiseSigma, P, c, prof, profCap);
    // a barcode has many alternating edges along the scan direction; single step edges
    // (label borders, shelf edges) and short texture do not
    const float len = c.uhi - c.ulo, hgt = c.vhi - c.vlo;
    if (detail::g_linearDebug)
      std::printf("lin refined %d th %.1f len %.0f hgt %.0f edges %d score %.2f c (%.0f,%.0f)\n", best, c.theta * 57.3f, len,
                  hgt, c.nEdges, c.score, (c.cx + std::cos(c.theta) * 0.5f * (c.ulo + c.uhi) - std::sin(c.theta) * 0.5f * (c.vlo + c.vhi)) * scaleToFull,
                  (c.cy + std::sin(c.theta) * 0.5f * (c.ulo + c.uhi) + std::cos(c.theta) * 0.5f * (c.vlo + c.vhi)) * scaleToFull);
    if (c.nEdges < P.minEdges || len < 8 || hgt < 3) {
      c.count = 0;
      continue;
    }
    c.score *= c.nEdges >= 24 ? 1.f : float(c.nEdges) / 24.f;
    c.count = -1;  // marks "refined and valid"
  }
  int nOut = 0;
  while (nOut < maxOut) {
    int best = -1;
    for (int i = 0; i < nComps; ++i)
      if (comps[i].count == -1 && (best < 0 || comps[i].score > comps[best].score)) best = i;
    if (best < 0) break;
    Comp& c = comps[best];
    c.count = 0;
    const float dx = std::cos(c.theta), dy = std::sin(c.theta);
    Candidate& o = out[nOut++];
    o = Candidate{};
    const float us[4] = {c.ulo, c.uhi, c.uhi, c.ulo};
    const float vs[4] = {c.vlo, c.vlo, c.vhi, c.vhi};
    for (int k = 0; k < 4; ++k) {
      const float px = dx * us[k] - dy * vs[k], py = dy * us[k] + dx * vs[k];
      o.quad.p[k].x = (px + 0.5f) * scaleToFull - 0.5f;
      o.quad.p[k].y = (py + 0.5f) * scaleToFull - 0.5f;
    }
    o.kind = CandidateKind::Linear1D;
    o.score = c.score > 1 ? 1 : c.score;
    o.angleRad = c.theta;
    o.moduleEstimatePx = c.moduleSmall * scaleToFull;
  }
  return nOut;
}

}  // namespace se
