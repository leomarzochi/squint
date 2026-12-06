// Negative frame generator for the false-read soak. See negatives.h.
#include "negatives.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "code128_table.h"

namespace bench {

double Rng::normal() {
  double u1 = std::max(uni(), 1e-300), u2 = uni();
  return std::sqrt(-2.0 * std::log(u1)) * std::cos(6.283185307179586 * u2);
}

static const char* kKindNames[NegativeGenerator::kNumKinds] = {"text", "texture", "fabric", "grid",
                                                               "stripes", "fake-code128", "fake-qr", "mixed"};

const char* NegativeGenerator::kindName(int k) { return (k >= 0 && k < kNumKinds) ? kKindNames[k] : "?"; }
int NegativeGenerator::kindFromName(const std::string& s) {
  for (int k = 0; k < kNumKinds; ++k)
    if (s == kKindNames[k]) return k;
  return -1;
}

NegativeGenerator::NegativeGenerator(int w, int h) : w_(w), h_(h) {
  tw_ = w + 2 * margin_;
  th_ = h + 2 * margin_;
  tex_.resize(size_t(tw_) * th_);
  tmp_.resize(size_t(tw_) * th_);
  Rng g(12345);
  gauss_.resize(1 << 16);
  for (auto& v : gauss_) v = float(g.normal());
}

// ---------------------------------------------------------------- painters (reflectance, 1 = paper, 0 = black ink)

static inline float hash01(uint32_t a, uint32_t b, uint32_t seed) {
  uint32_t h = a * 0x8DA6B343u ^ b * 0xD8163841u ^ seed * 0xCB1AB31Fu;
  h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 12; h *= 0x297A2D39u; h ^= h >> 15;
  return float(h >> 8) * (1.0f / 16777216.0f);
}

void NegativeGenerator::paintValueNoise(int octaves, float baseCell, float contrast, bool binary, float threshold) {
  uint32_t seed = uint32_t(rng_.next());
  for (int y = 0; y < th_; ++y)
    for (int x = 0; x < tw_; ++x) {
      float v = 0, amp = 1, norm = 0, cell = baseCell;
      for (int o = 0; o < octaves; ++o) {
        float fx = x / cell, fy = y / cell;
        int ix = int(std::floor(fx)), iy = int(std::floor(fy));
        float tx = fx - ix, ty = fy - iy;
        tx = tx * tx * (3 - 2 * tx);
        ty = ty * ty * (3 - 2 * ty);
        uint32_t s = seed + uint32_t(o) * 7919u;
        float a = hash01(ix, iy, s), b = hash01(ix + 1, iy, s), c = hash01(ix, iy + 1, s), d = hash01(ix + 1, iy + 1, s);
        v += amp * ((a * (1 - tx) + b * tx) * (1 - ty) + (c * (1 - tx) + d * tx) * ty);
        norm += amp;
        amp *= 0.5f;
        cell *= 0.5f;
      }
      v /= norm;
      if (binary) v = v > threshold ? 1.0f : 0.0f;
      float r = 1.0f - contrast + contrast * v;
      tex_[size_t(y) * tw_ + x] *= r;
    }
}

// 5x7 random glyph alphabet, rendered in lines inside the rect, rotated by angle around the rect center.
void NegativeGenerator::paintText(float x0, float y0, float x1, float y1, float charH, float angle, float ink) {
  const int kGlyphs = 40;
  uint8_t glyph[kGlyphs][7];
  for (auto& g : glyph)
    for (int r = 0; r < 7; ++r) {
      uint8_t bits = uint8_t(rng_.next() & 0x1F);
      // strokes: keep glyphs letter-like (some vertical stems)
      if (rng_.chance(0.5)) bits |= 0x10;
      if (rng_.chance(0.3)) bits |= 0x01;
      g[r] = bits;
    }
  uint32_t seed = uint32_t(rng_.next());
  float unit = charH / 7.0f;
  float cx = 0.5f * (x0 + x1), cy = 0.5f * (y0 + y1);
  float ca = std::cos(angle), sa = std::sin(angle);
  float wordGap = rng_.uni(0.1, 0.25);
  int ix0 = std::max(0, int(x0)), ix1 = std::min(tw_ - 1, int(x1)), iy0 = std::max(0, int(y0)), iy1 = std::min(th_ - 1, int(y1));
  for (int y = iy0; y <= iy1; ++y)
    for (int x = ix0; x <= ix1; ++x) {
      float acc = 0;
      for (int s = 0; s < 4; ++s) {
        float px = x + ((s & 1) ? 0.75f : 0.25f) - cx, py = y + ((s & 2) ? 0.75f : 0.25f) - cy;
        float u = (px * ca + py * sa) / unit + 1000.0f, v = (-px * sa + py * ca) / unit + 1000.0f;
        int line = int(v / 10.0f), row = int(v) % 10;
        int col6 = int(u) % 6, chr = int(u / 6.0f);
        if (row >= 7 || col6 >= 5) continue;
        float hsh = hash01(uint32_t(chr), uint32_t(line), seed);
        if (hsh < wordGap) continue;  // space
        int g = int(hash01(uint32_t(chr) + 77u, uint32_t(line), seed) * kGlyphs) % kGlyphs;
        if (glyph[g][row] & (1 << col6)) acc += 0.25f;
      }
      if (acc > 0) {
        float& t = tex_[size_t(y) * tw_ + x];
        t = t * (1 - acc) + ink * acc;
      }
    }
}

void NegativeGenerator::paintFabric() {
  float angle = float(rng_.uni(-0.6, 0.6)), ca = std::cos(angle), sa = std::sin(angle);
  int type = rng_.range(0, 3);
  const float cx = tw_ * 0.5f, cy = th_ * 0.5f;
  if (type == 0) {  // plaid: stripe sequences in u and v + fine weave
    int nu = rng_.range(3, 8), nv = rng_.range(3, 8);
    std::vector<float> wu, cu, wv, cv;
    float pu = 0, pv = 0;
    for (int i = 0; i < nu; ++i) { wu.push_back(float(rng_.uni(2, 25))); cu.push_back(float(rng_.uni(0.1, 1))); pu += wu.back(); }
    for (int i = 0; i < nv; ++i) { wv.push_back(float(rng_.uni(2, 25))); cv.push_back(float(rng_.uni(0.1, 1))); pv += wv.back(); }
    float thread = float(rng_.uni(1, 3));
    for (int y = 0; y < th_; ++y)
      for (int x = 0; x < tw_; ++x) {
        float u = (x - cx) * ca + (y - cy) * sa + 10000, v = -(x - cx) * sa + (y - cy) * ca + 10000;
        float mu = std::fmod(u, pu), mv = std::fmod(v, pv);
        int i = 0; while (i < nu - 1 && mu > wu[size_t(i)]) { mu -= wu[size_t(i)]; ++i; }
        int j = 0; while (j < nv - 1 && mv > wv[size_t(j)]) { mv -= wv[size_t(j)]; ++j; }
        float r = 0.5f * (cu[size_t(i)] + cv[size_t(j)]);
        if ((int(u / thread) + int(v / thread)) & 1) r *= 0.85f;
        tex_[size_t(y) * tw_ + x] *= r;
      }
    variant_ += " plaid";
  } else if (type == 1) {  // twill / herringbone
    float p = float(rng_.uni(3, 16)), block = float(rng_.uni(20, 80)), duty = float(rng_.uni(0.3, 0.7));
    for (int y = 0; y < th_; ++y)
      for (int x = 0; x < tw_; ++x) {
        float u = (x - cx) * ca + (y - cy) * sa + 10000, v = -(x - cx) * sa + (y - cy) * ca + 10000;
        int b = int(u / block);
        float d = (b & 1) ? (u + v) : (u - v + 20000);
        float f = std::fmod(d / p, 1.0f);
        tex_[size_t(y) * tw_ + x] *= f < duty ? 0.35f : 1.0f;
      }
    variant_ += " herringbone";
  } else if (type == 2) {  // knit / basket weave
    float p = float(rng_.uni(3, 12));
    for (int y = 0; y < th_; ++y)
      for (int x = 0; x < tw_; ++x) {
        float u = (x - cx) * ca + (y - cy) * sa, v = -(x - cx) * sa + (y - cy) * ca;
        float s = std::sin(6.2831853f * u / p) * std::sin(6.2831853f * v / p);
        tex_[size_t(y) * tw_ + x] *= 0.55f + 0.45f * s;
      }
    variant_ += " weave";
  } else {  // corduroy: fine parallel ribs with irregular width
    std::vector<float> ribs;
    float tot = 0;
    for (int i = 0; i < 64; ++i) { ribs.push_back(float(rng_.uni(1.5, 6))); tot += ribs.back(); }
    for (int y = 0; y < th_; ++y)
      for (int x = 0; x < tw_; ++x) {
        float u = std::fmod((x - cx) * ca + (y - cy) * sa + 10000 * tot, tot);
        size_t i = 0; while (i + 1 < ribs.size() && u > ribs[i]) { u -= ribs[i]; ++i; }
        float s = std::sin(3.14159265f * u / ribs[i]);
        tex_[size_t(y) * tw_ + x] *= 0.4f + 0.6f * s;
      }
    variant_ += " corduroy";
  }
}

void NegativeGenerator::paintGrid() {
  float angle = float(rng_.uni(0, 6.2831853)), ca = std::cos(angle), sa = std::sin(angle);
  const float cx = tw_ * 0.5f, cy = th_ * 0.5f;
  int type = rng_.range(0, 4);
  float cell = float(rng_.uni(3, 40));
  float ink = float(rng_.uni(0.02, 0.4));
  uint32_t seed = uint32_t(rng_.next());
  float lw = float(rng_.uni(1, std::max(1.5, cell * 0.3)));
  float density = float(rng_.uni(0.3, 0.7));
  if (type == 2) cell = float(rng_.uni(2, 8));  // random module field: QR-data-like
  for (int y = 0; y < th_; ++y)
    for (int x = 0; x < tw_; ++x) {
      float acc = 0;
      for (int s = 0; s < 4; ++s) {
        float px = x + ((s & 1) ? 0.75f : 0.25f) - cx, py = y + ((s & 2) ? 0.75f : 0.25f) - cy;
        float u = (px * ca + py * sa) / cell + 4096, v = (-px * sa + py * ca) / cell + 4096;
        int iu = int(u), iv = int(v);
        float fu = u - iu, fv = v - iv;
        bool dark = false;
        switch (type) {
          case 0: dark = fu * cell < lw || fv * cell < lw; break;                    // line grid
          case 1: dark = (iu + iv) & 1; break;                                       // checkerboard
          case 2: dark = hash01(uint32_t(iu), uint32_t(iv), seed) < density; break;  // random modules
          case 3: dark = !(fu * cell < lw || fv * cell < lw); break;                 // tiles with gaps
          default: {                                                                 // halftone dots
            float du = fu - 0.5f, dv = fv - 0.5f;
            dark = du * du + dv * dv < density * 0.25f;
          }
        }
        acc += dark ? 0.25f : 0.0f;
      }
      float& t = tex_[size_t(y) * tw_ + x];
      t = t * (1 - acc) + ink * acc;
    }
  static const char* names[] = {" lines", " checker", " modules", " tiles", " dots"};
  char b[48];
  snprintf(b, sizeof b, "%s cell=%.1f", names[type], cell);
  variant_ += b;
}

void NegativeGenerator::paintBars(const std::vector<int>& widths, float modulePx, float heightPx, float cx, float cy,
                                  float angle, float ink, float quietModules) {
  std::vector<uint8_t> mods;
  bool bar = true;
  for (int wd : widths) {
    for (int k = 0; k < wd; ++k) mods.push_back(bar);
    bar = !bar;
  }
  const float T = float(mods.size());
  float ca = std::cos(angle), sa = std::sin(angle);
  float halfU = (T * 0.5f + quietModules) * modulePx, halfV = heightPx * 0.5f;
  float rad = std::sqrt(halfU * halfU + halfV * halfV) + 2;
  int x0 = std::max(0, int(cx - rad)), x1 = std::min(tw_ - 1, int(cx + rad));
  int y0 = std::max(0, int(cy - rad)), y1 = std::min(th_ - 1, int(cy + rad));
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      float px = x + 0.5f - cx, py = y + 0.5f - cy;
      float u = px * ca + py * sa, v = -px * sa + py * ca;
      if (std::fabs(v) > halfV || std::fabs(u) > halfU) continue;
      float acc = 0;
      for (int s = 0; s < 4; ++s) {
        float mu = (u + (s - 1.5f) * 0.25f) / modulePx + T * 0.5f;
        int i = int(std::floor(mu));
        if (i >= 0 && i < int(mods.size()) && mods[size_t(i)]) acc += 0.25f;
      }
      tex_[size_t(y) * tw_ + x] = (1 - acc) + ink * acc;  // quiet zone = clean paper
    }
}

void NegativeGenerator::paintMatrix(const std::vector<uint8_t>& m, int dim, float modulePx, float cx, float cy,
                                    float angle, float ink, float quietModules) {
  float ca = std::cos(angle), sa = std::sin(angle);
  float half = (dim * 0.5f + quietModules) * modulePx;
  float rad = half * 1.4143f + 2;
  int x0 = std::max(0, int(cx - rad)), x1 = std::min(tw_ - 1, int(cx + rad));
  int y0 = std::max(0, int(cy - rad)), y1 = std::min(th_ - 1, int(cy + rad));
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      float acc = 0;
      bool inside = false;
      for (int s = 0; s < 4; ++s) {
        float px = x + ((s & 1) ? 0.75f : 0.25f) - cx, py = y + ((s & 2) ? 0.75f : 0.25f) - cy;
        float u = (px * ca + py * sa) / modulePx + dim * 0.5f, v = (-px * sa + py * ca) / modulePx + dim * 0.5f;
        if (u < -quietModules || v < -quietModules || u >= dim + quietModules || v >= dim + quietModules) continue;
        inside = true;
        int iu = int(std::floor(u)), iv = int(std::floor(v));
        if (iu >= 0 && iv >= 0 && iu < dim && iv < dim && m[size_t(iv) * dim + iu]) acc += 0.25f;
      }
      if (inside) tex_[size_t(y) * tw_ + x] = (1 - acc) + ink * acc;
    }
}

void NegativeGenerator::paintStripes() {
  int type = rng_.range(0, 3);
  float ink = float(rng_.uni(0.02, 0.35));
  float angle = float(rng_.uni(0, 6.2831853));
  const float cx = tw_ * 0.5f, cy = th_ * 0.5f;
  if (type == 0) {  // barcode-like bands of random bars with quiet zones (the 1D reader's worst case)
    int bands = rng_.range(1, 3);
    for (int b = 0; b < bands; ++b) {
      std::vector<int> wd;
      int n = rng_.range(7, 45) * 2 + 1;
      for (int i = 0; i < n; ++i) wd.push_back(rng_.range(1, 4));
      int T = 0;
      for (int v : wd) T += v;
      float mp = float(rng_.uni(1.2, 5.0));
      mp = std::min(mp, 0.85f * w_ / (T + 20));
      paintBars(wd, mp, float(rng_.uni(25, 0.6 * h_)), float(rng_.uni(margin_ + 0.3 * w_, margin_ + 0.7 * w_)),
                float(rng_.uni(margin_ + 0.2 * h_, margin_ + 0.8 * h_)), float(rng_.uni(-0.5, 0.5)) + (rng_.chance(0.5) ? 0 : 3.14159f),
                ink, 10);
    }
    variant_ += " random-bars";
    return;
  }
  float ca = std::cos(angle), sa = std::sin(angle);
  float p = float(rng_.uni(3, 30)), duty = float(rng_.uni(0.2, 0.8)), chirp = type == 2 ? float(rng_.uni(-0.002, 0.002)) : 0;
  std::vector<float> rw;
  float tot = 0;
  if (type == 3)
    for (int i = 0; i < 40; ++i) { rw.push_back(float(rng_.uni(1, 20))); tot += rw.back(); }
  for (int y = 0; y < th_; ++y)
    for (int x = 0; x < tw_; ++x) {
      float u = (x - cx) * ca + (y - cy) * sa;
      bool dark;
      if (type == 3) {
        float m = std::fmod(u + 100 * tot, tot);
        size_t i = 0; while (i + 1 < rw.size() && m > rw[i]) { m -= rw[i]; ++i; }
        dark = i & 1;
      } else {
        float ph = u / p + chirp * u * u;
        dark = (ph - std::floor(ph)) < duty;
      }
      float& t = tex_[size_t(y) * tw_ + x];
      if (dark) t = t * ink;
    }
  variant_ += type == 1 ? " grating" : type == 2 ? " chirp" : " random-stripes";
}

void NegativeGenerator::paintFakeCode128() {
  int variant = rng_.range(0, 9);  // 0..6 wrong checksum, 7..8 no stop, 9 fragment
  if (positiveControl) variant = 0;
  std::vector<int> syms;
  int start = 103 + rng_.range(0, 2);
  int n = rng_.range(3, 18);
  if (variant != 9) syms.push_back(start);
  int sum = start;
  for (int i = 0; i < n; ++i) {
    int d = rng_.range(0, 102);
    syms.push_back(d);
    sum += (i + 1) * d;
  }
  int check = sum % 103;
  if (variant <= 6) {
    int off = rng_.range(1, 102);
    syms.push_back(positiveControl ? check : (check + off) % 103);  // guaranteed WRONG checksum (unless control)
    syms.push_back(kCode128Stop);
  } else if (variant <= 8) {
    syms.push_back(rng_.range(0, 102));  // no stop pattern
  }
  std::vector<int> wd;
  for (int s : syms)
    for (int k = 0; k < (s == kCode128Stop ? 7 : 6); ++k) wd.push_back(kCode128Patterns[s][k]);
  int T = 0;
  for (int v : wd) T += v;
  float mp = float(rng_.uni(1.5, 5.0));
  mp = std::min(mp, 0.9f * w_ / (T + 20));
  float ang = float(rng_.uni(-0.6, 0.6)) + (rng_.chance(0.5) ? 0 : 3.14159f);
  paintBars(wd, mp, float(rng_.uni(30, 0.5 * h_)), float(rng_.uni(margin_ + 0.4 * w_, margin_ + 0.6 * w_)),
            float(rng_.uni(margin_ + 0.3 * h_, margin_ + 0.7 * h_)), ang, float(rng_.uni(0.02, 0.3)), 10);
  char b[64];
  snprintf(b, sizeof b, " %s n=%d m=%.2f", positiveControl ? "CONTROL-valid" : variant <= 6 ? "bad-check" : variant <= 8 ? "no-stop" : "fragment", n, mp);
  variant_ += b;
}

static void putFinder(std::vector<uint8_t>& m, int dim, int x0, int y0) {
  for (int y = -1; y <= 7; ++y)
    for (int x = -1; x <= 7; ++x) {
      int X = x0 + x, Y = y0 + y;
      if (X < 0 || Y < 0 || X >= dim || Y >= dim) continue;
      bool ring = (x == 0 || x == 6 || y == 0 || y == 6) && x >= 0 && x <= 6 && y >= 0 && y <= 6;
      bool core = x >= 2 && x <= 4 && y >= 2 && y <= 4;
      m[size_t(Y) * dim + X] = (ring || core) ? 1 : 0;
    }
}

void NegativeGenerator::paintFakeQR() {
  int variant = rng_.range(0, 4);  // 0..2 full fake, 3 two finders, 4 finder soup
  int version = rng_.range(1, 6);
  int dim = variant == 4 ? rng_.range(25, 45) : 17 + 4 * version;
  std::vector<uint8_t> m(size_t(dim) * dim);
  for (auto& v : m) v = rng_.chance(0.5);
  if (variant <= 3) {
    putFinder(m, dim, 0, 0);
    putFinder(m, dim, dim - 7, 0);
    if (variant != 3) putFinder(m, dim, 0, dim - 7);
    for (int i = 8; i < dim - 8; ++i) {
      m[size_t(6) * dim + i] = !(i & 1);
      m[size_t(i) * dim + 6] = !(i & 1);
    }
    if (version >= 2) {
      int c = dim - 7;
      for (int y = -2; y <= 2; ++y)
        for (int x = -2; x <= 2; ++x)
          m[size_t(c + y) * dim + c + x] = (std::max(std::abs(x), std::abs(y)) != 1);
    }
    // valid format information (BCH(15,5) ^ 0x5412) so the reader gets past format decoding
    int data = (rng_.range(0, 3) << 3) | rng_.range(0, 7);
    int v = data << 10;
    for (int i = 14; i >= 10; --i)
      if (v & (1 << i)) v ^= 0x537 << (i - 10);
    int fmt = ((data << 10) | v) ^ 0x5412;
    static const int c1[15][2] = {{8, 0}, {8, 1}, {8, 2}, {8, 3}, {8, 4}, {8, 5}, {8, 7}, {8, 8},
                                  {7, 8}, {5, 8}, {4, 8}, {3, 8}, {2, 8}, {1, 8}, {0, 8}};  // (x, y)
    for (int i = 0; i < 15; ++i) {
      int bit = (fmt >> i) & 1;
      m[size_t(c1[i][1]) * dim + c1[i][0]] = uint8_t(bit);
      if (i < 8) m[size_t(8) * dim + (dim - 1 - i)] = uint8_t(bit);
      else m[size_t(dim - 7 + (i - 8)) * dim + 8] = uint8_t(bit);
    }
    m[size_t(dim - 8) * dim + 8] = 1;
  } else {
    int nf = rng_.range(2, 5);
    for (int k = 0; k < nf; ++k) putFinder(m, dim, rng_.range(0, dim - 7), rng_.range(0, dim - 7));
  }
  float mp = float(rng_.uni(2.0, 8.0));
  mp = std::min(mp, 0.8f * h_ / (dim + 8));
  paintMatrix(m, dim, mp, float(rng_.uni(margin_ + 0.35 * w_, margin_ + 0.65 * w_)),
              float(rng_.uni(margin_ + 0.35 * h_, margin_ + 0.65 * h_)), float(rng_.uni(0, 6.2831853)),
              float(rng_.uni(0.02, 0.3)), 4);
  char b[64];
  snprintf(b, sizeof b, " %s v=%d dim=%d m=%.2f", variant <= 2 ? "full" : variant == 3 ? "two-finder" : "finder-soup",
           version, dim, mp);
  variant_ += b;
}

void NegativeGenerator::paintMixed() {
  paintValueNoise(3, float(rng_.uni(30, 120)), float(rng_.uni(0.05, 0.3)), false, 0.5f);
  int blocks = rng_.range(1, 3);
  for (int b = 0; b < blocks; ++b) {
    float x0 = float(rng_.uni(0, tw_ * 0.6)), y0 = float(rng_.uni(0, th_ * 0.6));
    paintText(x0, y0, x0 + float(rng_.uni(80, tw_ * 0.5)), y0 + float(rng_.uni(30, th_ * 0.4)), float(rng_.uni(5, 22)),
              float(rng_.uni(-0.3, 0.3)), float(rng_.uni(0.02, 0.3)));
  }
  if (rng_.chance(0.3)) {
    std::vector<int> wd;
    int n = rng_.range(5, 30) * 2 + 1;
    for (int i = 0; i < n; ++i) wd.push_back(rng_.range(1, 4));
    paintBars(wd, float(rng_.uni(1.2, 3.5)), float(rng_.uni(20, 90)), float(rng_.uni(margin_, margin_ + w_)),
              float(rng_.uni(margin_, margin_ + h_)), float(rng_.uni(-0.4, 0.4)), 0.1f, 6);
    variant_ += " +bars";
  }
  if (rng_.chance(0.2)) {
    int dim = 21;
    std::vector<uint8_t> m(size_t(dim) * dim, 0);
    for (auto& v : m) v = rng_.chance(0.3);
    putFinder(m, dim, 0, 0);
    putFinder(m, dim, dim - 7, 0);
    putFinder(m, dim, 0, dim - 7);
    paintMatrix(m, dim, float(rng_.uni(1.5, 4)), float(rng_.uni(margin_, margin_ + w_)), float(rng_.uni(margin_, margin_ + h_)),
                float(rng_.uni(0, 6.28)), 0.1f, 2);
    variant_ += " +finders";
  }
}

// ---------------------------------------------------------------- illumination, glare, blur -> luminance

void NegativeGenerator::finish() {
  float paper = float(rng_.uni(60, 235));
  float gx = float(rng_.uni(-0.4, 0.4)), gy = float(rng_.uni(-0.4, 0.4));
  float contrast = rng_.chance(0.3) ? float(rng_.uni(0.15, 0.6)) : 1.0f;
  bool glare = rng_.chance(0.2);
  float gxc = float(rng_.uni(0, tw_)), gyc = float(rng_.uni(0, th_)), gs = float(rng_.uni(10, 80)), ga = float(rng_.uni(100, 400));
  for (int y = 0; y < th_; ++y)
    for (int x = 0; x < tw_; ++x) {
      float& t = tex_[size_t(y) * tw_ + x];
      float r = 1 - contrast + contrast * t;
      float il = 1 + gx * (x - tw_ * 0.5f) / tw_ + gy * (y - th_ * 0.5f) / th_;
      float L = paper * il * r;
      if (glare) {
        float dx = x - gxc, dy = y - gyc;
        L += ga * std::exp(-(dx * dx + dy * dy) / (2 * gs * gs));
      }
      t = L;
    }
  // blur: box radius r applied twice (≈ Gaussian), or a horizontal motion box
  int mode = rng_.range(0, 9);  // 0-3 sharp, 4-7 defocus, 8-9 motion
  auto boxH = [&](int r) {
    for (int y = 0; y < th_; ++y) {
      const float* s = &tex_[size_t(y) * tw_];
      float* d = &tmp_[size_t(y) * tw_];
      float acc = 0;
      int n = 2 * r + 1;
      for (int x = -r; x <= r; ++x) acc += s[std::clamp(x, 0, tw_ - 1)];
      for (int x = 0; x < tw_; ++x) {
        d[x] = acc / n;
        acc += s[std::min(x + r + 1, tw_ - 1)] - s[std::max(x - r, 0)];
      }
    }
    tex_.swap(tmp_);
  };
  auto boxV = [&](int r) {
    int n = 2 * r + 1;
    for (int x = 0; x < tw_; ++x) {
      float acc = 0;
      for (int y = -r; y <= r; ++y) acc += tex_[size_t(std::clamp(y, 0, th_ - 1)) * tw_ + x];
      for (int y = 0; y < th_; ++y) {
        tmp_[size_t(y) * tw_ + x] = acc / n;
        acc += tex_[size_t(std::min(y + r + 1, th_ - 1)) * tw_ + x] - tex_[size_t(std::max(y - r, 0)) * tw_ + x];
      }
    }
    tex_.swap(tmp_);
  };
  if (mode >= 4 && mode <= 7) {
    int r = rng_.range(1, 2);
    boxH(r); boxV(r); boxH(r); boxV(r);
    variant_ += r == 1 ? " defocus1" : " defocus2";
  } else if (mode >= 8) {
    int r = rng_.range(1, 4);
    boxH(r);
    variant_ += " motion";
  }
  noise_ = float(rng_.uni(0.5, 8));
  flicker_ = float(rng_.uni(0, 0.03));
  // drift: up to ~1.2 px/frame, starting so that 60 frames stay inside the margin
  vx_ = float(rng_.uni(-0.8, 0.8));
  vy_ = float(rng_.uni(-0.8, 0.8));
  ox_ = margin_ - vx_ * 30;
  oy_ = margin_ - vy_ * 30;
  if (contrast < 1) variant_ += " lowcontrast";
  if (glare) variant_ += " glare";
}

void NegativeGenerator::beginClip(uint64_t seed, int kind) {
  rng_.seed(seed * 0x9E3779B97F4A7C15ull + uint64_t(kind));
  frameRng_.seed(seed ^ 0xA5A5A5A5DEADBEEFull);
  variant_ = kindName(kind);
  std::fill(tex_.begin(), tex_.end(), 1.0f);
  switch (kind) {
    case Text:
      if (rng_.chance(0.4)) paintValueNoise(2, 80, float(rng_.uni(0.05, 0.2)), false, 0.5f);
      paintText(0, 0, float(tw_), float(th_), float(rng_.uni(5, 30)), float(rng_.uni(-0.5, 0.5)), float(rng_.uni(0.02, 0.35)));
      break;
    case Texture: {
      bool bin = rng_.chance(0.35);
      paintValueNoise(rng_.range(2, 6), float(rng_.uni(4, 80)), float(rng_.uni(0.3, 1.0)), bin, float(rng_.uni(0.4, 0.6)));
      if (bin) variant_ += " binary";
      break;
    }
    case Fabric: paintFabric(); break;
    case Grid: paintGrid(); break;
    case Stripes: paintStripes(); break;
    case FakeCode128:
      if (rng_.chance(0.5)) paintValueNoise(2, 60, float(rng_.uni(0.05, 0.25)), false, 0.5f);
      paintFakeCode128();
      break;
    case FakeQR:
      if (rng_.chance(0.5)) paintValueNoise(2, 60, float(rng_.uni(0.05, 0.25)), false, 0.5f);
      paintFakeQR();
      break;
    default: paintMixed(); break;
  }
  finish();
}

void NegativeGenerator::renderFrame(int t, uint8_t* out) {
  float ox = std::clamp(ox_ + vx_ * t, 0.0f, float(2 * margin_ - 1)), oy = std::clamp(oy_ + vy_ * t, 0.0f, float(2 * margin_ - 1));
  int ix = int(ox), iy = int(oy);
  float fx = ox - ix, fy = oy - iy;
  float w00 = (1 - fx) * (1 - fy), w10 = fx * (1 - fy), w01 = (1 - fx) * fy, w11 = fx * fy;
  float gain = 1 + flicker_ * float(frameRng_.uni(-1, 1));
  uint32_t lcg = uint32_t(frameRng_.next());
  for (int y = 0; y < h_; ++y) {
    const float* r0 = &tex_[size_t(y + iy) * tw_ + ix];
    const float* r1 = r0 + tw_;
    uint8_t* o = out + size_t(y) * w_;
    for (int x = 0; x < w_; ++x) {
      lcg = lcg * 1664525u + 1013904223u;
      float v = (w00 * r0[x] + w10 * r0[x + 1] + w01 * r1[x] + w11 * r1[x + 1]) * gain + noise_ * gauss_[lcg >> 16];
      o[x] = uint8_t(std::clamp(v + 0.5f, 0.0f, 255.0f));
    }
  }
}

}  // namespace bench
