// Small projective-geometry helpers for decode2d (header-only, allocation-free).
// TODO(dedupe): frame/ or localize/ may grow an equivalent; merge later.
#pragma once
#include <cmath>

#include "common/types.h"

namespace se::qr {

struct Homography {
  // maps (u, v) -> (x, y):  x = (a u + b v + c) / (g u + h v + 1), y = (d u + e v + f) / (g u + h v + 1)
  double m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};

  inline void map(double u, double v, double* x, double* y) const {
    const double w = m[6] * u + m[7] * v + m[8];
    const double iw = std::fabs(w) < 1e-12 ? 0.0 : 1.0 / w;
    *x = (m[0] * u + m[1] * v + m[2]) * iw;
    *y = (m[3] * u + m[4] * v + m[5]) * iw;
  }
  inline PointF mapF(double u, double v) const {
    double x, y;
    map(u, v, &x, &y);
    return {static_cast<float>(x), static_cast<float>(y)};
  }
};

// Solves A x = b for n <= 8 with partial pivoting. A is n x n row-major. Returns false if singular.
inline bool solveLinear(double* A, double* b, int n) {
  for (int c = 0; c < n; ++c) {
    int p = c;
    for (int r = c + 1; r < n; ++r)
      if (std::fabs(A[r * n + c]) > std::fabs(A[p * n + c])) p = r;
    if (std::fabs(A[p * n + c]) < 1e-12) return false;
    if (p != c) {
      for (int k = 0; k < n; ++k) { double t = A[c * n + k]; A[c * n + k] = A[p * n + k]; A[p * n + k] = t; }
      double t = b[c]; b[c] = b[p]; b[p] = t;
    }
    for (int r = c + 1; r < n; ++r) {
      const double f = A[r * n + c] / A[c * n + c];
      if (f == 0) continue;
      for (int k = c; k < n; ++k) A[r * n + k] -= f * A[c * n + k];
      b[r] -= f * b[c];
    }
  }
  for (int c = n - 1; c >= 0; --c) {
    double s = b[c];
    for (int k = c + 1; k < n; ++k) s -= A[c * n + k] * b[k];
    b[c] = s / A[c * n + c];
  }
  return true;
}

// Least-squares homography from n >= 4 correspondences src(u,v) -> dst(x,y), optional weights.
// Coordinates are normalised internally for conditioning.
inline bool fitHomography(const double* su, const double* sv, const double* dx, const double* dy, const double* wt,
                          int n, Homography* out) {
  if (n < 4) return false;
  double mu = 0, mv = 0, mx = 0, my = 0, su_ = 0, sx_ = 0;
  for (int i = 0; i < n; ++i) { mu += su[i]; mv += sv[i]; mx += dx[i]; my += dy[i]; }
  mu /= n; mv /= n; mx /= n; my /= n;
  for (int i = 0; i < n; ++i) {
    su_ += std::hypot(su[i] - mu, sv[i] - mv);
    sx_ += std::hypot(dx[i] - mx, dy[i] - my);
  }
  const double ks = su_ > 0 ? n / su_ : 1, kd = sx_ > 0 ? n / sx_ : 1;
  double A[64] = {0}, b[8] = {0};
  for (int i = 0; i < n; ++i) {
    const double u = (su[i] - mu) * ks, v = (sv[i] - mv) * ks;
    const double x = (dx[i] - mx) * kd, y = (dy[i] - my) * kd;
    const double w = wt ? wt[i] : 1.0;
    const double r1[8] = {u, v, 1, 0, 0, 0, -u * x, -v * x};
    const double r2[8] = {0, 0, 0, u, v, 1, -u * y, -v * y};
    for (int p = 0; p < 8; ++p) {
      for (int q = 0; q < 8; ++q) A[p * 8 + q] += w * (r1[p] * r1[q] + r2[p] * r2[q]);
      b[p] += w * (r1[p] * x + r2[p] * y);
    }
  }
  if (!solveLinear(A, b, 8)) return false;
  // H = Td^-1 * Hn * Ts
  const double Hn[9] = {b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], 1};
  const double Ts[9] = {ks, 0, -mu * ks, 0, ks, -mv * ks, 0, 0, 1};
  const double Tdi[9] = {1 / kd, 0, mx, 0, 1 / kd, my, 0, 0, 1};
  double T1[9], H[9];
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) {
      T1[r * 3 + c] = 0;
      for (int k = 0; k < 3; ++k) T1[r * 3 + c] += Hn[r * 3 + k] * Ts[k * 3 + c];
    }
  for (int r = 0; r < 3; ++r)
    for (int c = 0; c < 3; ++c) {
      H[r * 3 + c] = 0;
      for (int k = 0; k < 3; ++k) H[r * 3 + c] += Tdi[r * 3 + k] * T1[k * 3 + c];
    }
  if (std::fabs(H[8]) < 1e-15) return false;
  for (int i = 0; i < 9; ++i) out->m[i] = H[i] / H[8];
  return true;
}

inline bool homographyFrom4(const PointF src[4], const PointF dst[4], Homography* out) {
  double su[4], sv[4], dx[4], dy[4];
  for (int i = 0; i < 4; ++i) { su[i] = src[i].x; sv[i] = src[i].y; dx[i] = dst[i].x; dy[i] = dst[i].y; }
  return fitHomography(su, sv, dx, dy, nullptr, 4, out);
}

inline bool invertHomography(const Homography& h, Homography* out) {
  const double* a = h.m;
  const double det = a[0] * (a[4] * a[8] - a[5] * a[7]) - a[1] * (a[3] * a[8] - a[5] * a[6]) +
                     a[2] * (a[3] * a[7] - a[4] * a[6]);
  if (std::fabs(det) < 1e-15) return false;
  double inv[9] = {a[4] * a[8] - a[5] * a[7], a[2] * a[7] - a[1] * a[8], a[1] * a[5] - a[2] * a[4],
                   a[5] * a[6] - a[3] * a[8], a[0] * a[8] - a[2] * a[6], a[2] * a[3] - a[0] * a[5],
                   a[3] * a[7] - a[4] * a[6], a[1] * a[6] - a[0] * a[7], a[0] * a[4] - a[1] * a[3]};
  for (int i = 0; i < 9; ++i) out->m[i] = inv[i] / det;  // map() is scale-invariant
  return std::isfinite(out->m[0]);
}

// Bilinear sample at continuous coords (pixel centres at i + 0.5), clamped at the border.
inline float sampleBilinear(const ImageView& img, float x, float y) {
  float fx = x - 0.5f, fy = y - 0.5f;
  fx = fx < 0 ? 0 : fx > img.w - 1.001f ? img.w - 1.001f : fx;
  fy = fy < 0 ? 0 : fy > img.h - 1.001f ? img.h - 1.001f : fy;
  const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
  const float ax = fx - ix, ay = fy - iy;
  const uint8_t* r0 = img.row(iy) + ix;
  const uint8_t* r1 = iy + 1 < img.h ? r0 + img.stride : r0;
  const int dx = ix + 1 < img.w ? 1 : 0;
  const float top = r0[0] + (r0[dx] - r0[0]) * ax;
  const float bot = r1[0] + (r1[dx] - r1[0]) * ax;
  return top + (bot - top) * ay;
}

}  // namespace se::qr
