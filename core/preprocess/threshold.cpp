#include <cmath>

#include "preprocess/preprocess.h"

namespace se {

namespace {
struct WinStat {
  float mean, sd;
};

inline WinStat windowStat(const IntegralImage& ii, int x, int y, int r, int w, int h) {
  const int x0 = x - r < 0 ? 0 : x - r, x1 = x + r + 1 > w ? w : x + r + 1;
  const int y0 = y - r < 0 ? 0 : y - r, y1 = y + r + 1 > h ? h : y + r + 1;
  const uint64_t n = static_cast<uint64_t>((x1 - x0) * (y1 - y0));
  const uint64_t s = ii.boxSum(x0, y0, x1, y1);
  const uint64_t q = ii.boxSq(x0, y0, x1, y1);
  const uint64_t varN2 = n * q - s * s;  // >= 0 exactly (Cauchy-Schwarz on integers)
  const float inv = 1.0f / static_cast<float>(n);
  return {static_cast<float>(s) * inv, std::sqrt(static_cast<float>(varN2)) * inv};
}
}  // namespace

Status sauvolaWithIntegral(const ImageView& src, const IntegralImage& ii, const ImageView& dst,
                           const ThresholdParams& p) {
  const int w = src.w, h = src.h;
  if (!src.data || !ii.sum || !ii.sq || ii.w != w || ii.h != h || dst.w != w || dst.h != h || p.window < 1)
    return Status::InvalidArgument;
  const int r = p.window / 2;
  const float k = p.k;

  if (p.method == ThresholdMethod::Sauvola) {
    const float kR = k / (p.R > 0 ? p.R : 128.f);
    for (int y = 0; y < h; ++y) {
      const uint8_t* s = src.row(y);
      uint8_t* d = dst.row(y);
      for (int x = 0; x < w; ++x) {
        WinStat ws = windowStat(ii, x, y, r, w, h);
        const float T = ws.mean * (1.0f - k + kR * ws.sd);
        if (p.outputThreshold) {
          int t = static_cast<int>(T + 0.5f);
          d[x] = static_cast<uint8_t>(t < 0 ? 0 : (t > 255 ? 255 : t));
        } else {
          d[x] = static_cast<float>(s[x]) > T ? 255 : 0;
        }
      }
    }
    return Status::Ok;
  }

  // Wolf-Jolion: needs the global min gray and the max window std first.
  int M = 255;
  float maxS = 0;
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = src.row(y);
    for (int x = 0; x < w; ++x) {
      if (s[x] < M) M = s[x];
      WinStat ws = windowStat(ii, x, y, r, w, h);
      if (ws.sd > maxS) maxS = ws.sd;
    }
  }
  const float invMaxS = maxS > 0 ? 1.0f / maxS : 0.0f;
  const float Mf = static_cast<float>(M);
  for (int y = 0; y < h; ++y) {
    const uint8_t* s = src.row(y);
    uint8_t* d = dst.row(y);
    for (int x = 0; x < w; ++x) {
      WinStat ws = windowStat(ii, x, y, r, w, h);
      const float T = (1.0f - k) * ws.mean + k * Mf + k * (ws.sd * invMaxS) * (ws.mean - Mf);
      if (p.outputThreshold) {
        int t = static_cast<int>(T + 0.5f);
        d[x] = static_cast<uint8_t>(t < 0 ? 0 : (t > 255 ? 255 : t));
      } else {
        d[x] = static_cast<float>(s[x]) > T ? 255 : 0;
      }
    }
  }
  return Status::Ok;
}

Status sauvola(const ImageView& src, const ImageView& dst, const ThresholdParams& p, Arena& scratch) {
  ArenaScope scope(scratch);
  IntegralImage ii = computeIntegral(src, scratch, true);
  if (!ii.sum) return Status::OutOfMemory;
  return sauvolaWithIntegral(src, ii, dst, p);
}

}  // namespace se
