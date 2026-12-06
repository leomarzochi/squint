// Test/bench harness for the 1D path: downsample, noise estimate, glare mask, localizer + reader
// pipeline, zxing baseline, and the hard-condition catalogue. Test-only (heap use is fine).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

#include "common/types.h"
#include "decode1d/code128.h"
#include "decode1d/tests/code128_gen.h"
#include "localize/linear1d.h"

namespace se::testh {

struct Frame {
  int w = 0, h = 0;
  std::vector<uint8_t> px;
  ImageView view() { return ImageView{px.data(), w, h, w}; }
};

void downsample2x(const ImageView& full, Frame* small);
float estimateNoise(const ImageView& img);            // Immerkaer
void makeGlareMask(const ImageView& img, std::vector<uint8_t>* mask);  // Y >= 245 dilated by 2 px

struct Pipeline {
  Code128Options opt;
  std::vector<uint8_t> locScratch, decScratch;
  Frame small;
  int maxCandidates = 4;
  int cascadeMax = 1;  // runCandidate tries levels opt.level..cascadeMax
  int minLocalizeWidth = 0;  // > 0: if the 1/2-res candidates fail and that image is narrower, localize at full res
  // timings of the last call (ms)
  double tLocalize = 0, tDecode = 0;
  int lastCandidates = 0;
  // Full frame: localize on the 1/2 downsample, decode the top candidates. Returns true on a read.
  bool runE2E(const ImageView& full, const uint8_t* mask, std::string* text, Code128Info* info = nullptr);
  // Decoder only, with a given candidate.
  bool runCandidate(const ImageView& full, const Candidate& c, const uint8_t* mask, std::string* text,
                    Code128Info* info = nullptr);
};

// zxing-cpp baseline (Code128 only, tryHarder + tryRotate). Returns true if any Code128 was read.
bool zxingRead(const ImageView& full, std::string* text);

Candidate candidateFromRender(const testgen::RenderInfo& ri, float modulePx);

struct Condition {
  const char* name;
  bool hard;
  void (*apply)(testgen::RenderParams& p, testgen::Rng& r);
};
const std::vector<Condition>& conditions();

struct RateRow {
  std::string name;
  bool hard = false;
  int n = 0;
  int okGT = 0, okE2E = 0, okZX = 0;
  int wrong = 0;  // decoded but wrong text (false reads on positives)
  double msLoc = 0, msDec = 0;
};

// Renders `n` images of a condition and measures (seeded, deterministic).
RateRow runCondition(const Condition& c, int n, uint32_t seedBase, Pipeline& pl, bool withZxing);

double nowMs();

bool readPGM(const char* path, Frame* f);
bool writePGM(const char* path, const uint8_t* px, int w, int h, int stride);

}  // namespace se::testh
