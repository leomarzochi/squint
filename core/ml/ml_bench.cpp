// Localizer timing: ml_bench [iterations]. Runs the CNN (+post) on the saved parity frames.
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "ml/kernels.h"
#include "ml/localizer.h"
#include "ml/model.h"

using namespace se::ml;

int main(int argc, char** argv) {
  const int iters = argc > 1 ? std::atoi(argv[1]) : 300;
  std::vector<uint8_t> in(kInW * kInH * 24, 0);
  if (FILE* f = std::fopen(SE_TEST_DATA_DIR SE_ML_PARITY_INPUTS, "rb")) {
    in.resize(std::fread(in.data(), 1, in.size(), f));
    std::fclose(f);
  }
  const int frames = static_cast<int>(in.size() / (kInW * kInH));
  std::vector<uint8_t> scratch(localizerScratchBytes());
  std::vector<int32_t> head(kGridW * kGridH * kHeadC);
  se::Candidate c[8];
  for (int pass = 0; pass < (SE_ML_HAVE_SIMD ? 2 : 1); ++pass) {
    const bool scalar = pass == 1 || !SE_ML_HAVE_SIMD;
    std::vector<double> t;
    for (int i = 0; i < iters; ++i) {
      se::ImageView v{in.data() + (i % frames) * kInW * kInH, kInW, kInH, kInW};
      const auto t0 = std::chrono::steady_clock::now();
      runLocalizerGraph(v, head.data(), scratch.data(), scratch.size(), scalar);
      localizerPostprocess(head.data(), 4, 4, c, 8, defaultLocalizerParams());
      t.push_back(std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count());
    }
    std::vector<double> s = t;
    std::sort(s.begin(), s.end());
    std::printf("%s: min %.3f ms, median %.3f, p10 %.3f, p90 %.3f (%d iters), scratch %zu B, weights %d B\n",
                scalar ? "scalar" : "simd", s[0], s[s.size() / 2], s[s.size() / 10], s[s.size() * 9 / 10], iters,
                localizerScratchBytes(), model::kWeightBytes);
  }
#if SE_ML_HAVE_SIMD
  // per-layer profile (SIMD kernels called directly on the layer table)
  {
    std::vector<uint8_t> a(256 * 1024), b(256 * 1024), cbuf(256 * 1024);
    std::vector<int32_t> h(kGridW * kGridH * kHeadC);
    double tl[32] = {0};
    const int reps = 200;
    for (int r = 0; r < reps; ++r) {
      for (int i = 0; i < model::kNumLayers; ++i) {
        const LayerDesc& L = model::kLayers[i];
        const auto t0 = std::chrono::steady_clock::now();
        switch (L.op) {
          case LayerOp::Stem: conv3x3s2c1_simd(in.data(), kInW, kInH, kInW, L.w, L.bias, L.mult, L.shift, L.coutPad, a.data()); break;
          case LayerOp::Depthwise: dwconv3x3_simd(a.data(), L.inH, L.inW, L.cin, L.stride, L.dilation, L.w, L.bias, L.mult, L.shift, b.data()); break;
          case LayerOp::Pointwise:
            conv1x1_simd(b.data(), L.inH * L.inW, L.cin, L.w, L.coutPad, L.bias, L.mult, L.shift, a.data());
            if (L.residual) residualAdd_simd(cbuf.data(), a.data(), a.data(), size_t(L.inH) * L.inW * L.coutPad, L.resMulA, L.resMulB, L.resShift);
            break;
          case LayerOp::Head: conv1x1_i32_simd(a.data(), L.inH * L.inW, L.cin, L.w, L.coutPad, L.bias, h.data()); break;
        }
        tl[i] += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
      }
    }
    for (int i = 0; i < model::kNumLayers; ++i) {
      const LayerDesc& L = model::kLayers[i];
      std::printf("  layer %2d op %d %3d->%3d s%d d%d %3dx%3d: %.3f ms\n", i, int(L.op), L.cin, L.cout, L.stride, L.dilation, L.outW, L.outH, tl[i] / reps);
    }
  }
#endif
  return 0;
}
