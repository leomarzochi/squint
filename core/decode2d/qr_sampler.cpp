#include "decode2d/qr_sampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "decode2d/qr_tables.h"
#include <cstdio>
namespace se { namespace qr { extern int g_debug; } }

namespace se {

using qr::Homography;

namespace {

inline size_t alignUp(size_t v) { return (v + 63) & ~size_t(63); }

inline float bilinear(const ImageView& img, float x, float y) { return qr::sampleBilinear(img, x, y); }

inline bool inFrame(const ImageView& img, double x, double y) { return x >= 0 && y >= 0 && x < img.w && y < img.h; }

// Normalised cross-correlation search for an alignment pattern around module coords (cu, cv).
bool searchAlign(const ImageView& img, const Homography& H, float cu, float cv, float range, float* fu, float* fv,
                 float* nccOut) {
  constexpr float kStep = 0.25f;
  constexpr int kTap = 4;  // taps one module apart = 4 patch steps
  const int rIdx = static_cast<int>(range / kStep + 0.5f);
  const int half = rIdx + 2 * kTap + 1;
  const int N = 2 * half + 1;
  if (N > 61) return false;
  float patch[61 * 61];
  for (int j = 0; j < N; ++j)
    for (int i = 0; i < N; ++i) {
      double x, y;
      H.map(cu + (i - half) * kStep, cv + (j - half) * kStep, &x, &y);
      if (!inFrame(img, x, y)) return false;
      patch[j * N + i] = bilinear(img, static_cast<float>(x), static_cast<float>(y));
    }
  float T[25];
  float tn = 0;
  for (int b = -2; b <= 2; ++b)
    for (int a = -2; a <= 2; ++a) {
      const int ring = std::max(std::abs(a), std::abs(b));
      const float t = (ring == 1 ? 1.0f : -1.0f) + 0.36f;
      T[(b + 2) * 5 + (a + 2)] = t;
      tn += t * t;
    }
  tn = std::sqrt(tn);
  const int R = 2 * rIdx + 1;
  float score[41 * 41];
  if (R > 41) return false;
  float best = -2, bestNcc = 0;
  int bi = 0, bj = 0;
  for (int dj = -rIdx; dj <= rIdx; ++dj)
    for (int di = -rIdx; di <= rIdx; ++di) {
      float v[25], mean = 0;
      for (int b = -2; b <= 2; ++b)
        for (int a = -2; a <= 2; ++a) {
          const float s = patch[(half + dj + b * kTap) * N + (half + di + a * kTap)];
          v[(b + 2) * 5 + (a + 2)] = s;
          mean += s;
        }
      mean /= 25;
      float dot = 0, vn = 0;
      for (int k = 0; k < 25; ++k) {
        const float d = v[k] - mean;
        dot += d * T[k];
        vn += d * d;
      }
      const float c = vn > 1e-3f ? dot / (tn * std::sqrt(vn)) : 0;
      const float dist = std::hypot(di * kStep, dj * kStep);
      const float s = c - 0.04f * dist;
      const int idx = (dj + rIdx) * R + (di + rIdx);
      score[idx] = s;
      if (s > best) { best = s; bi = di; bj = dj; bestNcc = c; }
    }
  const float c = bestNcc;
  if (c < 0.45f) return false;
  // sub-step parabolic refinement
  auto at = [&](int di, int dj) { return score[(dj + rIdx) * R + (di + rIdx)]; };
  float ou = 0, ov = 0;
  if (bi > -rIdx && bi < rIdx) {
    const float l = at(bi - 1, bj), m = at(bi, bj), r = at(bi + 1, bj);
    const float den = l - 2 * m + r;
    if (den < 0) ou = std::clamp(0.5f * (l - r) / den, -0.5f, 0.5f);
  }
  if (bj > -rIdx && bj < rIdx) {
    const float l = at(bi, bj - 1), m = at(bi, bj), r = at(bi, bj + 1);
    const float den = l - 2 * m + r;
    if (den < 0) ov = std::clamp(0.5f * (l - r) / den, -0.5f, 0.5f);
  }
  *fu = cu + (bi + ou) * kStep;
  *fv = cv + (bj + ov) * kStep;
  *nccOut = c;
  return true;
}

// Timing-pattern offsets along row 6 (horizontal=true, offsets per column) or column 6.
// off[c] receives the correction (modules) to add to the module-centre coordinate c + 0.5.
bool timingOffsets(const ImageView& img, const Homography& H, int dim, bool horizontal, float* off, float* quality) {
  constexpr int kSub = 8;
  const float step = 1.0f / kSub;
  const int n = (dim - 12) * kSub + 1;
  if (n < 9 * kSub || n > 166 * kSub + 1) return false;
  float p[166 * kSub + 1];
  float mavg[166 * kSub + 1];
  for (int i = 0; i < n; ++i) {
    const float t = 6.0f + i * step;
    float acc = 0;
    for (int k = -1; k <= 1; ++k) {
      double x, y;
      const float o = 6.5f + 0.2f * k;
      if (horizontal) H.map(t, o, &x, &y);
      else H.map(o, t, &x, &y);
      if (!inFrame(img, x, y)) return false;
      acc += bilinear(img, static_cast<float>(x), static_cast<float>(y));
    }
    p[i] = acc / 3;
  }
  // running mean over +-1 module
  {
    float s = 0;
    int cnt = 0;
    int lo = 0, hi = -1;
    for (int i = 0; i < n; ++i) {
      while (hi < std::min(n - 1, i + kSub)) { s += p[++hi]; ++cnt; }
      while (lo < i - kSub) { s -= p[lo++]; --cnt; }
      mavg[i] = s / cnt;
    }
  }
  // expected edges at integer t = 7 .. dim-7
  const int ne = dim - 13;
  float edge[166];
  bool have[166];
  int found = 0;
  for (int k = 0; k < ne; ++k) { have[k] = false; edge[k] = 0; }
  for (int i = 0; i + 1 < n; ++i) {
    const float a = p[i] - mavg[i], b = p[i + 1] - mavg[i + 1];
    if ((a < 0) == (b < 0) || a == b) continue;
    const float t = 6.0f + (i + a / (a - b)) * step;
    const int k = static_cast<int>(std::lround(t));
    if (k < 7 || k > dim - 7) continue;
    const float o = t - k;
    if (std::fabs(o) > 0.45f) continue;
    const int idx = k - 7;
    if (!have[idx] || std::fabs(o) < std::fabs(edge[idx])) {
      if (!have[idx]) ++found;
      have[idx] = true;
      edge[idx] = o;
    }
  }
  *quality = static_cast<float>(found) / ne;
  if (found < 0.6f * ne) return false;
  // fill gaps by linear interpolation
  int prev = -1;
  for (int k = 0; k < ne; ++k) {
    if (!have[k]) continue;
    if (prev < 0) for (int q = 0; q < k; ++q) edge[q] = edge[k];
    else for (int q = prev + 1; q < k; ++q) edge[q] = edge[prev] + (edge[k] - edge[prev]) * (q - prev) / (k - prev);
    prev = k;
  }
  for (int q = prev + 1; q < ne; ++q) edge[q] = edge[prev];
  // 3-tap median
  float med[166];
  for (int k = 0; k < ne; ++k) {
    const float a = edge[std::max(0, k - 1)], b = edge[k], c = edge[std::min(ne - 1, k + 1)];
    med[k] = std::max(std::min(a, b), std::min(std::max(a, b), c));
  }
  // per module centre: edges at k (left) and k+1 (right) of module column k
  for (int c = 0; c < dim; ++c) {
    float o;
    if (c >= 7 && c <= dim - 8) {
      o = 0.5f * (med[c - 7] + med[c + 1 - 7]);
    } else if (c < 7) {
      const float w = std::clamp((c + 0.5f - 3.5f) / 3.5f, 0.0f, 1.0f);
      o = med[0] * w;
    } else {
      const float w = std::clamp((dim - 3.5f - (c + 0.5f)) / 3.5f, 0.0f, 1.0f);
      o = med[ne - 1] * w;
    }
    off[c] = o;
  }
  return true;
}

}  // namespace

int estimateQrVersion(const QrFinderTriple& f, float* dimOut) {
  const float a = std::hypot(f.tr.x - f.tl.x, f.tr.y - f.tl.y);
  const float b = std::hypot(f.bl.x - f.tl.x, f.bl.y - f.tl.y);
  const float dim = (a + b) * 0.5f / std::max(f.module, 0.1f) + 7;
  if (dimOut) *dimOut = dim;
  const int v = static_cast<int>(std::lround((dim - 17) / 4));
  return std::clamp(v, 1, qr::kMaxVersion);
}

size_t qrSampleScratchBytes(int version) {
  const size_t n = static_cast<size_t>(qr::dimForVersion(version)) * qr::dimForVersion(version);
  return 2 * alignUp(n * sizeof(float)) + alignUp(n) + alignUp(n) + 64;
}

bool sampleQrGrid(const ImageView& frame, const QrFinderTriple& f, int version, const QrSampleParams& p,
                  uint8_t* scratch, size_t scratchBytes, QrGrid* out) {
  if (version < 1 || version > qr::kMaxVersion || !frame.data) return false;
  const int dim = qr::dimForVersion(version);
  const size_t n = static_cast<size_t>(dim) * dim;
  uint8_t* base = reinterpret_cast<uint8_t*>((reinterpret_cast<uintptr_t>(scratch) + 63) & ~uintptr_t(63));
  const size_t need = 2 * alignUp(n * sizeof(float)) + alignUp(n) + alignUp(n);
  if (static_cast<size_t>(base - scratch) + need > scratchBytes) return false;
  float* val = reinterpret_cast<float*>(base);
  int8_t* soft = reinterpret_cast<int8_t*>(base + alignUp(n * sizeof(float)));
  uint8_t* erased = base + alignUp(n * sizeof(float)) + alignUp(n);
  float* tmpv = reinterpret_cast<float*>(base + alignUp(n * sizeof(float)) + 2 * alignUp(n));

  // --- initial (affine) homography from the 3 finder centres
  const float d = static_cast<float>(dim);
  PointF src[4] = {{3.5f, 3.5f}, {d - 3.5f, 3.5f}, {d - 3.5f, d - 3.5f}, {3.5f, d - 3.5f}};
  PointF dst[4] = {f.tl, f.tr, {f.tr.x + f.bl.x - f.tl.x, f.tr.y + f.bl.y - f.tl.y}, f.bl};
  if (f.mTL > 0 && f.mTR > 0 && f.mBL > 0) {
    // perspective guess: 1D projective spacing along both finder axes gives two vanishing
    // points; BR = (TR -> V2) x (BL -> V1). r = sqrt(m_end / m_start).
    const double r1 = std::sqrt(f.mTR / f.mTL), r2 = std::sqrt(f.mBL / f.mTL);
    if (std::fabs(r1 - 1) > 0.07 || std::fabs(r2 - 1) > 0.07) {
      auto crossP = [](const double a[3], const double b[3], double o[3]) {
        o[0] = a[1] * b[2] - a[2] * b[1];
        o[1] = a[2] * b[0] - a[0] * b[2];
        o[2] = a[0] * b[1] - a[1] * b[0];
      };
      const double TR[3] = {f.tr.x, f.tr.y, 1}, BL[3] = {f.bl.x, f.bl.y, 1};
      const double V1[3] = {f.tr.x - r1 * f.tl.x, f.tr.y - r1 * f.tl.y, 1 - r1};
      const double V2[3] = {f.bl.x - r2 * f.tl.x, f.bl.y - r2 * f.tl.y, 1 - r2};
      double l1[3], l2[3], br[3];
      crossP(TR, V2, l1);
      crossP(BL, V1, l2);
      crossP(l1, l2, br);
      if (std::fabs(br[2]) > 1e-9) {
        const PointF g{static_cast<float>(br[0] / br[2]), static_cast<float>(br[1] / br[2])};
        const float dx = g.x - dst[2].x, dy = g.y - dst[2].y;
        const float side = std::hypot(f.tr.x - f.tl.x, f.tr.y - f.tl.y);
        if (std::hypot(dx, dy) < 0.6f * side) dst[2] = g;
      }
    }
  }
  if (p.brShiftU != 0 || p.brShiftV != 0) {
    const float k = 1.0f / (d - 7);
    dst[2].x += (p.brShiftU * (f.tr.x - f.tl.x) + p.brShiftV * (f.bl.x - f.tl.x)) * k;
    dst[2].y += (p.brShiftU * (f.tr.y - f.tl.y) + p.brShiftV * (f.bl.y - f.tl.y)) * k;
  }
  Homography H;
  if (!qr::homographyFrom4(src, dst, &H)) return false;

  constexpr int kMaxCtl = 3 + 49;
  double cu[kMaxCtl], cv[kMaxCtl], cx[kMaxCtl], cy[kMaxCtl], cw[kMaxCtl];
  int nc = 0;
  auto addCtl = [&](double u, double v, double x, double y, double w) {
    if (nc < kMaxCtl) { cu[nc] = u; cv[nc] = v; cx[nc] = x; cy[nc] = y; cw[nc] = w; ++nc; }
  };
  addCtl(3.5, 3.5, f.tl.x, f.tl.y, 4);
  addCtl(d - 3.5, 3.5, f.tr.x, f.tr.y, 4);
  addCtl(3.5, d - 3.5, f.bl.x, f.bl.y, 4);

  // --- alignment patterns
  const uint8_t* ac;
  const int na = qr::numAlignCenters(version, &ac);
  int alignFound = 0;
  if (na > 0) {
    const float a = ac[na - 1] + 0.5f;
    float fu, fv, c;
    const float range = p.effort >= 1 ? 4.5f : std::min(2.5f + version * 0.15f, 4.5f);
    if (searchAlign(frame, H, a, a, range, &fu, &fv, &c)) {
      double x, y;
      H.map(fu, fv, &x, &y);
      addCtl(a, a, x, y, 4 * c);
      ++alignFound;
      dst[2] = {static_cast<float>(x), static_cast<float>(y)};
      src[2] = {a, a};
      Homography H2;
      if (qr::homographyFrom4(src, dst, &H2)) H = H2;

    }
    if (version >= 7) {
      // remaining alignment patterns, nearest to the anchors first (two passes)
      bool done[49] = {};
      done[(na - 1) * na + (na - 1)] = alignFound > 0;
      for (int pass = 0; pass < 2; ++pass) {
        for (int j = 0; j < na; ++j)
          for (int i = 0; i < na; ++i) {
            if ((i == 0 && j == 0) || (i == 0 && j == na - 1) || (i == na - 1 && j == 0)) continue;
            if (done[j * na + i]) continue;
            const float au = ac[i] + 0.5f, av = ac[j] + 0.5f;
            float fu, fv, c;
            if (searchAlign(frame, H, au, av, pass == 0 ? 1.5f : 2.5f, &fu, &fv, &c)) {
              double x, y;
              H.map(fu, fv, &x, &y);
              addCtl(au, av, x, y, c);
              done[j * na + i] = true;
              ++alignFound;
            }
          }
        if (nc >= 5) {
          Homography Hl;
          if (qr::fitHomography(cu, cv, cx, cy, cw, nc, &Hl)) H = Hl;
        }
      }
    }
  }

  // --- timing-pattern corrections
  float colOff[qr::kMaxDim], rowOff[qr::kMaxDim];
  float qh = 0, qv = 0;
  const bool th = timingOffsets(frame, H, dim, true, colOff, &qh);
  const bool tv = timingOffsets(frame, H, dim, false, rowOff, &qv);
  if (!th) for (int i = 0; i < dim; ++i) colOff[i] = 0;
  if (!tv) for (int i = 0; i < dim; ++i) rowOff[i] = 0;
  if (qr::g_debug >= 3) {
    std::printf("  timing th=%d qh=%.2f tv=%d qv=%.2f\n  colOff", th, qh, tv, qv);
    for (int i = 0; i < dim; ++i) std::printf(" %+.2f", colOff[i]);
    std::printf("\n  rowOff");
    for (int i = 0; i < dim; ++i) std::printf(" %+.2f", rowOff[i]);
    std::printf("\n");
  }

  // --- residual field at the control points (v >= 7 with several alignment patterns)
  double rdx[kMaxCtl], rdy[kMaxCtl];
  const bool useResidual = version >= 7 && alignFound >= 2;
  if (useResidual) {
    for (int k = 0; k < nc; ++k) {
      const int c = std::clamp(static_cast<int>(cu[k]), 0, dim - 1), r = std::clamp(static_cast<int>(cv[k]), 0, dim - 1);
      double x, y;
      H.map(cu[k] + colOff[c], cv[k] + rowOff[r], &x, &y);
      rdx[k] = cx[k] - x;
      rdy[k] = cy[k] - y;
    }
  }

  // --- soft sampling
  const float h = p.footprint * 0.5f;
  static constexpr float kW[3] = {1, 2, 1};
  int outOfFrame = 0;
  const ImageView* gm = nullptr;
  ImageView gmView;
  if (p.glareMask) { gmView = {const_cast<uint8_t*>(p.glareMask), frame.w, frame.h, frame.stride}; gm = &gmView; }
  for (int r = 0; r < dim; ++r) {
    for (int c = 0; c < dim; ++c) {
      const float u0 = c + 0.5f + colOff[c], v0 = r + 0.5f + rowOff[r];
      double ox = 0, oy = 0;
      if (useResidual) {
        double sw = 0;
        for (int k = 0; k < nc; ++k) {
          const double du = cu[k] - u0, dv = cv[k] - v0;
          const double w = 1.0 / (du * du + dv * dv + 4.0);
          sw += w;
          ox += w * rdx[k];
          oy += w * rdy[k];
        }
        ox /= sw;
        oy /= sw;
      }
      float acc = 0;
      int glare = 0, sat = 0;
      bool oof = false;
      // centre + local Jacobian of H (footprint is small, affine is exact enough)
      const double* m = H.m;
      const double wq = m[6] * u0 + m[7] * v0 + m[8];
      const double iw = 1.0 / wq;
      const double xc = (m[0] * u0 + m[1] * v0 + m[2]) * iw, yc = (m[3] * u0 + m[4] * v0 + m[5]) * iw;
      const double jxu = (m[0] - xc * m[6]) * iw * h, jxv = (m[1] - xc * m[7]) * iw * h;
      const double jyu = (m[3] - yc * m[6]) * iw * h, jyv = (m[4] - yc * m[7]) * iw * h;
      for (int j = -1; j <= 1; ++j)
        for (int i = -1; i <= 1; ++i) {
          const double x = xc + ox + i * jxu + j * jxv;
          const double y = yc + oy + i * jyu + j * jyv;
          if (!inFrame(frame, x, y)) { oof = true; continue; }
          const float s = bilinear(frame, static_cast<float>(x), static_cast<float>(y));
          acc += kW[i + 1] * kW[j + 1] * s;
          if (s >= 250) ++sat;
          if (gm && gm->at(static_cast<int>(x), static_cast<int>(y))) ++glare;
        }
      const size_t idx = static_cast<size_t>(r) * dim + c;
      val[idx] = acc / 16.0f;
      uint8_t e = 0;
      if (oof) { e = 1; ++outOfFrame; }
      else if (glare >= 3) e = 3;  // masked, confirmed below
      else if (!gm && p.autoGlare && sat >= 3) e = 2;  // tentative, confirmed below
      erased[idx] = e;
    }
  }
  if (outOfFrame > static_cast<int>(n / 4)) return false;

  // auto-glare: only if the paper itself is not overexposed (75th percentile of modules < 245)
  if (!gm && p.autoGlare) {
    int hist[256] = {0};
    for (size_t i = 0; i < n; ++i) ++hist[std::clamp(static_cast<int>(val[i]), 0, 255)];
    int acc = 0, p75 = 255;
    for (int i = 0; i < 256; ++i) { acc += hist[i]; if (acc >= static_cast<int>(n * 3 / 4)) { p75 = i; break; } }
    const bool paperOk = p75 < 245;
    for (size_t i = 0; i < n; ++i)
      if (erased[i] == 2) erased[i] = paperOk ? 3 : 0;
  }
  // A glare mask (Y >= 245) also flags overexposed white paper. A masked module is only erased if
  // its 3x3-module neighbourhood is washed out, i.e. has no clearly dark module.
  {
    int hist[256] = {0};
    int cnt = 0;
    for (size_t i = 0; i < n; ++i)
      if (erased[i] == 0) { ++hist[std::clamp(static_cast<int>(val[i]), 0, 255)]; ++cnt; }
    int p20 = 0, p80 = 255, acc = 0;
    for (int i = 0; i < 256; ++i) { acc += hist[i]; if (acc >= cnt / 5) { p20 = i; break; } }
    acc = 0;
    for (int i = 255; i >= 0; --i) { acc += hist[i]; if (acc >= cnt / 5) { p80 = i; break; } }
    const float darkT = cnt > 16 ? p20 + 0.25f * (p80 - p20) : -1.0f;
    for (int r = 0; r < dim; ++r)
      for (int c = 0; c < dim; ++c) {
        const size_t i = static_cast<size_t>(r) * dim + c;
        if (erased[i] != 3) continue;
        float mn = 255;
        for (int y = std::max(0, r - 1); y <= std::min(dim - 1, r + 1); ++y)
          for (int x = std::max(0, c - 1); x <= std::min(dim - 1, c + 1); ++x) mn = std::min(mn, val[static_cast<size_t>(y) * dim + x]);
        erased[i] = mn < darkT ? 0 : 1;
      }
  }

  // --- optional deblur in the module grid (inter-module blur compensation)
  if (p.sharpen > 0) {
    for (int r = 0; r < dim; ++r)
      for (int c = 0; c < dim; ++c) {
        const size_t i = static_cast<size_t>(r) * dim + c;
        float s = 0;
        int k = 0;
        if (r > 0 && !erased[i - dim]) { s += val[i - dim]; ++k; }
        if (r + 1 < dim && !erased[i + dim]) { s += val[i + dim]; ++k; }
        if (c > 0 && !erased[i - 1]) { s += val[i - 1]; ++k; }
        if (c + 1 < dim && !erased[i + 1]) { s += val[i + 1]; ++k; }
        tmpv[i] = k ? val[i] + p.sharpen * (val[i] - s / k) : val[i];
      }
    std::memcpy(val, tmpv, n * sizeof(float));
  }

  // --- local threshold: 5x5 mean, then light/dark class means over 7x7
  // global class levels (fallback)
  double gs = 0;
  int gn = 0;
  for (size_t i = 0; i < n; ++i) if (!erased[i]) { gs += val[i]; ++gn; }
  if (gn < 16) return false;
  const float gmean = static_cast<float>(gs / gn);
  double gl = 0, gd = 0;
  int nl = 0, nd = 0;
  for (size_t i = 0; i < n; ++i) {
    if (erased[i]) continue;
    if (val[i] >= gmean) { gl += val[i]; ++nl; } else { gd += val[i]; ++nd; }
  }
  const float gLight = nl ? static_cast<float>(gl / nl) : gmean, gDark = nd ? static_cast<float>(gd / nd) : gmean;
  const float gHalf = std::max(2.0f, (gLight - gDark) * 0.5f);
  // per-module 5x5 mean (stored temporarily in soft as a sign: v below own 5x5 mean => dark class)
  for (int r = 0; r < dim; ++r)
    for (int c = 0; c < dim; ++c) {
      float s = 0;
      int k = 0;
      for (int y = std::max(0, r - 2); y <= std::min(dim - 1, r + 2); ++y)
        for (int x = std::max(0, c - 2); x <= std::min(dim - 1, c + 2); ++x) {
          const size_t j = static_cast<size_t>(y) * dim + x;
          if (erased[j]) continue;
          s += val[j];
          ++k;
        }
      const size_t i = static_cast<size_t>(r) * dim + c;
      soft[i] = k && val[i] < s / k ? 1 : 0;
    }
  double csum = 0;
  int ccnt = 0;
  // Final soft bits overwrite the class flags in `soft`; rows are committed 3 rows late (ring
  // buffer) because the 7x7 neighbourhoods still read the flags of rows r-3 .. r+3.
  int8_t ring[4][qr::kMaxDim];
  for (int r = 0; r < dim + 3; ++r) {
    if (r < dim) {
      for (int c = 0; c < dim; ++c) {
        float sl = 0, sd = 0;
        int kl = 0, kd = 0;
        for (int y = std::max(0, r - 3); y <= std::min(dim - 1, r + 3); ++y)
          for (int x = std::max(0, c - 3); x <= std::min(dim - 1, c + 3); ++x) {
            const size_t j = static_cast<size_t>(y) * dim + x;
            if (erased[j]) continue;
            if (soft[j]) { sd += val[j]; ++kd; } else { sl += val[j]; ++kl; }
          }
        float light = kl >= 3 ? sl / kl : gLight;
        float dark = kd >= 3 ? sd / kd : gDark;
        if (light - dark < gHalf * 0.5f) {  // window nearly single-class: lean on global levels
          light = std::max(light, dark + gHalf);
          if (kd < 3) dark = std::min(dark, light - gHalf);
        }
        const float t = 0.5f * (light + dark);
        const float half = std::max({2.0f, 0.5f * (light - dark), 0.25f * gHalf});
        csum += half;
        ++ccnt;
        const size_t i = static_cast<size_t>(r) * dim + c;
        const float s = std::clamp((t - val[i]) / half, -1.0f, 1.0f);
        ring[r & 3][c] = erased[i] ? 0 : static_cast<int8_t>(std::lround(s * 127));
      }
    }
    // rows r-3 can no longer be read as neighbours: commit
    const int rc = r - 3;
    if (rc >= 0) std::memcpy(soft + static_cast<size_t>(rc) * dim, ring[rc & 3], dim);
  }
  // NOTE: committing row rc overwrites class flags of row rc, which rows >= rc + 4 never read.

  out->version = version;
  out->dim = dim;
  out->H = H;
  out->soft = soft;
  out->erased = erased;
  out->contrast = ccnt ? static_cast<float>(csum / ccnt) : 0;
  out->alignFound = alignFound;
  out->timingRow = th;
  out->timingCol = tv;
  out->timingQuality = 0.5f * (qh + qv);
  return true;
}

}  // namespace se
