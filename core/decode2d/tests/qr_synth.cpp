#include "decode2d/tests/qr_synth.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "decode2d/qr_tables.h"

namespace se::qrtest {

using namespace se::qr;

// ---------------------------------------------------------------- GF / RS
namespace {
struct Gf {
  uint8_t exp[512], log[256];
  Gf() {
    int x = 1;
    for (int i = 0; i < 255; ++i) {
      exp[i] = static_cast<uint8_t>(x);
      log[x] = static_cast<uint8_t>(i);
      x <<= 1;
      if (x & 0x100) x ^= 0x11D;
    }
    for (int i = 255; i < 512; ++i) exp[i] = exp[i - 255];
    log[0] = 0;
  }
};
const Gf& gf() {
  static Gf g;
  return g;
}
}  // namespace

uint8_t gfMul(uint8_t a, uint8_t b) {
  if (!a || !b) return 0;
  return gf().exp[gf().log[a] + gf().log[b]];
}

void rsEncode(const uint8_t* data, int k, int ec, uint8_t* parity) {
  // generator g(x) = prod_{i=0}^{ec-1} (x - a^i)
  uint8_t g[256] = {1};
  int deg = 0;
  for (int i = 0; i < ec; ++i) {
    uint8_t ng[256] = {0};
    const uint8_t a = gf().exp[i];
    for (int j = 0; j <= deg; ++j) {
      ng[j] ^= g[j];                       // * x  (coefs stored highest first)
      ng[j + 1] ^= gfMul(g[j], a);
    }
    ++deg;
    std::memcpy(g, ng, sizeof g);
  }
  std::vector<uint8_t> rem(ec, 0);
  for (int i = 0; i < k; ++i) {
    const uint8_t f = data[i] ^ rem[0];
    for (int j = 0; j < ec - 1; ++j) rem[j] = rem[j + 1] ^ gfMul(f, g[j + 1]);
    rem[ec - 1] = gfMul(f, g[ec]);
  }
  std::memcpy(parity, rem.data(), ec);
}

// ---------------------------------------------------------------- encoder
static void putBits(std::vector<uint8_t>& bits, uint32_t v, int n) {
  for (int i = n - 1; i >= 0; --i) bits.push_back(static_cast<uint8_t>(v >> i & 1));
}

bool encodeQR(const std::string& text, int ecLevel, int version, int mask, QrSymbol* out) {
  const int len = static_cast<int>(text.size());
  int v = version;
  auto dataCap = [&](int ver) {
    const QrEcGroup& g = versionInfo(ver).ec[ecLevel];
    return g.g1count * g.g1data + g.g2count * g.g2data;
  };
  auto need = [&](int ver) { return (4 + (ver < 10 ? 8 : 16) + 8 * len + 7) / 8; };
  if (v == 0) {
    for (v = 1; v <= 40 && need(v) > dataCap(v); ++v) {}
    if (v > 40) return false;
  } else if (need(v) > dataCap(v)) {
    return false;
  }
  const int cap = dataCap(v);
  std::vector<uint8_t> bits;
  putBits(bits, 4, 4);
  putBits(bits, static_cast<uint32_t>(len), v < 10 ? 8 : 16);
  for (unsigned char ch : text) putBits(bits, ch, 8);
  for (int i = 0; i < 4 && static_cast<int>(bits.size()) < cap * 8; ++i) bits.push_back(0);
  while (bits.size() % 8) bits.push_back(0);
  std::vector<uint8_t> data;
  for (size_t i = 0; i < bits.size(); i += 8) {
    uint8_t b = 0;
    for (int j = 0; j < 8; ++j) b = static_cast<uint8_t>(b << 1 | bits[i + j]);
    data.push_back(b);
  }
  for (int i = 0; static_cast<int>(data.size()) < cap; ++i) data.push_back(i % 2 ? 0x11 : 0xEC);

  // blocks
  const QrEcGroup& g = versionInfo(v).ec[ecLevel];
  const int nb = g.g1count + g.g2count, ec = g.ecPerBlock;
  std::vector<std::vector<uint8_t>> bd(nb), be(nb);
  int off = 0;
  for (int b = 0; b < nb; ++b) {
    const int k = b < g.g1count ? g.g1data : g.g2data;
    bd[b].assign(data.begin() + off, data.begin() + off + k);
    off += k;
    be[b].resize(ec);
    rsEncode(bd[b].data(), k, ec, be[b].data());
  }
  std::vector<uint8_t> raw;
  const int maxk = std::max<int>(g.g1data, g.g2count ? g.g2data : 0);
  for (int i = 0; i < maxk; ++i)
    for (int b = 0; b < nb; ++b)
      if (i < static_cast<int>(bd[b].size())) raw.push_back(bd[b][i]);
  for (int i = 0; i < ec; ++i)
    for (int b = 0; b < nb; ++b) raw.push_back(be[b][i]);

  const int dim = dimForVersion(v);
  if (mask < 0) mask = (v + len) % 8;
  out->version = v;
  out->ecLevel = ecLevel;
  out->mask = mask;
  out->dim = dim;
  out->m.assign(static_cast<size_t>(dim) * dim, 0);
  auto set = [&](int r, int c, bool d) { out->m[static_cast<size_t>(r) * dim + c] = d ? 1 : 0; };

  std::vector<uint8_t> func(static_cast<size_t>(dim) * dim);
  std::vector<uint16_t> cw(func.size());
  std::vector<uint8_t> bit(func.size());
  buildFunctionMap(v, func.data());
  buildPlacement(v, func.data(), cw.data(), bit.data());
  for (int r = 0; r < dim; ++r)
    for (int c = 0; c < dim; ++c) {
      const size_t i = static_cast<size_t>(r) * dim + c;
      if (func[i]) continue;
      bool d = false;
      if (cw[i] != kNoCodeword) d = raw[cw[i]] >> bit[i] & 1;
      set(r, c, d != maskBit(mask, r, c));
    }
  // finders
  auto finder = [&](int r0, int c0) {
    for (int r = -1; r <= 7; ++r)
      for (int c = -1; c <= 7; ++c) {
        const int rr = r0 + r, cc = c0 + c;
        if (rr < 0 || cc < 0 || rr >= dim || cc >= dim) continue;
        const int d = std::max(std::abs(r - 3), std::abs(c - 3));
        set(rr, cc, d != 2 && d != 4);
      }
  };
  finder(0, 0);
  finder(0, dim - 7);
  finder(dim - 7, 0);
  for (int i = 8; i < dim - 8; ++i) { set(6, i, i % 2 == 0); set(i, 6, i % 2 == 0); }
  const uint8_t* ac;
  const int na = numAlignCenters(v, &ac);
  for (int i = 0; i < na; ++i)
    for (int j = 0; j < na; ++j) {
      if ((i == 0 && j == 0) || (i == 0 && j == na - 1) || (i == na - 1 && j == 0)) continue;
      for (int r = -2; r <= 2; ++r)
        for (int c = -2; c <= 2; ++c) set(ac[i] + r, ac[j] + c, std::max(std::abs(r), std::abs(c)) != 1);
    }
  const uint16_t fw = formatWord(ecLevel, mask);
  for (int b = 0; b < 15; ++b) {
    const bool d = fw >> (14 - b) & 1;
    int r, c;
    formatPos(dim, 0, b, &r, &c);
    set(r, c, d);
    formatPos(dim, 1, b, &r, &c);
    set(r, c, d);
  }
  set(dim - 8, 8, true);  // dark module
  if (v >= 7) {
    const uint32_t vw = versionWord(v);
    for (int b = 0; b < 18; ++b) {
      int r, c;
      for (int cp = 0; cp < 2; ++cp) {
        versionPos(dim, cp, b, &r, &c);
        set(r, c, vw >> b & 1);
      }
    }
  }
  return true;
}

// ---------------------------------------------------------------- rendering
void fillBackground(Img& img, std::mt19937& rng, float lo, float hi, int clutter) {
  std::uniform_real_distribution<float> U(0, 1);
  const float g0 = lo + (hi - lo) * U(rng), g1 = lo + (hi - lo) * U(rng);
  for (int y = 0; y < img.h; ++y)
    for (int x = 0; x < img.w; ++x) img.at(x, y) = g0 + (g1 - g0) * x / std::max(1, img.w - 1);
  for (int k = 0; k < clutter; ++k) {
    const int w = 3 + static_cast<int>(U(rng) * 60), h = 3 + static_cast<int>(U(rng) * 30);
    const int x0 = static_cast<int>(U(rng) * img.w), y0 = static_cast<int>(U(rng) * img.h);
    const float val = lo + (hi - lo) * U(rng);
    for (int y = y0; y < std::min(img.h, y0 + h); ++y)
      for (int x = x0; x < std::min(img.w, x0 + w); ++x) img.at(x, y) = val;
  }
}

qr::Homography placeSymbol(int dim, float modPx, float cx, float cy, float angle, float tx, float ty) {
  const float half = dim * modPx * 0.5f;
  // square corners (TL, TR, BR, BL) with foreshortening
  PointF sq[4] = {{-half * (1 - ty), -half * (1 - tx)},
                  {half * (1 - ty), -half * (1 + tx)},
                  {half * (1 + ty), half * (1 + tx)},
                  {-half * (1 + ty), half * (1 - tx)}};
  const float ca = std::cos(angle), sa = std::sin(angle);
  PointF dst[4];
  for (int i = 0; i < 4; ++i)
    dst[i] = {cx + ca * sq[i].x - sa * sq[i].y, cy + sa * sq[i].x + ca * sq[i].y};
  const float d = static_cast<float>(dim);
  PointF src[4] = {{0, 0}, {d, 0}, {d, d}, {0, d}};
  qr::Homography H;
  homographyFrom4(src, dst, &H);
  return H;
}

void renderQR(const QrSymbol& sym, const RenderParams& rp, Img& img) {
  qr::Homography inv;
  invertHomography(rp.modToPix, &inv);
  const int dim = sym.dim, q = rp.quiet, ss = rp.supersample;
  const double uc = dim * 0.5;
  const double R = rp.curvature > 0 ? 1.0 / rp.curvature : 0;
  // bounding box of the code + quiet zone in pixels
  double xs[4], ys[4];
  const double cu[4] = {-q - 1.0, dim + q + 1.0, dim + q + 1.0, -q - 1.0}, cv[4] = {-q - 1.0, -q - 1.0, dim + q + 1.0, dim + q + 1.0};
  for (int i = 0; i < 4; ++i) rp.modToPix.map(cu[i], cv[i], &xs[i], &ys[i]);
  const int x0 = std::max(0, static_cast<int>(std::floor(*std::min_element(xs, xs + 4))));
  const int x1 = std::min(img.w - 1, static_cast<int>(std::ceil(*std::max_element(xs, xs + 4))));
  const int y0 = std::max(0, static_cast<int>(std::floor(*std::min_element(ys, ys + 4))));
  const int y1 = std::min(img.h - 1, static_cast<int>(std::ceil(*std::max_element(ys, ys + 4))));
  for (int y = y0; y <= y1; ++y)
    for (int x = x0; x <= x1; ++x) {
      int inside = 0;
      float acc = 0;
      for (int sy = 0; sy < ss; ++sy)
        for (int sx = 0; sx < ss; ++sx) {
          double u, v;
          inv.map(x + (sx + 0.5) / ss, y + (sy + 0.5) / ss, &u, &v);
          if (R > 0) {
            const double t = (u - uc) / R;
            if (t <= -1 || t >= 1) continue;
            u = uc + R * std::asin(t);
          }
          if (u < -q || v < -q || u >= dim + q || v >= dim + q) continue;
          ++inside;
          const int mu = static_cast<int>(std::floor(u)), mv = static_cast<int>(std::floor(v));
          const bool d = mu >= 0 && mv >= 0 && mu < dim && mv < dim && sym.dark(mv, mu);
          acc += d ? rp.dark : rp.light;
        }
      if (inside) {
        const float a = static_cast<float>(inside) / (ss * ss);
        img.at(x, y) = img.at(x, y) * (1 - a) + acc / inside * a;
      }
    }
}

void gaussianBlur(Img& img, float sigma) {
  if (sigma <= 0) return;
  const int r = static_cast<int>(std::ceil(sigma * 3));
  std::vector<float> k(2 * r + 1);
  float s = 0;
  for (int i = -r; i <= r; ++i) s += k[i + r] = std::exp(-0.5f * i * i / (sigma * sigma));
  for (auto& v : k) v /= s;
  std::vector<float> tmp(img.px.size());
  for (int y = 0; y < img.h; ++y)
    for (int x = 0; x < img.w; ++x) {
      float a = 0;
      for (int i = -r; i <= r; ++i) a += k[i + r] * img.at(std::clamp(x + i, 0, img.w - 1), y);
      tmp[static_cast<size_t>(y) * img.w + x] = a;
    }
  for (int y = 0; y < img.h; ++y)
    for (int x = 0; x < img.w; ++x) {
      float a = 0;
      for (int i = -r; i <= r; ++i) a += k[i + r] * tmp[static_cast<size_t>(std::clamp(y + i, 0, img.h - 1)) * img.w + x];
      img.at(x, y) = a;
    }
}

void motionBlur(Img& img, float lenPx, float angle) {
  if (lenPx <= 1) return;
  const int n = static_cast<int>(std::ceil(lenPx)) * 2 + 1;
  const float dx = std::cos(angle), dy = std::sin(angle);
  std::vector<float> out(img.px.size());
  auto sample = [&](float fx, float fy) {
    fx = std::clamp(fx, 0.f, img.w - 1.001f);
    fy = std::clamp(fy, 0.f, img.h - 1.001f);
    const int ix = static_cast<int>(fx), iy = static_cast<int>(fy);
    const float ax = fx - ix, ay = fy - iy;
    return (img.at(ix, iy) * (1 - ax) + img.at(ix + 1, iy) * ax) * (1 - ay) +
           (img.at(ix, iy + 1) * (1 - ax) + img.at(ix + 1, iy + 1) * ax) * ay;
  };
  for (int y = 0; y < img.h; ++y)
    for (int x = 0; x < img.w; ++x) {
      float a = 0;
      for (int i = 0; i < n; ++i) {
        const float t = (static_cast<float>(i) / (n - 1) - 0.5f) * lenPx;
        a += sample(x + t * dx, y + t * dy);
      }
      out[static_cast<size_t>(y) * img.w + x] = a / n;
    }
  img.px.swap(out);
}

void addNoise(Img& img, std::mt19937& rng, float sigma, float photonK) {
  std::normal_distribution<float> N(0, 1);
  for (auto& v : img.px) {
    const float s = std::sqrt(sigma * sigma + photonK * std::max(0.f, v));
    v += s * N(rng);
  }
}

void addGlare(Img& img, float cx, float cy, float radius, float amp) {
  const int r = static_cast<int>(radius * 2.5f);
  for (int y = std::max(0, static_cast<int>(cy) - r); y < std::min(img.h, static_cast<int>(cy) + r); ++y)
    for (int x = std::max(0, static_cast<int>(cx) - r); x < std::min(img.w, static_cast<int>(cx) + r); ++x) {
      const float d2 = ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (radius * radius);
      // flat-topped blob: fully saturating core, soft shoulder
      const float d = std::sqrt(d2);
      const float g = d < 1 ? 1.f : std::exp(-((d - 1) / 0.15f) * ((d - 1) / 0.15f));
      img.at(x, y) += amp * g;
    }
}

void toY8(const Img& img, std::vector<uint8_t>& out) {
  out.resize(img.px.size());
  for (size_t i = 0; i < img.px.size(); ++i)
    out[i] = static_cast<uint8_t>(std::clamp(static_cast<int>(std::lround(img.px[i])), 0, 255));
}

void glareMask(const std::vector<uint8_t>& y8, int w, int h, std::vector<uint8_t>& mask) {
  mask.assign(y8.size(), 0);
  for (int y = 0; y < h; ++y)
    for (int x = 0; x < w; ++x) {
      if (y8[static_cast<size_t>(y) * w + x] < 245) continue;
      for (int dy = -2; dy <= 2; ++dy)
        for (int dx = -2; dx <= 2; ++dx) {
          const int xx = x + dx, yy = y + dy;
          if (xx >= 0 && yy >= 0 && xx < w && yy < h) mask[static_cast<size_t>(yy) * w + xx] = 255;
        }
    }
}

bool writePgm(const char* path, const std::vector<uint8_t>& y8, int w, int h) {
  FILE* f = std::fopen(path, "wb");
  if (!f) return false;
  std::fprintf(f, "P5\n%d %d\n255\n", w, h);
  std::fwrite(y8.data(), 1, y8.size(), f);
  std::fclose(f);
  return true;
}

bool readPgm(const char* path, std::vector<uint8_t>& y8, int* w, int* h) {
  FILE* f = std::fopen(path, "rb");
  if (!f) return false;
  int maxv = 0;
  if (std::fscanf(f, "P5 %d %d %d", w, h, &maxv) != 3 || maxv != 255) { std::fclose(f); return false; }
  std::fgetc(f);
  y8.resize(static_cast<size_t>(*w) * *h);
  const size_t n = std::fread(y8.data(), 1, y8.size(), f);
  std::fclose(f);
  return n == y8.size();
}

}  // namespace se::qrtest
