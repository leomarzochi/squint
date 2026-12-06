#include "decode2d/tests/qr_scene.h"

#include <algorithm>
#include <cmath>

#include "decode2d/qr_tables.h"

namespace se::qrtest {

void makeScene(const SceneParams& p, std::mt19937& rng, Scene* s, float glareAt[2]) {
  std::uniform_real_distribution<float> U(0, 1);
  const int v = p.minVersion + static_cast<int>(rng() % (p.maxVersion - p.minVersion + 1));
  const int ecRnd = static_cast<int>(rng() % 4);
  const int ec = p.ecLevel >= 0 ? p.ecLevel : ecRnd;
  const qr::QrEcGroup& g = qr::versionInfo(v).ec[ec];
  const int cap = g.g1count * g.g1data + g.g2count * g.g2data - (v < 10 ? 2 : 3);
  const int len = std::max(1, static_cast<int>(cap * (0.4f + 0.6f * U(rng))));
  static const char kAlpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-._~:/?#=&";
  s->text.clear();
  for (int i = 0; i < len; ++i) s->text.push_back(kAlpha[rng() % (sizeof(kAlpha) - 1)]);
  encodeQR(s->text, ec, v, static_cast<int>(rng() % 8), &s->sym);
  const int dim = s->sym.dim;

  s->w = p.w;
  s->h = p.h;
  const float mod = p.modPx > 0 ? p.modPx : 3.0f + 3.0f * U(rng);
  const float light = p.brightness * (128 + p.contrast * 127.5f);
  const float dark = p.brightness * (128 - p.contrast * 127.5f);
  Img img{p.w, p.h, std::vector<float>(static_cast<size_t>(p.w) * p.h)};
  fillBackground(img, rng, p.brightness * 40, p.brightness * 220, 40);

  // placement that keeps the code (with 2 modules of quiet zone) inside the frame
  qr::Homography H;
  float angle = (U(rng) * 2 - 1) * p.maxAngle;
  for (int tries = 0; tries < 40; ++tries) {
    const float tx = (U(rng) * 2 - 1) * p.tilt, ty = (U(rng) * 2 - 1) * p.tilt;
    const float cx = p.w * (0.25f + 0.5f * U(rng)), cy = p.h * (0.3f + 0.4f * U(rng));
    H = placeSymbol(dim, mod, cx, cy, angle, tx, ty);
    bool ok = true;
    for (float u : {-2.0f, dim + 2.0f})
      for (float vv : {-2.0f, dim + 2.0f}) {
        double x, y;
        H.map(u, vv, &x, &y);
        if (x < 1 || y < 1 || x > p.w - 2 || y > p.h - 2) ok = false;
      }
    if (ok) break;
    if (tries > 20) angle *= 0.5f;
    if (tries == 39) H = placeSymbol(dim, mod, p.w * 0.5f, p.h * 0.5f, 0, 0, 0);
  }
  s->modToPix = H;
  RenderParams rp;
  rp.modToPix = H;
  rp.dark = dark;
  rp.light = light;
  rp.curvature = p.curvature;
  renderQR(s->sym, rp, img);

  if (p.glare) {
    float gu, gv, rmod;
    if (glareAt) {
      gu = glareAt[0];
      gv = glareAt[1];
      rmod = std::sqrt(p.glareFrac * dim * dim / 3.14159f);
    } else if (p.glare == 1) {
      const int which = static_cast<int>(rng() % 3);
      gu = which == 1 ? dim - 3.5f : 3.5f;
      gv = which == 2 ? dim - 3.5f : 3.5f;
      rmod = 4.0f;
    } else {
      rmod = std::sqrt(p.glareFrac * dim * dim / 3.14159f);
      gu = dim * (0.4f + 0.3f * U(rng));
      gv = dim * (0.4f + 0.3f * U(rng));
    }
    double gx, gy;
    H.map(gu, gv, &gx, &gy);
    addGlare(img, static_cast<float>(gx), static_cast<float>(gy), rmod * mod, 400.0f);
  }
  if (p.defocus > 0) gaussianBlur(img, p.defocus);
  if (p.motion > 0) motionBlur(img, p.motion, U(rng) * 3.14159f);
  addNoise(img, rng, p.noise, p.photonK);
  toY8(img, s->y8);
  glareMask(s->y8, s->w, s->h, s->glare);
}

}  // namespace se::qrtest
