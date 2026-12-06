// Procedural NEGATIVE frame generator for the false-read soak (docs/07 "Negative set", roadmap P6.4).
// Every frame contains no valid QR / Code 128 symbol. Frames come in short clips (default 30 frames) of one scene
// that drifts slowly with fresh sensor noise per frame, so temporal paths (tracker, fusion) see coherent video.
//
// Kinds: text, texture, fabric, grid, stripes, fake-code128 (real Code 128 bar patterns with a WRONG checksum),
// fake-qr (finders + timing + valid format info + random data; 2-finder and finder-soup variants), mixed (packaging).
// Deterministic: (seed, kind) -> identical clip on every platform (integer RNG, no libm-dependent branching on noise).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace bench {

class Rng {
 public:
  explicit Rng(uint64_t s = 1) { seed(s); }
  void seed(uint64_t s) {
    for (auto& v : s_) { s += 0x9E3779B97F4A7C15ull; uint64_t z = s; z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
      z = (z ^ (z >> 27)) * 0x94D049BB133111EBull; v = z ^ (z >> 31); }
  }
  uint64_t next() {
    uint64_t r = rotl(s_[1] * 5, 7) * 9, t = s_[1] << 17;
    s_[2] ^= s_[0]; s_[3] ^= s_[1]; s_[1] ^= s_[2]; s_[0] ^= s_[3]; s_[2] ^= t; s_[3] = rotl(s_[3], 45);
    return r;
  }
  double uni() { return double(next() >> 11) * (1.0 / 9007199254740992.0); }
  double uni(double a, double b) { return a + (b - a) * uni(); }
  int range(int lo, int hiIncl) { return lo + int(next() % uint64_t(hiIncl - lo + 1)); }
  bool chance(double p) { return uni() < p; }
  double normal();

 private:
  static uint64_t rotl(uint64_t x, int k) { return (x << k) | (x >> (64 - k)); }
  uint64_t s_[4];
};

class NegativeGenerator {
 public:
  enum Kind { Text, Texture, Fabric, Grid, Stripes, FakeCode128, FakeQR, Mixed, kNumKinds };
  static const char* kindName(int k);
  static int kindFromName(const std::string& s);  // -1 if unknown

  NegativeGenerator(int w, int h);
  // Renders the clip's scene (≈ 10–40 ms). `variant` describes what was drawn (for the report / repro).
  void beginClip(uint64_t seed, int kind);
  // Frame t of the current clip into out (w x h, stride w).
  void renderFrame(int t, uint8_t* out);
  const std::string& variant() const { return variant_; }
  // Positive control: fake-code128 gets the CORRECT checksum + stop (must then be readable). Validates the renderer.
  bool positiveControl = false;

 private:
  int w_, h_, tw_, th_, margin_ = 56;
  std::vector<float> tex_, tmp_;  // reflectance 0..1 while painting, then luminance 0..255+
  std::vector<float> gauss_;      // N(0,1) table for per-frame noise
  Rng rng_, frameRng_;
  std::string variant_;
  float ox_ = 0, oy_ = 0, vx_ = 0, vy_ = 0, noise_ = 0, flicker_ = 0;

  void paintValueNoise(int octaves, float baseCell, float contrast, bool binary, float threshold);
  void paintText(float x0, float y0, float x1, float y1, float charH, float angle, float ink);
  void paintFabric();
  void paintGrid();
  void paintStripes();
  void paintBars(const std::vector<int>& widths, float modulePx, float heightPx, float cx, float cy, float angle,
                 float ink, float quietModules);
  void paintMatrix(const std::vector<uint8_t>& m, int dim, float modulePx, float cx, float cy, float angle, float ink,
                   float quietModules);
  void paintFakeCode128();
  void paintFakeQR();
  void paintMixed();
  void finish();  // illumination, glare, blur -> luminance
};

}  // namespace bench
