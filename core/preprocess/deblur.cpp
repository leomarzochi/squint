#include <cmath>
#include <cstring>

#include "preprocess/preprocess.h"

namespace se {

namespace {
constexpr double kPi = 3.14159265358979323846;
constexpr float kWienerGradLambda = 0.025f;
inline int nextPow2(int v) {
  int p = 1;
  while (p < v) p <<= 1;
  return p;
}
inline int floorPow2(int v) {
  int p = 1;
  while (p * 2 <= v) p <<= 1;
  return p;
}
// Mirror-periodic index (period 2n), continuous at both borders.
inline int mirror(int i, int n) {
  if (n == 1) return 0;
  const int period = 2 * n;
  i %= period;
  if (i < 0) i += period;
  return i < n ? i : period - 1 - i;
}
}  // namespace

// ---------------------------------------------------------------------------------------------
// FFT
// ---------------------------------------------------------------------------------------------
Status Fft::init(int size, Arena& a) {
  if (size < 2 || size > 4096 || (size & (size - 1)) != 0) return Status::InvalidArgument;
  n = size;
  log2n = 0;
  while ((1 << log2n) < n) ++log2n;
  // Per-stage contiguous twiddles: the stage with half-length h uses entries [h - 1, 2h - 1).
  cosT = a.allocArray<float>(n);
  sinT = a.allocArray<float>(n);
  rev = a.allocArray<uint16_t>(n);
  if (!cosT || !sinT || !rev) return Status::OutOfMemory;
  for (int h = 1; h < n; h <<= 1)
    for (int k = 0; k < h; ++k) {
      cosT[h - 1 + k] = static_cast<float>(std::cos(kPi * k / h));
      sinT[h - 1 + k] = static_cast<float>(-std::sin(kPi * k / h));
    }
  for (int i = 0; i < n; ++i) {
    int r = 0;
    for (int b = 0; b < log2n; ++b) r |= ((i >> b) & 1) << (log2n - 1 - b);
    rev[i] = static_cast<uint16_t>(r);
  }
  return Status::Ok;
}

void Fft::run(float* re, float* im, bool inverse) const {
  for (int i = 0; i < n; ++i) {
    const int j = rev[i];
    if (j > i) {
      float t = re[i]; re[i] = re[j]; re[j] = t;
      t = im[i]; im[i] = im[j]; im[j] = t;
    }
  }
  const float sgn = inverse ? -1.f : 1.f;
  // len = 2: trivial twiddle.
  for (int i = 0; i < n; i += 2) {
    const float br = re[i + 1], bi = im[i + 1];
    re[i + 1] = re[i] - br;
    im[i + 1] = im[i] - bi;
    re[i] += br;
    im[i] += bi;
  }
  for (int half = 2; half < n; half <<= 1) {
    const float* __restrict wr = cosT + half - 1;
    const float* __restrict wis = sinT + half - 1;
    for (int i = 0; i < n; i += 2 * half) {
      float* __restrict ar = re + i;
      float* __restrict ai = im + i;
      float* __restrict cr = re + i + half;
      float* __restrict ci = im + i + half;
      for (int k = 0; k < half; ++k) {  // contiguous: auto-vectorizes (SSE / wasm simd128)
        const float wi = sgn * wis[k];
        const float br = cr[k] * wr[k] - ci[k] * wi;
        const float bi = cr[k] * wi + ci[k] * wr[k];
        cr[k] = ar[k] - br;
        ci[k] = ai[k] - bi;
        ar[k] += br;
        ai[k] += bi;
      }
    }
  }
}

// ---------------------------------------------------------------------------------------------
// Row Wiener filtering with a real, even transfer function G (length N).
// Two rows are packed into one complex FFT (a + i b): since G is real and even, the real part
// of the result is the filtered a and the imaginary part the filtered b.
// ---------------------------------------------------------------------------------------------
namespace {

// Transfer function of a symmetric kernel taps[0..R] (taps[j] = h[-j] = h[j]), sum normalized.
void kernelSpectrum(const float* taps, int R, int N, float* H) {
  for (int k = 0; k < N; ++k) {
    double s = taps[0];
    for (int j = 1; j <= R; ++j) s += 2.0 * taps[j] * std::cos(2 * kPi * k * j / N);
    H[k] = static_cast<float>(s);
  }
}

// G = H / (H^2 + 1/snr + lambda |D|^2), D = first difference (constrained least squares).
// The gradient term damps the high-frequency lobes between the box zeros, where the scene
// spectrum is weak and a flat 1/snr over-amplifies noise and ringing (blur-motion-8px oracle
// sweep: lambda 0 -> 0.03 lifts Code 128 21 -> 35 / 38 at snr 1000, QR stays 37 / 38).
void wienerGain(const float* H, int N, float snr, float* G) {
  const float k = snr > 0 ? 1.0f / snr : 1e-2f;
  const float lam = kWienerGradLambda;
  for (int i = 0; i < N; ++i) {
    const float sn = static_cast<float>(std::sin(kPi * i / N));
    const float g = H[i] / (H[i] * H[i] + k + lam * 4.f * sn * sn);
    // Flush negligible gains: tiny Gaussian tails otherwise create denormals (10x slowdowns).
    G[i] = (g > 1e-4f || g < -1e-4f) ? g : 0.f;
  }
}

inline uint8_t toU8(float v) {
  int i = static_cast<int>(v + 0.5f);
  if (v < 0) i = 0;
  return static_cast<uint8_t>(i > 255 ? 255 : i);
}

Status filterRows(const ImageView& src, const ImageView& dst, const float* G, int N, int pad, const Fft& fft,
                  float* re, float* im, int16_t* idx) {
  const int w = src.w;
  const float invN = 1.0f / N;
  for (int i = 0; i < N; ++i) idx[i] = static_cast<int16_t>(mirror(i - pad, w));
  for (int y = 0; y < src.h; y += 2) {
    const uint8_t* a = src.row(y);
    const uint8_t* b = src.row(y + 1 < src.h ? y + 1 : y);
    for (int i = 0; i < N; ++i) {
      re[i] = a[idx[i]];
      im[i] = b[idx[i]];
    }
    fft.run(re, im, false);
    for (int i = 0; i < N; ++i) {
      re[i] *= G[i];
      im[i] *= G[i];
    }
    fft.run(re, im, true);
    uint8_t* da = dst.row(y);
    for (int x = 0; x < w; ++x) da[x] = toU8(re[x + pad] * invN);
    if (y + 1 < src.h) {
      uint8_t* db = dst.row(y + 1);
      for (int x = 0; x < w; ++x) db[x] = toU8(im[x + pad] * invN);
    }
  }
  return Status::Ok;
}

// Filters rows of src into dst with a symmetric kernel (taps[0..R]) via Wiener inversion.
Status wienerRows(const ImageView& src, const ImageView& dst, const float* taps, int R, float snr, Arena& scratch) {
  ArenaScope scope(scratch);
  const int pad = R + 8 > 16 ? R + 8 : 16;
  int N = nextPow2(src.w + 2 * pad);
  if (N < 64) N = 64;
  if (N > 4096) return Status::InvalidArgument;
  Fft fft;
  Status st = fft.init(N, scratch);
  if (st != Status::Ok) return st;
  float* H = scratch.allocArray<float>(N);
  float* G = scratch.allocArray<float>(N);
  float* re = scratch.allocArray<float>(N);
  float* im = scratch.allocArray<float>(N);
  int16_t* idx = scratch.allocArray<int16_t>(N);
  if (!H || !G || !re || !im || !idx) return Status::OutOfMemory;
  kernelSpectrum(taps, R, N, H);
  wienerGain(H, N, snr, G);
  return filterRows(src, dst, G, N, pad, fft, re, im, idx);
}

// Box PSF of (fractional) length L centred on 0: tap j gets the overlap of [j-.5, j+.5] with
// [-L/2, L/2], normalized to sum 1. Returns R.
int boxTaps(float L, float* taps, int maxR) {
  if (L < 1) L = 1;
  const float half = L * 0.5f;
  int R = static_cast<int>(std::ceil(half - 0.5f));
  if (R > maxR) R = maxR;
  float sum = 0;
  for (int j = 0; j <= R; ++j) {
    float lo = j - 0.5f, hi = j + 0.5f;
    float ov = (hi < half ? hi : half) - (lo > -half ? lo : -half);
    taps[j] = ov > 0 ? (ov > 1 ? 1 : ov) : 0;
    sum += j == 0 ? taps[j] : 2 * taps[j];
  }
  for (int j = 0; j <= R; ++j) taps[j] /= sum;
  return R;
}

int gaussTaps(float sigma, float* taps, int maxR) {
  int R = static_cast<int>(std::ceil(3 * sigma));
  if (R < 1) R = 1;
  if (R > maxR) R = maxR;
  float sum = 0;
  for (int j = 0; j <= R; ++j) {
    taps[j] = std::exp(-0.5f * j * j / (sigma * sigma));
    sum += j == 0 ? taps[j] : 2 * taps[j];
  }
  for (int j = 0; j <= R; ++j) taps[j] /= sum;
  return R;
}

void transpose(const ImageView& s, const ImageView& d) {
  for (int y = 0; y < s.h; ++y) {
    const uint8_t* r = s.row(y);
    for (int x = 0; x < s.w; ++x) d.row(x)[y] = r[x];
  }
}

// Working frame for direction `ang`: x axis along (c, s). Maps src rect <-> rotated buffer.
struct RotFrame {
  float c, s, cx, cy, W, H;
  PointF toSrc(float u, float v) const {
    const float du = u - W * 0.5f, dv = v - H * 0.5f;
    return {cx + du * c - dv * s, cy + du * s + dv * c};
  }
  PointF toWork(float x, float y) const {
    const float dx = x - cx, dy = y - cy;
    return {W * 0.5f + dx * c + dy * s, H * 0.5f - dx * s + dy * c};
  }
};
}  // namespace

Status wienerDeblur1D(const ImageView& src, const ImageView& dst, float angleRad, float lengthPx, float snr,
                      Arena& scratch) {
  if (!src.data || dst.w != src.w || dst.h != src.h || src.w < 2 || src.h < 1 || src.data == dst.data)
    return Status::InvalidArgument;
  float taps[129];
  const int R = boxTaps(lengthPx, taps, 128);
  if (lengthPx <= 1.0f) {
    copyImage(src, dst);
    return Status::Ok;
  }
  // Normalize the angle to [0, pi).
  float a = std::fmod(angleRad, static_cast<float>(kPi));
  if (a < 0) a += static_cast<float>(kPi);
  const float tol = 0.5f * static_cast<float>(kPi) / 180.f;
  if (a < tol || a > static_cast<float>(kPi) - tol) return wienerRows(src, dst, taps, R, snr, scratch);
  if (std::fabs(a - static_cast<float>(kPi) / 2) < tol) {
    ArenaScope scope(scratch);
    ImageView t = scratch.allocImage(src.h, src.w), t2 = scratch.allocImage(src.h, src.w);
    if (!t.data || !t2.data) return Status::OutOfMemory;
    transpose(src, t);
    Status st = wienerRows(t, t2, taps, R, snr, scratch);
    if (st != Status::Ok) return st;
    transpose(t2, dst);
    return Status::Ok;
  }
  // General angle: rotate into a buffer with the motion along +x, filter rows, rotate back.
  ArenaScope scope(scratch);
  RotFrame f;
  f.c = std::cos(a);
  f.s = std::sin(a);
  f.cx = src.w * 0.5f;
  f.cy = src.h * 0.5f;
  const int W = static_cast<int>(std::ceil(src.w * std::fabs(f.c) + src.h * std::fabs(f.s)));
  const int H = static_cast<int>(std::ceil(src.w * std::fabs(f.s) + src.h * std::fabs(f.c)));
  f.W = static_cast<float>(W);
  f.H = static_cast<float>(H);
  ImageView work = scratch.allocImage(W, H), work2 = scratch.allocImage(W, H);
  if (!work.data || !work2.data) return Status::OutOfMemory;
  Quad q;
  q.p[0] = f.toSrc(0, 0);
  q.p[1] = f.toSrc(f.W, 0);
  q.p[2] = f.toSrc(f.W, f.H);
  q.p[3] = f.toSrc(0, f.H);
  Status st = cropRotated(src, q, W, H, work);
  if (st != Status::Ok) return st;
  st = wienerRows(work, work2, taps, R, snr, scratch);
  if (st != Status::Ok) return st;
  Quad back;
  back.p[0] = f.toWork(0, 0);
  back.p[1] = f.toWork(static_cast<float>(src.w), 0);
  back.p[2] = f.toWork(static_cast<float>(src.w), static_cast<float>(src.h));
  back.p[3] = f.toWork(0, static_cast<float>(src.h));
  return cropRotated(work2, back, src.w, src.h, dst);
}

Status gaussianDeblur(const ImageView& src, const ImageView& dst, float sigma, float snr, Arena& scratch) {
  if (!src.data || dst.w != src.w || dst.h != src.h || src.data == dst.data) return Status::InvalidArgument;
  if (sigma < 0.3f) {
    copyImage(src, dst);
    return Status::Ok;
  }
  float taps[129];
  const int R = gaussTaps(sigma, taps, 128);
  ArenaScope scope(scratch);
  ImageView rows = scratch.allocImage(src.w, src.h);
  ImageView t = scratch.allocImage(src.h, src.w), t2 = scratch.allocImage(src.h, src.w);
  if (!rows.data || !t.data || !t2.data) return Status::OutOfMemory;
  Status st = wienerRows(src, rows, taps, R, snr, scratch);
  if (st != Status::Ok) return st;
  transpose(rows, t);
  st = wienerRows(t, t2, taps, R, snr, scratch);
  if (st != Status::Ok) return st;
  transpose(t2, dst);
  return Status::Ok;
}

// ---------------------------------------------------------------------------------------------
// PSF estimation
// ---------------------------------------------------------------------------------------------
namespace {
float sweepBoxLength(const ImageView& roi, float snr, Arena& scratch, float maxLenPx, float* outGain, int nRows);
}
MotionPsf estimateMotionPsf(const ImageView& roi, Arena& scratch, float angleHintRad) {
  MotionPsf out;
  if (!roi.data || roi.w < 16 || roi.h < 16) return out;
  // 1. Structure tensor (central differences).
  double jxx = 0, jyy = 0, jxy = 0;
  for (int y = 1; y < roi.h - 1; ++y) {
    const uint8_t* a = roi.row(y - 1);
    const uint8_t* b = roi.row(y);
    const uint8_t* c = roi.row(y + 1);
    for (int x = 1; x < roi.w - 1; ++x) {
      const double gx = b[x + 1] - b[x - 1], gy = c[x] - a[x];
      jxx += gx * gx;
      jyy += gy * gy;
      jxy += gx * gy;
    }
  }
  const double tr = jxx + jyy;
  const double disc = std::sqrt((jxx - jyy) * (jxx - jyy) + 4 * jxy * jxy);
  out.anisotropy = tr > 0 ? static_cast<float>(disc / tr) : 0.f;
  double ang;
  if (std::fabs(angleHintRad) < 100.f) {
    ang = angleHintRad;
  } else {
    // Dominant gradient orientation; motion blur suppresses gradients along the motion.
    ang = 0.5 * std::atan2(2 * jxy, jxx - jyy) + kPi / 2;
  }
  ang = std::fmod(ang, kPi);
  if (ang < 0) ang += kPi;
  out.angleRad = static_cast<float>(ang);

  // 1D code along the hint (bars across it): the row spectrum is the bar pattern, not the PSF, so
  // the spectral-dip search is unreliable. Use the blind binarity sweep along the hint instead.
  if (std::fabs(angleHintRad) < 100.f && out.anisotropy > 0.2f) {
    double gAng = 0.5 * std::atan2(2 * jxy, jxx - jyy);  // dominant gradient orientation
    double d = std::fmod(std::fabs(gAng - ang), kPi);
    if (d > kPi / 2) d = kPi - d;
    if (d < 0.35) {
      ArenaScope scope1d(scratch);
      ImageView rows = roi;
      if (std::fabs(ang) > 0.01 && std::fabs(ang - kPi) > 0.01) {
        const double c1 = std::cos(ang), s1 = std::sin(ang);
        const int W1 = roi.w, H1 = roi.h;
        rows = scratch.allocImage(W1, H1);
        if (!rows.data) return out;
        const double cx1 = roi.w * 0.5, cy1 = roi.h * 0.5;
        auto P = [&](double u, double v) {
          const double du = u - W1 * 0.5, dv = v - H1 * 0.5;
          return PointF{static_cast<float>(cx1 + du * c1 - dv * s1), static_cast<float>(cy1 + du * s1 + dv * c1)};
        };
        Quad q{{P(0, 0), P(W1, 0), P(W1, H1), P(0, H1)}};
        if (cropRotated(roi, q, W1, H1, rows) != Status::Ok) return out;
      }
      float gain = 0;
      const float L = estimateBlurLength1D(rows, 1000.f, scratch, 16.f, &gain);
          if (L > 0 && gain > 0.01f) {
        out.lengthPx = L;
        out.confidence = gain >= 0.15f ? 1.f : 0.25f + 5.f * gain;
      }
      return out;
    }
  }

  // 2. Rotated crop with the motion along +x, inscribed in the ROI.
  ArenaScope scope(scratch);
  const double c = std::cos(ang), s = std::sin(ang);
  const double ac = std::fabs(c), as = std::fabs(s);
  // Largest axis-aligned (in the rotated frame) square that fits: side = min(w, h) / (|c| + |s|).
  const int side = static_cast<int>(std::floor((roi.w < roi.h ? roi.w : roi.h) / (ac + as)));
  const int N = floorPow2(side > 256 ? 256 : side);
  if (N < 16) return out;
  const int M = side < 64 ? side : 64;
  ImageView work = scratch.allocImage(N, M);
  if (!work.data) return out;
  const double cx = roi.w * 0.5, cy = roi.h * 0.5;
  auto toSrc = [&](double u, double v) {
    const double du = u - N * 0.5, dv = v - M * 0.5;
    return PointF{static_cast<float>(cx + du * c - dv * s), static_cast<float>(cy + du * s + dv * c)};
  };
  Quad q{{toSrc(0, 0), toSrc(N, 0), toSrc(N, M), toSrc(0, M)}};
  if (cropRotated(roi, q, N, M, work) != Status::Ok) return out;

  Fft fft;
  if (fft.init(N, scratch) != Status::Ok) return out;
  float* re = scratch.allocArray<float>(N);
  float* im = scratch.allocArray<float>(N);
  float* P = scratch.allocArray<float>(N / 2 + 1);
  float* win = scratch.allocArray<float>(N);
  if (!re || !im || !P || !win) return out;
  for (int i = 0; i < N; ++i) win[i] = static_cast<float>(0.5 - 0.5 * std::cos(2 * kPi * i / N));
  std::memset(P, 0, sizeof(float) * (N / 2 + 1));
  // 3. Average power spectrum of the rows' derivative (whitens the 1/f^2 image spectrum; the
  // derivative keeps the PSF zeros at k = N / L).
  for (int y = 0; y < M; ++y) {
    const uint8_t* r = work.row(y);
    for (int i = 0; i < N; ++i) {
      const float d = static_cast<float>(r[i + 1 < N ? i + 1 : i]) - static_cast<float>(r[i > 0 ? i - 1 : i]);
      re[i] = d * win[i];
      im[i] = 0;
    }
    fft.run(re, im, false);
    for (int k = 0; k <= N / 2; ++k) P[k] += re[k] * re[k] + im[k] * im[k];
  }
  // 4. First pronounced spectral dip. A box of length L has zeros at k = N/L, 2N/L, ...
  // The central difference adds a zero only at k = N/2, so search k < N/2 - 1.
  int best = -1;
  float bestRatio = 1;
  for (int k = 2; k < N / 2 - 2; ++k) {
    if (!(P[k] <= P[k - 1] && P[k] <= P[k + 1])) continue;
    // Reference level: max over a +-3 neighbourhood excluding the dip itself.
    float ref = 0;
    for (int j = k - 3; j <= k + 3; ++j)
      if (j >= 1 && j <= N / 2 && j != k && P[j] > ref) ref = P[j];
    if (ref <= 0) continue;
    const float ratio = P[k] / ref;
    if (ratio < 0.25f) {
      best = k;
      bestRatio = ratio;
      break;
    }
  }
  // Length: blind binarity sweep over 16 rows of the rotated crop. On blur-motion-8px it reads QR
  // 37 / 38 vs 31 with the spectral-dip length alone (bench/cli se-probe, deblur + re-localize).
  {
    float gain = 0;
    const float L = sweepBoxLength(work, 1000.f, scratch, 16.f, &gain, 16);
    // A confident spectral dip wins unless the crop is clearly two-level (codes: gain 0.04-0.16;
    // blurred random texture: <= 0.034, where binarity means nothing).
    if (L > 0 && gain > 0.01f && (best < 0 || gain >= 0.04f)) {
      out.lengthPx = L;
      out.confidence = gain >= 0.15f ? 1.f : 0.25f + 5.f * gain;
      return out;
    }
  }
  if (best < 0) return out;
  // Sub-bin refinement: parabola through log power.
  double kf = best;
  {
    const double l0 = std::log(P[best - 1] + 1e-6), l1 = std::log(P[best] + 1e-6), l2 = std::log(P[best + 1] + 1e-6);
    const double den = l0 - 2 * l1 + l2;
    if (den > 1e-9) {
      double off = 0.5 * (l0 - l2) / den;
      if (off > 0.5) off = 0.5;
      if (off < -0.5) off = -0.5;
      kf += off;
    }
  }
  out.lengthPx = static_cast<float>(N / kf);
  out.confidence = 1.0f - bestRatio;
  return out;
}


// ---------------------------------------------------------------------------------------------
// 1D blur length for barcodes (bars vertical, scan along x): blind sweep, binarity criterion.
// ---------------------------------------------------------------------------------------------
namespace {
// Two-class (iterated mean split) separability eta = between-class variance / total variance.
float binarity(const float* v, int n) {
  double s = 0, s2 = 0;
  for (int i = 0; i < n; ++i) {
    s += v[i];
    s2 += static_cast<double>(v[i]) * v[i];
  }
  const double mean = s / n, var = s2 / n - mean * mean;
  if (var <= 1e-6) return 0.f;
  double t = mean, m0 = 0, m1 = 0;
  int n0 = 0, n1 = 0;
  for (int it = 0; it < 4; ++it) {
    double a0 = 0, a1 = 0;
    n0 = n1 = 0;
    for (int i = 0; i < n; ++i) {
      if (v[i] <= t) {
        a0 += v[i];
        ++n0;
      } else {
        a1 += v[i];
        ++n1;
      }
    }
    if (!n0 || !n1) return 0.f;
    m0 = a0 / n0;
    m1 = a1 / n1;
    t = 0.5 * (m0 + m1);
  }
  const double w0 = static_cast<double>(n0) / n, w1 = 1.0 - w0;
  return static_cast<float>(w0 * w1 * (m1 - m0) * (m1 - m0) / var);
}
}  // namespace

namespace {
// Blind box-length sweep along x. nRows <= 0: one mean profile over the central half of the rows
// (1D codes: bars constant along y). nRows > 0: that many rows spread over the central 70%, each
// deconvolved (two per complex FFT), binarity scored on all of them pooled (2D codes).
float sweepBoxLength(const ImageView& roi, float snr, Arena& scratch, float maxLenPx, float* outGain, int nRows) {
  if (outGain) *outGain = 0.f;
  if (!roi.data || roi.w < 32 || roi.h < 1) return 0.f;
  if (maxLenPx > 24.f) maxLenPx = 24.f;
  ArenaScope scope(scratch);
  const int w = roi.w;
  const int pad = 32;
  const int N = nextPow2(w + 2 * pad);
  if (N > 4096) return 0.f;
  const bool mean = nRows <= 0;
  int nr = mean ? 1 : (nRows > roi.h ? roi.h : nRows);
  const int pairs = (nr + 1) / 2;
  nr = mean ? 1 : 2 * pairs;
  const int s0 = w * 15 / 100, s1 = w - w * 15 / 100, sn = s1 - s0;
  float* pre = scratch.allocArray<float>(static_cast<size_t>(N) * pairs);
  float* pim = scratch.allocArray<float>(static_cast<size_t>(N) * pairs);
  float* re = scratch.allocArray<float>(N);
  float* im = scratch.allocArray<float>(N);
  float* H = scratch.allocArray<float>(N);
  float* G = scratch.allocArray<float>(N);
  float* vals = scratch.allocArray<float>(static_cast<size_t>(sn) * nr);
  float* prof = scratch.allocArray<float>(w);
  Fft fft;
  if (!pre || !pim || !re || !im || !H || !G || !vals || !prof || fft.init(N, scratch) != Status::Ok) return 0.f;
  auto loadRow = [&](int k, float* dstRow) {  // k-th sampled row (mean: the averaged profile)
    if (mean) {
      const int y0 = roi.h / 4, y1 = roi.h - roi.h / 4 > y0 ? roi.h - roi.h / 4 : y0 + 1;
      for (int x = 0; x < w; ++x) prof[x] = 0;
      for (int y = y0; y < y1; ++y) {
        const uint8_t* r = roi.row(y);
        for (int x = 0; x < w; ++x) prof[x] += r[x];
      }
      const float inv = 1.f / static_cast<float>(y1 - y0);
      for (int x = 0; x < w; ++x) prof[x] *= inv;
    } else {
      const int ya = roi.h * 15 / 100, yb = roi.h - roi.h * 15 / 100;
      int y = ya + static_cast<int>((static_cast<long>(yb - ya) * (2 * k + 1)) / (2 * nr));
      if (y >= roi.h) y = roi.h - 1;
      const uint8_t* r = roi.row(y);
      for (int x = 0; x < w; ++x) prof[x] = r[x];
    }
    for (int i = 0; i < N; ++i) dstRow[i] = prof[mirror(i - pad, w)];
  };
  float base;
  {
    // Raw binarity + spectra of the sampled rows.
    for (int p = 0; p < pairs; ++p) {
      float* a = pre + static_cast<size_t>(p) * N;
      float* b = pim + static_cast<size_t>(p) * N;
      loadRow(2 * p, a);
      for (int i = 0; i < sn; ++i) vals[(2 * p) * sn + i] = a[pad + s0 + i];
      if (mean) {
        for (int i = 0; i < N; ++i) b[i] = 0;
      } else {
        loadRow(2 * p + 1, b);
        for (int i = 0; i < sn; ++i) vals[(2 * p + 1) * sn + i] = b[pad + s0 + i];
      }
      fft.run(a, b, false);
    }
    base = binarity(vals, sn * nr);
  }
  float best = base, bestL = 0.f;
  float taps[129];
  const float invN = 1.f / N;
  for (float L = 1.5f; L <= maxLenPx + 1e-3f; L += 0.5f) {
    const int R = boxTaps(L, taps, 128);
    kernelSpectrum(taps, R, N, H);
    wienerGain(H, N, snr, G);
    for (int p = 0; p < pairs; ++p) {
      const float* a = pre + static_cast<size_t>(p) * N;
      const float* b = pim + static_cast<size_t>(p) * N;
      for (int i = 0; i < N; ++i) {
        re[i] = a[i] * G[i];
        im[i] = b[i] * G[i];
      }
      fft.run(re, im, true);
      for (int i = 0; i < sn; ++i) vals[(2 * p) * sn + i] = re[pad + s0 + i] * invN;
      if (!mean)
        for (int i = 0; i < sn; ++i) vals[(2 * p + 1) * sn + i] = im[pad + s0 + i] * invN;
    }
    const float b = binarity(vals, sn * nr);
    if (b > best) {
      best = b;
      bestL = L;
    }
  }
  if (outGain) *outGain = best - base;
  return bestL;
}
}  // namespace

float estimateBlurLength1D(const ImageView& roi, float snr, Arena& scratch, float maxLenPx, float* outGain) {
  return sweepBoxLength(roi, snr, scratch, maxLenPx, outGain, 0);
}

}  // namespace se
