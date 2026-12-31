#include "decode2d/qr_sampler.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "decode2d/qr_tables.h"
#include <cstdio>
namespace se { namespace qr { extern int g_debug; const uint8_t* g_meshOracle = nullptr; } }  // oracle: dev-only truth grid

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

// ---- non-planar warp mesh (fallback for bent / wrinkled codes, status/Y.md) -----------------
// Nodes on a regular module-space lattice (2^k + 1 per side, spacing >= kMeshStep modules); module
// centres are the bilinear interpolation of the 4 nodes of their cell. Nodes are fitted one by one,
// growing out from the finders / alignment pattern (each node first moved by the mean
// displacement of its fitted neighbours, so a smooth bend does not slip a whole module), by a
// local grid search maximising a polarity-free score of the modules around the node:
//   gridness  B / (B + W): between-module variance of the centre samples over the within-module
//             variance (4 samples 0.3 module off the centre),
//   + kw * correlation with the known function modules (finders, separators, timing, alignment,
//             1-module quiet-zone ring), normalised by the global module contrast,
//   + kb * border step (quiet zone brighter than the outermost data row / column).
// The search is greedy, so one fit can land in a wrong basin; decodeQR tries a few variants of
// the weights (kMeshVar) and lets RS decide. Cost ~4 dim^2 * evals * 5 bilinear samples per sweep.
constexpr int kMeshMaxNodes = 17;  // per side: 2^k + 1, v <= 10 with spacing >= 3
constexpr float kMeshStep = 3.0f;

struct MeshCfg {
  float kw, kb;  // known-module and border weights
  int search;    // coarse search half-width (steps), then a 3x3 fine step
};
constexpr MeshCfg kMeshVar[] = {{0.2f, 0.1f, 2}, {0.5f, 0.25f, 2}, {0.5f, 0.5f, 3}, {0.5f, 0.25f, 2}};
constexpr int kMeshVariants = sizeof(kMeshVar) / sizeof(kMeshVar[0]);

struct Mesh {
  int nn = 0;
  float s = 1, is = 1;  // node spacing (modules) and its inverse
  float x[kMeshMaxNodes * kMeshMaxNodes], y[kMeshMaxNodes * kMeshMaxNodes];
  // module coords -> pixel (+ Jacobian columns d/du, d/dv)
  void map(float u, float v, float* px, float* py, float* jxu, float* jyu, float* jxv, float* jyv) const {
    const float fu = u * is, fv = v * is;
    const int i = std::clamp(static_cast<int>(fu), 0, nn - 2), j = std::clamp(static_cast<int>(fv), 0, nn - 2);
    const float a = fu - i, b = fv - j;
    const int k = j * nn + i;
    const float x00 = x[k], x10 = x[k + 1], x01 = x[k + nn], x11 = x[k + nn + 1];
    const float y00 = y[k], y10 = y[k + 1], y01 = y[k + nn], y11 = y[k + nn + 1];
    *px = (x00 * (1 - a) + x10 * a) * (1 - b) + (x01 * (1 - a) + x11 * a) * b;
    *py = (y00 * (1 - a) + y10 * a) * (1 - b) + (y01 * (1 - a) + y11 * a) * b;
    *jxu = ((x10 - x00) * (1 - b) + (x11 - x01) * b) * is;
    *jyu = ((y10 - y00) * (1 - b) + (y11 - y01) * b) * is;
    *jxv = ((x01 - x00) * (1 - a) + (x11 - x10) * a) * is;
    *jyv = ((y01 - y00) * (1 - a) + (y11 - y10) * a) * is;
  }
};

// qr::sampleBilinear without clamping: caller guarantees 1 <= x < w - 1, 1 <= y < h - 1.
inline float bilinearFast(const ImageView& img, float x, float y) {
  const float fx = x - 0.5f, fy = y - 0.5f;
  const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
  const float ax = fx - ix, ay = fy - iy;
  const uint8_t* r0 = img.row(iy) + ix;
  const uint8_t* r1 = r0 + img.stride;
  const float top = r0[0] + (r0[1] - r0[0]) * ax;
  const float bot = r1[0] + (r1[1] - r1[0]) * ax;
  return top + (bot - top) * ay;
}

// Known function module value: 1 dark, 0 light, -1 unknown (data / format / version).
int knownModule(int r, int c, int dim, int version) {
  auto finder = [](int rr, int cc) -> int {  // rr, cc relative to the finder's top-left, -1..7
    if (rr < 0 || cc < 0 || rr > 6 || cc > 6) return 0;  // separator
    const int ring = std::max(std::abs(rr - 3), std::abs(cc - 3));
    return ring == 2 ? 0 : 1;
  };
  if (r <= 7 && c <= 7) return finder(r, c);
  if (r <= 7 && c >= dim - 8) return finder(r, c - (dim - 7));
  if (r >= dim - 8 && c <= 7) return finder(r - (dim - 7), c);
  if (r == dim - 8 && c == 8) return 1;  // dark module
  if (r == 6 && c >= 8 && c < dim - 8) return (c & 1) ? 0 : 1;
  if (c == 6 && r >= 8 && r < dim - 8) return (r & 1) ? 0 : 1;
  const uint8_t* ac;
  const int na = qr::numAlignCenters(version, &ac);
  for (int i = 0; i < na; ++i)
    for (int j = 0; j < na; ++j) {
      if ((i == 0 && j == 0) || (i == 0 && j == na - 1) || (i == na - 1 && j == 0)) continue;
      const int dr = r - ac[j], dc = c - ac[i];
      if (std::abs(dr) <= 2 && std::abs(dc) <= 2) return std::max(std::abs(dr), std::abs(dc)) == 1 ? 0 : 1;
    }
  return -1;
}

// Score of the modules in node cells [i0,i1) x [j0,j1) (cell units). pol: +1 dark-on-light,
// gstd: global module contrast (std of the module centres).
float meshScore(const ImageView& img, const Mesh& M, int dim, const int8_t* known, int i0, int i1, int j0, int j1,
                float pol, float gstd, const MeshCfg& cfg) {
  // cells on the symbol border also cover the 1-module quiet-zone ring (known light)
  const int nc = M.nn - 1;
  const int c0 = i0 == 0 ? -1 : static_cast<int>(std::ceil(i0 * M.s - 0.5f));
  const int c1 = i1 == nc ? dim + 1 : std::min(dim, static_cast<int>(std::ceil(i1 * M.s - 0.5f)));
  const int r0 = j0 == 0 ? -1 : static_cast<int>(std::ceil(j0 * M.s - 0.5f));
  const int r1 = j1 == nc ? dim + 1 : std::min(dim, static_cast<int>(std::ceil(j1 * M.s - 0.5f)));
  float sc = 0, sc2 = 0, sw = 0, sk = 0;
  int n = 0, nk = 0, nl = 0;
  constexpr float o = 0.3f;
  for (int r = r0; r < r1; ++r)
    for (int c = c0; c < c1; ++c) {
      float x, y, a, b, e, f;
      M.map(c + 0.5f, r + 0.5f, &x, &y, &a, &b, &e, &f);
      float v, s1, s2, s3, s4;
      const float rx = o * (std::fabs(a) + std::fabs(e)), ry = o * (std::fabs(b) + std::fabs(f));
      if (x - rx >= 1 && y - ry >= 1 && x + rx < img.w - 1 && y + ry < img.h - 1) {
        v = bilinearFast(img, x, y);
        s1 = bilinearFast(img, x + o * a, y + o * b) - v;
        s2 = bilinearFast(img, x - o * a, y - o * b) - v;
        s3 = bilinearFast(img, x + o * e, y + o * f) - v;
        s4 = bilinearFast(img, x - o * e, y - o * f) - v;
      } else {
        v = qr::sampleBilinear(img, x, y);
        s1 = qr::sampleBilinear(img, x + o * a, y + o * b) - v;
        s2 = qr::sampleBilinear(img, x - o * a, y - o * b) - v;
        s3 = qr::sampleBilinear(img, x + o * e, y + o * f) - v;
        s4 = qr::sampleBilinear(img, x - o * e, y - o * f) - v;
      }
      sw += 0.25f * (s1 * s1 + s2 * s2 + s3 * s3 + s4 * s4);
      sc += v;
      sc2 += v * v;
      const bool in = r >= 0 && c >= 0 && r < dim && c < dim;
      const int k = !in ? 0 : qr::g_meshOracle ? qr::g_meshOracle[r * dim + c] : known[r * dim + c];
      if (k >= 0) {
        sk += k ? -v : v;
        ++nk;
        nl += k == 0;
      }
      ++n;
    }
  if (n < 2) return 0;
  const float mu = sc / n, B = std::max(0.0f, sc2 / n - mu * mu), W = sw / n;
  float score = B / (B + W + 1.0f);
  // symbol border: the outermost module row / column holds dark modules, the quiet zone does not
  // (anchors the border against a whole-module slip; finder segments excluded)
  if (i0 == 0 || j0 == 0 || i1 == nc || j1 == nc) {
    float se = 0;
    int ne = 0;
    auto edge = [&](float u, float v, float du, float dv) {  // du, dv: outward unit step
      float x, y, a, b, e, f, xq, yq;
      M.map(u, v, &x, &y, &a, &b, &e, &f);
      M.map(u + du, v + dv, &xq, &yq, &a, &b, &e, &f);
      se += qr::sampleBilinear(img, xq, yq) - qr::sampleBilinear(img, x, y);
      ++ne;
    };
    if (j0 == 0)
      for (int c = std::max(c0, 8); c < std::min(c1, dim - 8); ++c) edge(c + 0.5f, 0.5f, 0, -1);
    if (j1 == nc)
      for (int c = std::max(c0, 8); c < std::min(c1, dim); ++c) edge(c + 0.5f, dim - 0.5f, 0, 1);
    if (i0 == 0)
      for (int r = std::max(r0, 8); r < std::min(r1, dim - 8); ++r) edge(0.5f, r + 0.5f, -1, 0);
    if (i1 == nc)
      for (int r = std::max(r0, 8); r < std::min(r1, dim); ++r) edge(dim - 0.5f, r + 0.5f, 1, 0);
    if (ne >= 2) score += cfg.kb * pol * se / (ne * 2 * gstd + 1.0f);
  }
  if (nk) {  // known modules: mean(light) - mean(dark) around the patch mean
    const float kk = (sk - (nl - (nk - nl)) * mu) / (nk * gstd + 1.0f);
    score += cfg.kw * pol * kk * std::min(1.0f, nk / 6.0f);
  }
  return score;
}

// Local affine map of one finder pattern: pixel = c + a * (u - uc) + b * (v - vc).
struct FinderFit {
  float p[6];  // cx, cy, ax, ay, bx, by
};

// Light minus dark mean over the finder + separator (4 samples per module).
float finderScore(const ImageView& img, const float* p, float pol) {
  float sl = 0, sd = 0;
  int nl = 0, nd = 0;
  for (int r = -4; r <= 4; ++r)
    for (int c = -4; c <= 4; ++c) {
      const int ring = std::max(std::abs(r), std::abs(c));
      const bool dark = ring == 3 || ring <= 1;
      float v = 0;
      for (int q = 0; q < 4; ++q) {
        const float u = c + (q & 1 ? 0.25f : -0.25f), w = r + (q & 2 ? 0.25f : -0.25f);
        v += qr::sampleBilinear(img, p[0] + p[2] * u + p[4] * w, p[1] + p[3] * u + p[5] * w);
      }
      if (dark) sd += v, nd += 4;
      else sl += v, nl += 4;
    }
  return pol * (sl / nl - sd / nd);
}

// Hill climb of the finder's position, size and shear from the homography. The pattern is known, so this holds
// where a crease next to the finder makes the free mesh nodes slip (real wrinkled label, 14 modules wrong -> read).
void fitFinder(const ImageView& img, const Homography& H, float uc, float vc, float pol, FinderFit* f) {
  double x, y, xu, yu, xv, yv;
  H.map(uc, vc, &x, &y);
  H.map(uc + 1, vc, &xu, &yu);
  H.map(uc, vc + 1, &xv, &yv);
  float* p = f->p;
  const float init[6] = {float(x), float(y), float(xu - x), float(yu - y), float(xv - x), float(yv - y)};
  std::copy(init, init + 6, p);
  const float mod = 0.5f * (std::hypot(p[2], p[3]) + std::hypot(p[4], p[5]));
  float best = finderScore(img, p, pol);
  for (float step = 0.3f * mod; step > 0.05f * mod; step *= 0.5f)
    for (int it = 0; it < 4; ++it) {
      bool moved = false;
      for (int k = 0; k < 6; ++k)
        for (float d : {step, -step}) {
          const float old = p[k];
          p[k] += k < 2 ? d : d * (1.0f / 3.5f);
          const float s = finderScore(img, p, pol);
          if (s > best) {
            best = s;
            moved = true;
            break;
          }
          p[k] = old;
        }
      if (!moved) break;
    }
}

// One sweep over all nodes, in order of distance to the anchors. x0/y0: homography positions.
// predict (first sweep): each node first moves by the mean displacement of its fitted neighbours.
bool refineMesh(const ImageView& img, Mesh& M, int dim, const int8_t* known, float pol, float gstd, const float* x0,
                const float* y0, const float (*anchor)[2], int nAnchor, float range, bool predict, const MeshCfg& cfg,
                const QrSampleParams& p, const bool* pinned) {
  const int nn = M.nn, nNodes = nn * nn;
  int order[kMeshMaxNodes * kMeshMaxNodes];
  float dist[kMeshMaxNodes * kMeshMaxNodes];
  for (int k = 0; k < nNodes; ++k) {
    const float u = (k % nn) * M.s, v = (k / nn) * M.s;
    float d = 1e9f;
    for (int q = 0; q < nAnchor; ++q) d = std::min(d, std::hypot(u - anchor[q][0], v - anchor[q][1]));
    dist[k] = d;
    order[k] = k;
  }
  std::sort(order, order + nNodes, [&](int a, int b) { return dist[a] < dist[b] || (dist[a] == dist[b] && a < b); });
  bool done[kMeshMaxNodes * kMeshMaxNodes] = {};
  std::copy(pinned, pinned + nNodes, done);
  constexpr float kSmooth = 0.05f;  // per module^2 of move from the start position
  for (int t = 0; t < nNodes; ++t) {
    const int k = order[t], i = k % nn, j = k / nn;
    if (pinned[k]) continue;
    if (p.timeUp && (t & 7) == 0 && p.timeUp(p.timeUpCtx)) return false;
    if (predict) {
      float dx = 0, dy = 0;
      int m = 0;
      for (int dj = -1; dj <= 1; ++dj)
        for (int di = -1; di <= 1; ++di) {
          const int ii = i + di, jj = j + dj;
          if (ii < 0 || jj < 0 || ii >= nn || jj >= nn || !done[jj * nn + ii]) continue;
          dx += M.x[jj * nn + ii] - x0[jj * nn + ii];
          dy += M.y[jj * nn + ii] - y0[jj * nn + ii];
          ++m;
        }
      if (m) { M.x[k] = x0[k] + dx / m; M.y[k] = y0[k] + dy / m; }
    }
    // module axes at the node (from the homography)
    const int ia = std::min(i, nn - 2), ja = std::min(j, nn - 2);
    const int ka = ja * nn + ia;
    const float eux = (x0[ka + 1] - x0[ka]) * M.is, euy = (y0[ka + 1] - y0[ka]) * M.is;
    const float evx = (x0[ka + nn] - x0[ka]) * M.is, evy = (y0[ka + nn] - y0[ka]) * M.is;
    const int i0 = std::max(0, i - 1), i1 = std::min(nn - 1, i + 1), j0 = std::max(0, j - 1),
              j1 = std::min(nn - 1, j + 1);
    const float px = M.x[k], py = M.y[k];
    float bestS = -1e9f, ba = 0, bb = 0;
    const int L0 = cfg.search;
    for (int stage = 0; stage < 2; ++stage) {
      const float step = stage == 0 ? range / L0 : range / (2 * L0);
      const float ca = ba, cb = bb;
      const int lim = stage == 0 ? L0 : 1;
      for (int sb = -lim; sb <= lim; ++sb)
        for (int sa = -lim; sa <= lim; ++sa) {
          if (stage == 1 && sa == 0 && sb == 0) continue;  // already scored
          const float a = ca + sa * step, b = cb + sb * step;
          M.x[k] = px + a * eux + b * evx;
          M.y[k] = py + a * euy + b * evy;
          const float sc = meshScore(img, M, dim, known, i0, i1, j0, j1, pol, gstd, cfg) - kSmooth * (a * a + b * b);
          if (sc > bestS) { bestS = sc; ba = a; bb = b; }
        }
    }
    M.x[k] = px + ba * eux + bb * evx;
    M.y[k] = py + ba * euy + bb * evy;
    done[k] = true;
  }
  return true;
}

// Fits M (M.nn, M.s set) from the homography: one predicting sweep (+-0.6 module), one refining
// sweep (+-0.35). known: dim*dim scratch.
bool fitMesh(const ImageView& img, Mesh& M, int dim, int version, const Homography& H, int8_t* known, float alignUV,
             const MeshCfg& cfg, const QrSampleParams& p) {
  for (int r = 0; r < dim; ++r)
    for (int c = 0; c < dim; ++c) known[r * dim + c] = static_cast<int8_t>(knownModule(r, c, dim, version));
  const float anchor[4][2] = {{3.5f, 3.5f}, {dim - 3.5f, 3.5f}, {3.5f, dim - 3.5f}, {alignUV, alignUV}};
  const int nAnchor = alignUV > 0 ? 4 : 3;
  const int nn = M.nn;
  float x0[kMeshMaxNodes * kMeshMaxNodes], y0[kMeshMaxNodes * kMeshMaxNodes];
  for (int j = 0; j < nn; ++j)
    for (int i = 0; i < nn; ++i) {
      double x, y;
      H.map(i * M.s, j * M.s, &x, &y);
      M.x[j * nn + i] = x0[j * nn + i] = static_cast<float>(x);
      M.y[j * nn + i] = y0[j * nn + i] = static_cast<float>(y);
    }
  float gstd;
  {  // global module contrast (std of the module centres under the homography)
    double sc = 0, sc2 = 0;
    for (int r = 0; r < dim; ++r)
      for (int c = 0; c < dim; ++c) {
        double x, y;
        H.map(c + 0.5, r + 0.5, &x, &y);
        const float v = qr::sampleBilinear(img, static_cast<float>(x), static_cast<float>(y));
        sc += v;
        sc2 += v * v;
      }
    const double n = static_cast<double>(dim) * dim, mu = sc / n;
    gstd = static_cast<float>(std::sqrt(std::max(1.0, sc2 / n - mu * mu)));
  }
  // polarity from the known modules over the whole symbol (gridness and border terms cancel)
  const float pol = meshScore(img, M, dim, known, 0, nn - 1, 0, nn - 1, 1.0f, gstd, cfg) >=
                            meshScore(img, M, dim, known, 0, nn - 1, 0, nn - 1, -1.0f, gstd, cfg) ? 1.0f : -1.0f;
  // nodes on a finder follow that finder's own fit and stay there
  bool pinned[kMeshMaxNodes * kMeshMaxNodes] = {};
  for (int q = 0; q < 3; ++q) {
      if (p.timeUp && p.timeUp(p.timeUpCtx)) return false;
    FinderFit ff;
      fitFinder(img, H, anchor[q][0], anchor[q][1], pol, &ff);
      for (int k = 0; k < nn * nn; ++k) {
        const float u = (k % nn) * M.s - anchor[q][0], v = (k / nn) * M.s - anchor[q][1];
        if (std::max(std::fabs(u), std::fabs(v)) > 4.0f) continue;
        M.x[k] = ff.p[0] + ff.p[2] * u + ff.p[4] * v;
        M.y[k] = ff.p[1] + ff.p[3] * u + ff.p[5] * v;
        pinned[k] = true;
      }
    }
  if (!refineMesh(img, M, dim, known, pol, gstd, x0, y0, anchor, nAnchor, 0.6f, true, cfg, p, pinned)) return false;
  // planar code (or photometric damage): few nodes leave the homography, the mesh would resample the same grid
  const float mod = std::hypot(x0[1] - x0[0], y0[1] - y0[0]) / M.s, lim2 = 0.4f * 0.4f * mod * mod;
  int off = 0;
  for (int k = 0; k < nn * nn; ++k) off += (M.x[k] - x0[k]) * (M.x[k] - x0[k]) + (M.y[k] - y0[k]) * (M.y[k] - y0[k]) > lim2;
  if (qr::g_debug >= 2) std::printf("  mesh: %d/%d nodes > 0.4 module off H\n", off, nn * nn);
  if (off < nn) return false;
  return refineMesh(img, M, dim, known, pol, gstd, x0, y0, anchor, nAnchor, 0.35f, false, cfg, p, pinned);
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

int qrMeshVariants() { return kMeshVariants; }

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

  // --- optional non-planar mesh (replaces H + timing offsets + residual field)
  Mesh mesh;
  if (p.mesh) {
    mesh.nn = 3;  // 2^k + 1 nodes per side, spacing >= ~kMeshStep modules
    while ((2 * mesh.nn - 2) * kMeshStep <= dim + 0.5f * kMeshStep) mesh.nn = 2 * mesh.nn - 1;
    if (mesh.nn > kMeshMaxNodes || p.meshVariant < 0 || p.meshVariant >= kMeshVariants) return false;
    mesh.s = d / (mesh.nn - 1);
    mesh.is = 1.0f / mesh.s;
    const uint8_t* acm;
    const int nam = qr::numAlignCenters(version, &acm);
    if (!fitMesh(frame, mesh, dim, version, H, soft, alignFound && nam > 0 ? acm[nam - 1] + 0.5f : -1.0f,
                 kMeshVar[p.meshVariant], p))
      return false;  // deadline
    if (qr::g_debug >= 3) {
      std::printf("  MESH %d %g", mesh.nn, mesh.s);
      for (int k = 0; k < mesh.nn * mesh.nn; ++k) std::printf(" %.2f %.2f", mesh.x[k], mesh.y[k]);
      std::printf("\n");
    }
  }

  // --- soft sampling
  const float h = p.footprint * 0.5f;
  static constexpr float kW[3] = {1, 2, 1};
  // module centre in the image + its local Jacobian times k (the footprint is small, affine is exact enough)
  auto place = [&](int r, int c, double k, double* xc, double* yc, double* jxu, double* jyu, double* jxv, double* jyv) {
    if (p.mesh) {
      float fx, fy, a, b, e, g;
      mesh.map(c + 0.5f, r + 0.5f, &fx, &fy, &a, &b, &e, &g);
      *xc = fx; *yc = fy; *jxu = a * k; *jyu = b * k; *jxv = e * k; *jyv = g * k;
      return;
    }
    const double u0 = c + 0.5 + colOff[c], v0 = r + 0.5 + rowOff[r];
    const double* m = H.m;
    const double iw = 1.0 / (m[6] * u0 + m[7] * v0 + m[8]);
    *xc = (m[0] * u0 + m[1] * v0 + m[2]) * iw;
    *yc = (m[3] * u0 + m[4] * v0 + m[5]) * iw;
    *jxu = (m[0] - *xc * m[6]) * iw * k; *jxv = (m[1] - *xc * m[7]) * iw * k;
    *jyu = (m[3] - *yc * m[6]) * iw * k; *jyv = (m[4] - *yc * m[7]) * iw * k;
  };
  int outOfFrame = 0;
  const ImageView* gm = nullptr;
  ImageView gmView;
  if (p.glareMask) { gmView = {const_cast<uint8_t*>(p.glareMask), frame.w, frame.h, frame.stride}; gm = &gmView; }
  for (int r = 0; r < dim; ++r) {
    for (int c = 0; c < dim; ++c) {
      const float u0 = c + 0.5f + colOff[c], v0 = r + 0.5f + rowOff[r];
      double ox = 0, oy = 0;
      if (useResidual && !p.mesh) {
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
      double xc, yc, jxu, jxv, jyu, jyv;
      place(r, c, h, &xc, &yc, &jxu, &jyu, &jxv, &jyv);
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
        float s = std::clamp((t - val[i]) / half, -1.0f, 1.0f);
        // Mesh only (creased label): a crease rubs the ink off in a thin line, brighter than the paper. Where such a line
        // crosses a light-looking module, judge it by what is left beside the line, at half confidence.
        if (p.mesh && s < 0 && !erased[i]) {
          double xc, yc, jxu, jxv, jyu, jyv;
          place(r, c, 0.35 * 0.5, &xc, &yc, &jxu, &jyu, &jxv, &jyv);
          float q[25];
          int nq = 0, bright = 0;
          for (int b = -2; b <= 2; ++b)
            for (int a = -2; a <= 2; ++a) {
              const double x = xc + a * jxu + b * jxv, y = yc + a * jyu + b * jyv;
              if (!inFrame(frame, x, y)) continue;
              q[nq] = bilinear(frame, static_cast<float>(x), static_cast<float>(y));
              bright += q[nq++] > light + 0.5f * half;
            }
          constexpr int kBeside = 9;  // darkest samples
          if (bright >= 3 && nq == 25) {
            std::nth_element(q, q + kBeside, q + nq);
            float lo = 0;
            for (int k = 0; k < kBeside; ++k) lo += q[k];
            s = 0.5f * std::clamp((t - lo / kBeside) / half, -1.0f, 1.0f);
          }
        }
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
