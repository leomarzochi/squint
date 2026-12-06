#include "decode1d/tests/code128_gen.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "decode1d/code128_tables.h"

namespace se::testgen {

using namespace se::c128;

float Rng::gauss() {
  float u1 = uni(), u2 = uni();
  if (u1 < 1e-7f) u1 = 1e-7f;
  return std::sqrt(-2.f * std::log(u1)) * std::cos(6.2831853f * u2);
}

static bool isDigit(char c) { return c >= '0' && c <= '9'; }

bool encodeCode128(const char* t, int len, bool gs1, std::vector<uint8_t>* codes) {
  codes->clear();
  int set = 0;  // 0 none, 'A','B','C'
  auto digitRun = [&](int i) {
    int r = 0;
    while (i + r < len && isDigit(t[i + r])) ++r;
    return r;
  };
  int i = 0;
  // start
  {
    const int run = digitRun(0);
    if (run >= 4 || (gs1 && run >= 2) || (run == len && run >= 2 && run % 2 == 0)) {
      codes->push_back(kStartC);
      set = 'C';
    } else if (len > 0 && uint8_t(t[0]) < 32 && !(gs1 && t[0] == 29)) {
      codes->push_back(kStartA);
      set = 'A';
    } else {
      codes->push_back(kStartB);
      set = 'B';
    }
    if (gs1) codes->push_back(kFnc1);
  }
  while (i < len) {
    const char ch = t[i];
    if (gs1 && ch == 29) {
      codes->push_back(kFnc1);
      ++i;
      continue;
    }
    const int run = digitRun(i);
    if (set == 'C') {
      if (run >= 2) {
        codes->push_back(uint8_t((t[i] - '0') * 10 + (t[i + 1] - '0')));
        i += 2;
        continue;
      }
      // leave C
      if (uint8_t(ch) < 32) {
        codes->push_back(kCodeA);
        set = 'A';
      } else {
        codes->push_back(kCodeB);
        set = 'B';
      }
      continue;
    }
    if (run >= 6 || (run >= 4 && i + run == len)) {
      if (run % 2 == 1) {  // odd: emit one digit in A/B first
        codes->push_back(uint8_t(ch - 32));
        ++i;
      }
      codes->push_back(kCodeC);
      set = 'C';
      continue;
    }
    const uint8_t c = uint8_t(ch);
    if (c >= 128) return false;
    if (c < 32) {
      if (set != 'A') {
        codes->push_back(kCodeA);
        set = 'A';
      }
      codes->push_back(uint8_t(c + 64));
    } else if (c >= 96) {
      if (set != 'B') {
        codes->push_back(kCodeB);
        set = 'B';
      }
      codes->push_back(uint8_t(c - 32));
    } else {
      codes->push_back(uint8_t(c - 32));
    }
    ++i;
  }
  int sum = (*codes)[0];
  for (size_t k = 1; k < codes->size(); ++k) sum += int(k) * (*codes)[k];
  codes->push_back(uint8_t(sum % 103));
  return true;
}

std::vector<uint8_t> codesToWidths(const std::vector<uint8_t>& codes) {
  std::vector<uint8_t> w;
  for (uint8_t c : codes)
    for (int k = 0; k < 6; ++k) w.push_back(kPatterns[c][k]);
  for (int k = 0; k < 7; ++k) w.push_back(kStopPattern[k]);
  return w;
}

std::vector<char> randomText(uint32_t seed, int minLen, int maxLen) {
  Rng r(seed);
  const int len = minLen + int(r.next() % uint32_t(maxLen - minLen + 1));
  const bool digits = (r.next() % 3) == 0;
  static const char alnum[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-./+ ";
  std::vector<char> t(size_t(len), 0);
  for (int i = 0; i < len; ++i)
    t[size_t(i)] = digits ? char('0' + r.next() % 10) : alnum[r.next() % (sizeof(alnum) - 1)];
  return t;
}

namespace {

void boxBlur(std::vector<float>& v, int L) {
  if (L <= 1) return;
  std::vector<float> o(v.size());
  std::vector<double> pre(v.size() + 1, 0);
  for (size_t i = 0; i < v.size(); ++i) pre[i + 1] = pre[i] + v[i];
  const int h0 = L / 2, h1 = L - h0;
  for (int i = 0; i < int(v.size()); ++i) {
    const int a = std::max(0, i - h0), b = std::min(int(v.size()), i + h1);
    o[size_t(i)] = float((pre[size_t(b)] - pre[size_t(a)]) / (b - a));
  }
  v.swap(o);
}

void gaussBlur(std::vector<float>& v, float sigma) {
  if (sigma <= 0.05f) return;
  const int R = int(std::ceil(3.5f * sigma));
  std::vector<float> k(size_t(2 * R + 1));
  float s = 0;
  for (int j = -R; j <= R; ++j) s += k[size_t(j + R)] = std::exp(-0.5f * j * j / (sigma * sigma));
  for (auto& x : k) x /= s;
  std::vector<float> o(v.size());
  const int n = int(v.size());
  for (int i = 0; i < n; ++i) {
    float a = 0;
    for (int j = -R; j <= R; ++j) a += k[size_t(j + R)] * v[size_t(std::clamp(i + j, 0, n - 1))];
    o[size_t(i)] = a;
  }
  v.swap(o);
}

// Smoothed rectangle profile 1{|v| < h} blurred by a Gaussian sigma.
inline float softBox(float v, float h, float sigma) {
  if (sigma < 0.05f) return std::fabs(v) < h ? 1.f : 0.f;
  const float k = 1.f / (sigma * 1.41421356f);
  return 0.5f * (std::erf((h - v) * k) + std::erf((h + v) * k));
}

}  // namespace

void renderBars(const std::vector<uint8_t>& widths, const RenderParams& p, uint8_t* img, int stride,
                RenderInfo* info) {
  Rng rng(p.seed);
  int totalMod = 0;
  for (uint8_t w : widths) totalMod += w;
  const float m = p.modulePx;
  const float L = totalMod * m;
  const float Hb = p.barHeightPx > 0 ? p.barHeightPx : std::max(40.f, 0.25f * L);
  const float a = p.angleDeg * 3.14159265f / 180.f;
  const float dx = std::cos(a), dy = std::sin(a), bx = -dy, by = dx;
  // code start (u=0 at first bar edge, v=0 center line)
  const float ox = p.cx - dx * L * 0.5f, oy = p.cy - dy * L * 0.5f;
  const float labelPad = (p.quietModules + 3.f) * m;
  const float labelVH = 0.5f * Hb + 6.f * m;
  const float blurPad = 4.f * p.defocusSigma + p.motionLen + 4.f;
  // fine u table
  constexpr int R = 8;  // table samples per px
  const float uA = -labelPad - blurPad - 2.f, uB = L + labelPad + blurPad + 2.f;
  const int nT = int((uB - uA) * R) + 1;
  std::vector<float> bars(size_t(nT), 0.f), label(size_t(nT), 0.f);
  {
    float x = 0;
    for (size_t k = 0; k < widths.size(); ++k) {
      const float x1 = x + widths[k] * m;
      if (k % 2 == 0) {
        const float s = x - 0.5f * p.inkSpreadPx, e = x1 + 0.5f * p.inkSpreadPx;
        for (int i = std::max(0, int((s - uA) * R)); i < nT && uA + (i + 0.5f) / R < e; ++i)
          if (uA + (i + 0.5f) / R >= s) bars[size_t(i)] = 1.f;
      }
      x = x1;
    }
    for (int i = 0; i < nT; ++i) {
      const float u = uA + (i + 0.5f) / R;
      label[size_t(i)] = (u > -labelPad && u < L + labelPad) ? 1.f : 0.f;
    }
    boxBlur(bars, int(std::lround(p.motionLen * R)));
    boxBlur(label, int(std::lround(p.motionLen * R)));
    gaussBlur(bars, p.defocusSigma * R);
    gaussBlur(label, p.defocusSigma * R);
  }
  auto tab = [&](const std::vector<float>& t, float u) {
    const float f = (u - uA) * R - 0.5f;
    if (f <= 0) return t[0];
    const int i = int(f);
    if (i >= nT - 1) return t[size_t(nT - 1)];
    const float w = f - i;
    return t[size_t(i)] * (1 - w) + t[size_t(i + 1)] * w;
  };
  // glare
  // round blob whose area is glareFrac of the code area: radius = sqrt(frac * L * Hb / pi)
  const float gR = std::sqrt(p.glareFrac * L * Hb / 3.14159265f) / 0.91f;  // saturates for r < ~0.91 gR
  const float gU = p.glarePos * L, gV = p.glareV * Hb, gA = gR, gB = gR;
  // bounding box of the label (+blur)
  float xmin = 1e9f, xmax = -1e9f, ymin = 1e9f, ymax = -1e9f;
  for (int k = 0; k < 4; ++k) {
    const float u = (k & 1) ? uB : uA, v = (k & 2) ? (labelVH + blurPad) : -(labelVH + blurPad);
    const float x = ox + dx * u + bx * v, y = oy + dy * u + by * v;
    xmin = std::min(xmin, x), xmax = std::max(xmax, x), ymin = std::min(ymin, y), ymax = std::max(ymax, y);
  }
  const int X0 = std::max(0, int(xmin) - 1), X1 = std::min(p.W - 1, int(xmax) + 1);
  const int Y0 = std::max(0, int(ymin) - 1), Y1 = std::min(p.H - 1, int(ymax) + 1);
  constexpr int SS = 3;
  for (int y = 0; y < p.H; ++y) {
    uint8_t* row = img + size_t(y) * stride;
    for (int x = 0; x < p.W; ++x) {
      const float shade = 1.f + p.shading * (float(x) / p.W - 0.5f);
      float val;
      if (x < X0 || x > X1 || y < Y0 || y > Y1) {
        val = p.background;
      } else {
        float acc = 0;
        for (int sy = 0; sy < SS; ++sy)
          for (int sx = 0; sx < SS; ++sx) {
            const float px = x - 0.5f + (sx + 0.5f) / SS, py = y - 0.5f + (sy + 0.5f) / SS;
            const float rx = px - ox, ry = py - oy;
            const float u = rx * dx + ry * dy, v = rx * bx + ry * by;
            const float lab = tab(label, u) * softBox(v, labelVH, p.defocusSigma);
            const float bar = tab(bars, u) * softBox(v, 0.5f * Hb, p.defocusSigma);
            float I = p.background + lab * (p.paper - p.background) - bar * (p.paper - p.ink);
            if (p.glare) {
              const float gu = (u - gU) / gA, gv = (v - gV) / gB;
              const float g = std::exp(-(gu * gu * gu * gu) - (gv * gv * gv * gv));
              I = I + (300.f - I) * g;
            }
            acc += I;
          }
        val = acc / (SS * SS);
      }
      val *= shade;
      val += p.noiseSigma * rng.gauss();
      row[x] = uint8_t(std::clamp(int(std::lround(val)), 0, 255));
    }
  }
  if (info) {
    const float h = 0.5f * Hb;
    const float us[4] = {0, L, L, 0}, vs[4] = {-h, -h, h, h};
    for (int k = 0; k < 4; ++k) {
      info->quad.p[k].x = ox + dx * us[k] + bx * vs[k];
      info->quad.p[k].y = oy + dy * us[k] + by * vs[k];
    }
    info->angleRad = a;
    info->lengthPx = L;
    info->heightPx = Hb;
  }
}

Quad renderNegative(int kind, uint32_t seed, int W, int H, uint8_t* img, int stride) {
  Rng r(seed * 7919u + 13u);
  Quad q{};
  if (kind == 2) {
    // random bar pattern with quiet zones, rendered like a real code
    std::vector<uint8_t> w;
    const int ne = 21 + 2 * int(r.next() % 30);
    for (int i = 0; i < ne; ++i) w.push_back(uint8_t(1 + r.next() % 4));
    RenderParams p;
    p.W = W, p.H = H;
    p.modulePx = r.uni(1.3f, 4.f);
    p.angleDeg = r.uni(0.f, 180.f);
    p.cx = W * r.uni(0.35f, 0.65f), p.cy = H * r.uni(0.35f, 0.65f);
    p.defocusSigma = r.uni() < 0.5f ? 0.f : r.uni(0.f, 2.f);
    p.noiseSigma = r.uni(0.5f, 8.f);
    p.ink = r.uni(10.f, 120.f);
    p.paper = std::min(250.f, p.ink + r.uni(20.f, 200.f));
    p.seed = seed;
    RenderInfo info;
    renderBars(w, p, img, stride, &info);
    return info.quad;
  }
  // background
  const float bg = r.uni(40.f, 220.f);
  const float noise = r.uni(1.f, 14.f);
  std::vector<float> f(size_t(W) * H, bg);
  if (kind == 0) {
    // smooth random blobs + noise
    const int nb = 5 + int(r.next() % 20);
    for (int b = 0; b < nb; ++b) {
      const float cx = r.uni(0, W), cy = r.uni(0, H), rad = r.uni(10, 200), amp = r.uni(-80, 80);
      for (int y = std::max(0, int(cy - 2 * rad)); y < std::min(H, int(cy + 2 * rad)); ++y)
        for (int x = std::max(0, int(cx - 2 * rad)); x < std::min(W, int(cx + 2 * rad)); ++x) {
          const float d2 = ((x - cx) * (x - cx) + (y - cy) * (y - cy)) / (rad * rad);
          f[size_t(y) * W + x] += amp * std::exp(-d2);
        }
    }
  } else if (kind == 1) {
    // text-like: lines of glyphs made of vertical/horizontal strokes
    const float ink = bg > 128 ? bg - r.uni(60, 150) : bg + r.uni(60, 150);
    const int lines = 3 + int(r.next() % 10);
    for (int l = 0; l < lines; ++l) {
      const int gh = 8 + int(r.next() % 18);
      const int y0 = int(r.uni(0, float(H - gh - 1)));
      int x = int(r.uni(0, W / 3.f));
      const int xEnd = std::min(W - 1, x + int(r.uni(150.f, float(W))));
      while (x < xEnd) {
        const int gw = gh / 2 + int(r.next() % uint32_t(gh));
        const int strokes = 1 + int(r.next() % 3);
        const int sw = 1 + int(r.next() % 3);
        for (int s = 0; s < strokes; ++s) {
          const int sx = x + int(r.next() % uint32_t(std::max(1, gw - sw)));
          for (int y = y0; y < y0 + gh; ++y)
            for (int k = 0; k < sw && sx + k < W; ++k) f[size_t(y) * W + sx + k] = ink;
        }
        if (r.next() % 2) {  // horizontal stroke
          const int yy = y0 + int(r.next() % uint32_t(gh));
          for (int k = 0; k < gw && x + k < W; ++k)
            for (int t = 0; t < sw; ++t) f[size_t(std::min(H - 1, yy + t)) * W + x + k] = ink;
        }
        x += gw + 2 + int(r.next() % 5) + (r.next() % 6 == 0 ? gh : 0);
      }
    }
  } else {
    // gratings: periodic or quasi-periodic stripes in an oriented rectangle
    const float a = r.uni(0.f, 3.14159f);
    const float dx = std::cos(a), dy = std::sin(a);
    const float period = r.uni(2.f, 14.f), duty = r.uni(0.2f, 0.8f), jitter = r.uni(0.f, 0.3f);
    const float cx = W * r.uni(0.3f, 0.7f), cy = H * r.uni(0.3f, 0.7f);
    const float hl = r.uni(60.f, 400.f), hh = r.uni(20.f, 150.f);
    const float amp = r.uni(30.f, 150.f) * (bg > 128 ? -1.f : 1.f);
    for (int y = 0; y < H; ++y)
      for (int x = 0; x < W; ++x) {
        const float u = (x - cx) * dx + (y - cy) * dy, v = -(x - cx) * dy + (y - cy) * dx;
        if (std::fabs(u) > hl || std::fabs(v) > hh) continue;
        float ph = u / period;
        ph += jitter * std::sin(ph * 0.37f);
        const float fr = ph - std::floor(ph);
        if (fr < duty) f[size_t(y) * W + x] += amp;
      }
    const float us[4] = {-hl, hl, hl, -hl}, vs[4] = {-hh, -hh, hh, hh};
    for (int k = 0; k < 4; ++k) {
      q.p[k].x = cx + dx * us[k] - dy * vs[k];
      q.p[k].y = cy + dy * us[k] + dx * vs[k];
    }
  }
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x)
      img[size_t(y) * stride + x] =
          uint8_t(std::clamp(int(std::lround(f[size_t(y) * W + x] + noise * r.gauss())), 0, 255));
  return q;
}

}  // namespace se::testgen
