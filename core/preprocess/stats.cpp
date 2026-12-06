#include <cmath>
#include <cstring>

#include "preprocess/preprocess.h"

namespace se {

void histogram256(const ImageView& img, uint32_t hist[256]) {
  // 4 sub-histograms to break store-to-load dependencies.
  uint32_t h[4][256];
  std::memset(h, 0, sizeof h);
  for (int y = 0; y < img.h; ++y) {
    const uint8_t* r = img.row(y);
    int x = 0;
    for (; x + 4 <= img.w; x += 4) {
      ++h[0][r[x]];
      ++h[1][r[x + 1]];
      ++h[2][r[x + 2]];
      ++h[3][r[x + 3]];
    }
    for (; x < img.w; ++x) ++h[0][r[x]];
  }
  for (int i = 0; i < 256; ++i) hist[i] = h[0][i] + h[1][i] + h[2][i] + h[3][i];
}

uint8_t histPercentile(const uint32_t hist[256], uint32_t total, float p) {
  if (total == 0) return 0;
  double target = static_cast<double>(p) * total;
  if (target < 1) target = 1;
  uint64_t c = 0;
  for (int i = 0; i < 256; ++i) {
    c += hist[i];
    if (static_cast<double>(c) >= target) return static_cast<uint8_t>(i);
  }
  return 255;
}

FrameStats computeStats(const ImageView& img) {
  FrameStats st;
  if (!img.data || img.w <= 0 || img.h <= 0) return st;
  uint32_t hist[256];
  histogram256(img, hist);
  const uint32_t total = static_cast<uint32_t>(img.w) * img.h;
  uint64_t sum = 0, sat = 0;
  for (int i = 0; i < 256; ++i) {
    sum += static_cast<uint64_t>(i) * hist[i];
    if (i >= 245) sat += hist[i];
  }
  st.meanLuma = static_cast<float>(static_cast<double>(sum) / total);
  st.p2 = histPercentile(hist, total, 0.02f);
  st.p50 = histPercentile(hist, total, 0.50f);
  st.p98 = histPercentile(hist, total, 0.98f);
  st.saturatedRatio = static_cast<float>(static_cast<double>(sat) / total);

  if (img.w < 3 || img.h < 3) return st;
  // Immerkaer mask [1 -2 1; -2 4 -2; 1 -2 1] -> |response| <= 16 * 255 = 4080.
  constexpr int kBins = 4096;
  uint32_t absHist[kBins];
  std::memset(absHist, 0, sizeof absHist);
  int64_t lapSum = 0;
  uint64_t lapSq = 0;
  for (int y = 1; y < img.h - 1; ++y) {
    const uint8_t* a = img.row(y - 1);
    const uint8_t* b = img.row(y);
    const uint8_t* c = img.row(y + 1);
    for (int x = 1; x < img.w - 1; ++x) {
      const int n4 = a[x] + c[x] + b[x - 1] + b[x + 1];
      const int lap4 = 4 * b[x] - n4;
      const int corners = a[x - 1] + a[x + 1] + c[x - 1] + c[x + 1];
      int imm = corners - 2 * n4 + 4 * b[x];
      if (imm < 0) imm = -imm;
      ++absHist[imm < kBins ? imm : kBins - 1];
      lapSum += lap4;
      lapSq += static_cast<uint64_t>(lap4 * lap4);
    }
  }
  const uint32_t n = static_cast<uint32_t>(img.w - 2) * static_cast<uint32_t>(img.h - 2);
  // median of |imm| with linear interpolation inside the bin for a less quantized estimate
  const double half = n * 0.5;
  uint64_t c = 0;
  double med = 0;
  for (int i = 0; i < kBins; ++i) {
    if (c + absHist[i] >= half) {
      double frac = absHist[i] ? (half - c) / absHist[i] : 0;
      med = (i == 0) ? frac * 0.5 : i - 0.5 + frac;
      break;
    }
    c += absHist[i];
  }
  st.noiseSigma = static_cast<float>(1.4826 * med / 6.0);
  const double mean = static_cast<double>(lapSum) / n;
  st.sharpness = static_cast<float>(static_cast<double>(lapSq) / n - mean * mean);
  return st;
}

}  // namespace se
