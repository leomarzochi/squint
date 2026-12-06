// Test-only Code 128 encoder + synthetic frame renderer (blur, contrast, noise, glare, rotation)
// and negative-image generator. Heap use is fine here (test code).
#pragma once
#include <cstdint>
#include <vector>

#include "common/types.h"

namespace se::testgen {

// Encodes text into code values (start, data..., checksum). '\x1d' in GS1 mode = FNC1.
// Returns false if a character cannot be encoded.
bool encodeCode128(const char* text, int len, bool gs1, std::vector<uint8_t>* codes);
// Widths (modules) of the whole symbol: 6 per code value + 7 for stop (incl. termination bar).
std::vector<uint8_t> codesToWidths(const std::vector<uint8_t>& codes);

struct RenderParams {
  int W = 1280, H = 720;
  float modulePx = 2.f;
  float angleDeg = 0.f;
  float cx = 640.f, cy = 360.f;   // code center
  float barHeightPx = 0.f;        // 0 = auto: max(40, 0.25 * length)
  float quietModules = 10.f;
  float paper = 210.f, ink = 35.f, background = 120.f;
  float defocusSigma = 0.f;       // Gaussian blur sigma (px)
  float motionLen = 0.f;          // box blur along the scan direction (px)
  float noiseSigma = 1.f;
  float inkSpreadPx = 0.f;        // bars wider by this amount
  float shading = 0.f;            // linear illumination gradient (fraction, across x)
  bool glare = false;
  float glareFrac = 0.2f;         // saturated round blob, fraction of the code AREA
  float glarePos = 0.5f;          // center of the glare along the code (0..1)
  float glareV = 0.f;             // blob center offset across the bars, fraction of the bar height
  uint32_t seed = 1;
};

struct RenderInfo {
  Quad quad;          // bars only (no quiet zone), p0->p1 along the reading direction
  float angleRad = 0;
  float lengthPx = 0, heightPx = 0;
};

// Renders into img (W x H, stride >= W).
void renderBars(const std::vector<uint8_t>& widths, const RenderParams& p, uint8_t* img, int stride,
                RenderInfo* info);

// Negative images: kind 0 = noise fields, 1 = text-like strokes, 2 = random bar patterns,
// 3 = periodic stripes/gratings. Returns a quad around the stripe structure for kinds 2/3 (else zero quad).
Quad renderNegative(int kind, uint32_t seed, int W, int H, uint8_t* img, int stride);

// Random payload (6..maxLen chars), alphanumeric or digits-only.
std::vector<char> randomText(uint32_t seed, int minLen = 6, int maxLen = 16);

struct Rng {
  uint64_t s;
  explicit Rng(uint64_t seed) : s(seed * 0x9E3779B97F4A7C15ull + 1) {}
  uint32_t next() {
    s ^= s << 13;
    s ^= s >> 7;
    s ^= s << 17;
    return uint32_t(s >> 11);
  }
  float uni() { return (next() & 0xFFFFFF) / float(0x1000000); }
  float uni(float a, float b) { return a + (b - a) * uni(); }
  float gauss();
};

}  // namespace se::testgen
