// Graph runner + post-processing of the int8 localizer.
#include "ml/localizer.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

#include "ml/kernels.h"
#include "ml/model.h"

namespace se::ml {
namespace {


constexpr size_t kAlign = 64;

size_t alignUp(size_t v) { return (v + kAlign - 1) / kAlign * kAlign; }

size_t maxActivationBytes() {
  size_t m = 0;
  for (int i = 0; i < model::kNumLayers; ++i) {
    const LayerDesc& L = model::kLayers[i];
    const size_t b = static_cast<size_t>(L.outH) * L.outW * L.coutPad;
    if (L.op != LayerOp::Head && b > m) m = b;
  }
  return alignUp(m + 16);  // +16: SIMD tail reads stay inside the buffer
}

constexpr size_t kHeadBytes = sizeof(int32_t) * kGridH * kGridW * kHeadC;

}  // namespace

LocalizerParams defaultLocalizerParams() {
  LocalizerParams p;
  p.cellThreshold = model::kDefaultCellThreshold;
  p.minScore = model::kDefaultMinScore;
  p.minCalibrated = model::kDefaultMinCalibrated;  // calibrate.py operating point (export.py --min-calib)
  p.calibMinCells = 0;
#if !defined(__EMSCRIPTEN__)  // native tuning / A-B only
  if (const char* v = std::getenv("SE_ML_CALIB")) p.minCalibrated = static_cast<float>(std::atof(v));
  if (const char* v = std::getenv("SE_ML_CALIB_CELLS")) p.calibMinCells = std::atoi(v);
  if (const char* v = std::getenv("SE_ML_MIN_SCORE")) p.minScore = static_cast<float>(std::atof(v));
#endif
  return p;
}

size_t localizerScratchBytes() { return 3 * maxActivationBytes() + alignUp(kHeadBytes) + kAlign; }

se::Status runLocalizerGraph(const se::ImageView& in, int32_t* headOut, uint8_t* scratch, size_t scratchBytes,
                             bool forceScalar) {
  if (!in.data || in.w != kInW || in.h != kInH || in.stride < in.w || !headOut || !scratch)
    return se::Status::InvalidArgument;
  if (scratchBytes < 3 * maxActivationBytes() + kAlign) return se::Status::OutOfMemory;
  const bool simd = SE_ML_HAVE_SIMD && !forceScalar;
  (void)simd;
  uint8_t* base = reinterpret_cast<uint8_t*>(alignUp(reinterpret_cast<uintptr_t>(scratch)));
  const size_t act = maxActivationBytes();
  uint8_t* buf[3] = {base, base + act, base + 2 * act};
  int cur = 0;
  const uint8_t* blockIn = nullptr;
  for (int i = 0; i < model::kNumLayers; ++i) {
    const LayerDesc& L = model::kLayers[i];
    switch (L.op) {
      case LayerOp::Stem:
#if SE_ML_HAVE_SIMD
        if (simd)
          conv3x3s2c1_simd(in.data, in.stride, in.h, in.w, L.w, L.bias, L.mult, L.shift, L.coutPad, buf[0]);
        else
#endif
          conv3x3s2c1_scalar(in.data, in.stride, in.h, in.w, L.w, L.bias, L.mult, L.shift, L.coutPad, buf[0]);
        cur = 0;
        break;
      case LayerOp::Depthwise: {
        blockIn = buf[cur];
        uint8_t* o = buf[(cur + 1) % 3];
#if SE_ML_HAVE_SIMD
        if (simd)
          dwconv3x3_simd(blockIn, L.inH, L.inW, L.cin, L.stride, L.dilation, L.w, L.bias, L.mult, L.shift, o);
        else
#endif
          dwconv3x3_scalar(blockIn, L.inH, L.inW, L.cin, L.stride, L.dilation, L.w, L.bias, L.mult, L.shift, o);
        break;
      }
      case LayerOp::Pointwise: {
        const uint8_t* x = buf[(cur + 1) % 3];
        uint8_t* o = buf[(cur + 2) % 3];
        const int npix = L.inH * L.inW;
#if SE_ML_HAVE_SIMD
        if (simd)
          conv1x1_simd(x, npix, L.cin, L.w, L.coutPad, L.bias, L.mult, L.shift, o);
        else
#endif
          conv1x1_scalar(x, npix, L.cin, L.w, L.coutPad, L.bias, L.mult, L.shift, o);
        if (L.residual) {
          const size_t n = static_cast<size_t>(npix) * L.coutPad;
#if SE_ML_HAVE_SIMD
          if (simd)
            residualAdd_simd(blockIn, o, o, n, L.resMulA, L.resMulB, L.resShift);
          else
#endif
            residualAdd_scalar(blockIn, o, o, n, L.resMulA, L.resMulB, L.resShift);
        }
        cur = (cur + 2) % 3;
        break;
      }
      case LayerOp::Head: {
        const int npix = L.inH * L.inW;
#if SE_ML_HAVE_SIMD
        if (simd)
          conv1x1_i32_simd(buf[cur], npix, L.cin, L.w, L.coutPad, L.bias, headOut);
        else
#endif
          conv1x1_i32_scalar(buf[cur], npix, L.cin, L.w, L.coutPad, L.bias, headOut);
        break;
      }
    }
  }
  return se::Status::Ok;
}

float calibratedCodeProb(float score, float peak, int cells, float kindFrac, float kindProb, float aspect, float orientMag,
                         float orientCoh, bool is2D) {
  // Logistic regression over component features, fitted per model by ml/localizer/calibrate.py (agent R;
  // agent K's wave-3 feature set). Weights live in the generated weights header.
  const float f[9] = {score, peak, std::log(static_cast<float>(cells > 0 ? cells : 1)), kindFrac, kindProb,
                      std::fmin(aspect, 4.f), std::fmin(orientMag, 1.5f), orientCoh, is2D ? 1.f : 0.f};
  float z = model::kCalibB;
  for (int i = 0; i < 9; ++i) z += model::kCalibW[i] * f[i];
  return 1.f / (1.f + std::exp(-z));
}

// ---------------------------------------------------------------------------------------------
// Post-processing (mirrors ml/localizer/postprocess.py).
int localizerPostprocess(const int32_t* head, float sx, float sy, se::Candidate* out, int maxOut,
                         const LocalizerParams& prm) {
  constexpr int N = kGridH * kGridW;
  float pc[N], p1[N], p2[N], s2[N], c2[N];
  for (int i = 0; i < N; ++i) {
    const int32_t* h = head + i * kHeadC;
    const float l0 = h[0] * model::kHeadScale[0], l1 = h[1] * model::kHeadScale[1], l2 = h[2] * model::kHeadScale[2];
    const float m = std::fmax(l0, std::fmax(l1, l2));
    const float e0 = std::exp(l0 - m), e1 = std::exp(l1 - m), e2 = std::exp(l2 - m);
    const float inv = 1.0f / (e0 + e1 + e2);
    p1[i] = e1 * inv;
    p2[i] = e2 * inv;
    pc[i] = 1.0f - e0 * inv;
    s2[i] = h[3] * model::kHeadScale[3];
    c2[i] = h[4] * model::kHeadScale[4];
  }
  int16_t label[N];
  int16_t stack[N];
  for (int i = 0; i < N; ++i) label[i] = -1;
  int nOut = 0;
  // collect all components first (bounded by N), then keep the best maxOut by score
  se::Candidate comps[N];
  int nComp = 0;
  for (int seed = 0; seed < N; ++seed) {
    if (label[seed] >= 0 || !(pc[seed] > prm.cellThreshold)) continue;
    // flood fill (8-connected) collecting moments
    int sp = 0;
    stack[sp++] = static_cast<int16_t>(seed);
    label[seed] = static_cast<int16_t>(nComp);
    double sw = 0, swx = 0, swy = 0, swxx = 0, swyy = 0, swxy = 0, sp1 = 0, sp2 = 0, ss = 0, sc = 0, smag = 0, wmax = 0;
    int cells = 0;
    while (sp > 0) {
      const int k = stack[--sp];
      const int cy = k / kGridW, cx = k % kGridW;
      const double w = pc[k];
      const double x = (cx + 0.5) * kStride, y = (cy + 0.5) * kStride;
      sw += w; swx += w * x; swy += w * y; swxx += w * x * x; swyy += w * y * y; swxy += w * x * y;
      sp1 += p1[k]; sp2 += p2[k]; ss += w * s2[k]; sc += w * c2[k];
      smag += w * std::sqrt(static_cast<double>(s2[k]) * s2[k] + static_cast<double>(c2[k]) * c2[k]);
      if (w > wmax) wmax = w;
      ++cells;
      for (int dy = -1; dy <= 1; ++dy)
        for (int dx = -1; dx <= 1; ++dx) {
          const int yy = cy + dy, xx = cx + dx;
          if (yy < 0 || yy >= kGridH || xx < 0 || xx >= kGridW) continue;
          const int j = yy * kGridW + xx;
          if (label[j] < 0 && pc[j] > prm.cellThreshold) {
            label[j] = static_cast<int16_t>(nComp);
            stack[sp++] = static_cast<int16_t>(j);
          }
        }
    }
    const double score = sw / cells;
    const int kind = sp1 >= sp2 ? 1 : 2;
    const double mx = swx / sw, my = swy / sw;
    const double sxx = swxx / sw - mx * mx, syy = swyy / sw - my * my, sxy = swxy / sw - mx * my;
    double th;
    if (kind == 1) {
      th = 0.5 * std::atan2(ss, sc);
    } else {
      const double tr = sxx + syy, det = sxx * syy - sxy * sxy;
      const double disc = std::sqrt(std::fmax(tr * tr / 4 - det, 0.0));
      const double l1 = tr / 2 + disc, l2 = tr / 2 - disc;
      th = (l1 > 1.3 * l2 + 1e-6) ? 0.5 * std::atan2(2 * sxy, sxx - syy) : 0.0;
    }
    const double ux = std::cos(th), uy = std::sin(th), vx = -uy, vy = ux;
    const double varU = sxx * ux * ux + 2 * sxy * ux * uy + syy * uy * uy;
    const double varV = sxx * vx * vx + 2 * sxy * vx * vy + syy * vy * vy;
    const double hu = 0.5 * std::sqrt(12 * std::fmax(varU, 0.0) + 64);
    const double hv = 0.5 * std::sqrt(12 * std::fmax(varV, 0.0) + 64);
    se::Candidate c;
    const int su[4] = {-1, 1, 1, -1}, sv[4] = {-1, -1, 1, 1};
    for (int q = 0; q < 4; ++q) {
      c.quad.p[q].x = static_cast<float>((mx + su[q] * hu * ux + sv[q] * hv * vx) * sx);
      c.quad.p[q].y = static_cast<float>((my + su[q] * hu * uy + sv[q] * hv * vy) * sy);
    }
    c.kind = kind == 1 ? se::CandidateKind::Linear1D : se::CandidateKind::Matrix2D;
    c.score = static_cast<float>(score);
    c.angleRad = static_cast<float>(std::atan2(uy * sy, ux * sx));
    c.moduleEstimatePx = 0;
    bool keep = c.score >= prm.minScore;
    if (keep && prm.minCalibrated > 0 && cells >= prm.calibMinCells) {
      const double kf = std::fmax(sp1, sp2) / std::fmax(sp1 + sp2, 1e-12);
      const double kp = (kind == 1 ? sp1 : sp2) / cells;
      const double asp = std::fmax(hu, hv) / std::fmin(hu, hv);
      const double coh = std::sqrt(ss * ss + sc * sc) / std::fmax(smag, 1e-9);
      keep = calibratedCodeProb(static_cast<float>(score), static_cast<float>(wmax), cells, static_cast<float>(kf),
                                static_cast<float>(kp), static_cast<float>(asp), static_cast<float>(smag / sw),
                                static_cast<float>(coh), kind == 2) >= prm.minCalibrated;
    }
    if (keep) comps[nComp] = c;
    else comps[nComp].score = -1;
    ++nComp;
  }
  // selection sort of the top maxOut by score (nComp <= 300)
  for (; nOut < maxOut; ++nOut) {
    int best = -1;
    for (int i = 0; i < nComp; ++i)
      if (comps[i].score >= 0 && (best < 0 || comps[i].score > comps[best].score)) best = i;
    if (best < 0) break;
    out[nOut] = comps[best];
    comps[best].score = -1;
  }
  return nOut;
}

int runLocalizer(const se::ImageView& in, float sx, float sy, se::Candidate* out, int maxOut, uint8_t* scratch,
                 size_t scratchBytes, const LocalizerParams& params) {
  if (!out || maxOut < 0 || scratchBytes < localizerScratchBytes()) return -1;
  uint8_t* base = reinterpret_cast<uint8_t*>(alignUp(reinterpret_cast<uintptr_t>(scratch)));
  int32_t* head = reinterpret_cast<int32_t*>(base + 3 * maxActivationBytes());
  if (runLocalizerGraph(in, head, scratch, 3 * maxActivationBytes() + kAlign) != se::Status::Ok) return -1;
  return localizerPostprocess(head, sx, sy, out, maxOut, params);
}

int runLocalizer(const se::ImageView& in, float sx, float sy, se::Candidate* out, int maxOut, uint8_t* scratch,
                 size_t scratchBytes) {
  return runLocalizer(in, sx, sy, out, maxOut, scratch, scratchBytes, defaultLocalizerParams());
}

// ---------------------------------------------------------------------------------------------
void resizeTo160x120(const se::ImageView& src, se::ImageView dst) {
  // Area average with fractional pixel coverage, 16.16 fixed point (exact box filter for integer ratios).
  const int64_t fx = (static_cast<int64_t>(src.w) << 16) / dst.w, fy = (static_cast<int64_t>(src.h) << 16) / dst.h;
  for (int y = 0; y < dst.h; ++y) {
    const int64_t y0 = y * fy, y1 = y0 + fy;
    for (int x = 0; x < dst.w; ++x) {
      const int64_t x0 = x * fx, x1 = x0 + fx;
      uint64_t acc = 0, area = 0;
      for (int64_t sy = y0 >> 16; sy < ((y1 + 0xFFFF) >> 16) && sy < src.h; ++sy) {
        const int64_t wy = (std::min<int64_t>(y1, (sy + 1) << 16) - std::max<int64_t>(y0, sy << 16));
        const uint8_t* row = src.row(static_cast<int>(sy));
        for (int64_t sxp = x0 >> 16; sxp < ((x1 + 0xFFFF) >> 16) && sxp < src.w; ++sxp) {
          const int64_t wx = (std::min<int64_t>(x1, (sxp + 1) << 16) - std::max<int64_t>(x0, sxp << 16));
          const uint64_t wgt = static_cast<uint64_t>((wy >> 4) * (wx >> 4));
          acc += wgt * row[sxp];
          area += wgt;
        }
      }
      dst.data[y * dst.stride + x] = static_cast<uint8_t>(area ? (acc + area / 2) / area : 0);
    }
  }
}

int modelVersion() { return SE_ML_MODEL_VERSION; }

}  // namespace se::ml
