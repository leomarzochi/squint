// Small geometry helpers for the pipeline: unit-square <-> quad homography (same convention as
// frame/cropRotated: (0,0)->p0, (1,0)->p1, (1,1)->p2, (0,1)->p3, continuous pixel coordinates).
#pragma once
#include <cmath>

#include "common/types.h"

namespace se::geom {

struct Homography {
  double a = 1, b = 0, c = 0, d = 0, e = 1, f = 0, g = 0, h = 0;  // x = (a u + b v + c) / (g u + h v + 1)
  bool ok = false;

  static Homography fromQuad(const Quad& q) {
    Homography H;
    const double x0 = q.p[0].x, y0 = q.p[0].y, x1 = q.p[1].x, y1 = q.p[1].y;
    const double x2 = q.p[2].x, y2 = q.p[2].y, x3 = q.p[3].x, y3 = q.p[3].y;
    const double dx1 = x1 - x2, dx2 = x3 - x2, dx3 = x0 - x1 + x2 - x3;
    const double dy1 = y1 - y2, dy2 = y3 - y2, dy3 = y0 - y1 + y2 - y3;
    double g = 0, hh = 0;
    if (std::fabs(dx3) > 1e-9 || std::fabs(dy3) > 1e-9) {
      const double det = dx1 * dy2 - dx2 * dy1;
      if (std::fabs(det) < 1e-12) return H;
      g = (dx3 * dy2 - dx2 * dy3) / det;
      hh = (dx1 * dy3 - dx3 * dy1) / det;
    }
    H.a = x1 - x0 + g * x1, H.b = x3 - x0 + hh * x3, H.c = x0;
    H.d = y1 - y0 + g * y1, H.e = y3 - y0 + hh * y3, H.f = y0;
    H.g = g, H.h = hh;
    H.ok = true;
    return H;
  }
  PointF map(double u, double v) const {
    const double z = g * u + h * v + 1.0;
    const double iz = std::fabs(z) > 1e-12 ? 1.0 / z : 0.0;
    return {static_cast<float>((a * u + b * v + c) * iz), static_cast<float>((d * u + e * v + f) * iz)};
  }
};

inline float dist(PointF a, PointF b) { return std::sqrt((a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y)); }

inline Quad translate(const Quad& q, float dx, float dy, float s = 1.f) {
  Quad o;
  for (int i = 0; i < 4; ++i) o.p[i] = {(q.p[i].x + dx) * s, (q.p[i].y + dy) * s};
  return o;
}

inline float quadArea(const Quad& q) {
  float s = 0;
  for (int i = 0; i < 4; ++i) {
    const PointF& p = q.p[i];
    const PointF& n = q.p[(i + 1) & 3];
    s += p.x * n.y - n.x * p.y;
  }
  return std::fabs(s) * 0.5f;
}

}  // namespace se::geom
