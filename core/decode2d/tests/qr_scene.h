// Synthetic QR scene generator shared by the unit tests and the bench (test-only).
#pragma once
#include <random>
#include <string>
#include <vector>

#include "decode2d/tests/qr_synth.h"

namespace se::qrtest {

struct SceneParams {
  int w = 640, h = 360;
  int minVersion = 1, maxVersion = 6;
  int ecLevel = -1;            // -1 = random
  float modPx = 4.0f;          // module size (px); <= 0: random 3..6
  float maxAngle = 3.1416f;    // rotation range
  float tilt = 0.0f;           // perspective foreshortening (0..0.35)
  float motion = 0;            // motion blur length (px)
  float defocus = 0;           // gaussian sigma (px)
  float contrast = 0.75f;      // (light - dark) / 255
  float brightness = 1.0f;     // scales levels (dark scenes)
  float noise = 2.0f;          // gaussian sigma
  float photonK = 0;           // photon noise factor
  int glare = 0;               // 0 none, 1 over a finder, 2 over ~15% of the data area
  float glareFrac = 0.15f;
  float curvature = 0;         // 1/R (1/modules)
};

struct Scene {
  int w = 0, h = 0;
  std::vector<uint8_t> y8, glare;
  std::string text;
  QrSymbol sym;
  qr::Homography modToPix;
};

void makeScene(const SceneParams& p, std::mt19937& rng, Scene* s, float glareAt[2] = nullptr);

}  // namespace se::qrtest
