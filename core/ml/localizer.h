// ML localizer (docs/05-ml-localizer.md): int8 CNN on a 160x120 Y8 frame -> se::Candidate[].
// No heap allocation: all activations live in a caller-provided scratch buffer.
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"

namespace se::ml {

constexpr int kInW = 160, kInH = 120;
constexpr int kGridW = 20, kGridH = 15, kStride = 8, kHeadC = 8;  // head is padded 5 -> 8 channels

struct LocalizerParams {
  float cellThreshold = 0.25f; // code probability (1 - p_none) to keep a cell
  float minScore = 0.0f;       // drop components whose mean code probability is below this
  // False-positive filter (agent K): logistic calibration of component features (mean / peak code
  // probability, size, kind purity, kind probability, aspect, orientation magnitude / coherence),
  // fitted on ml/data/val_syn. Components with calibrated P(code) < minCalibrated are dropped;
  // components with fewer than calibMinCells cells are exempt. 0 = off (plain-constructed params).
  float minCalibrated = 0.0f;
  int calibMinCells = 0;
};

// Default operating point (from weights_vN.h): tuned on ml/data/val_syn for <= 0.5 FP/frame, see status/F.md.
LocalizerParams defaultLocalizerParams();

// Bytes of scratch needed by runLocalizer / runLocalizerGraph (includes 64-byte alignment slack).
size_t localizerScratchBytes();

// Runs the CNN + post-processing. `in160x120` must be exactly 160x120 (use resizeTo160x120 otherwise).
// Candidates are mapped to full resolution with (x*scaleToFullX, y*scaleToFullY), sorted by score.
// Returns the number of candidates written (<= maxOut), or -1 on invalid arguments / scratch too small.
int runLocalizer(const se::ImageView& in160x120, float scaleToFullX, float scaleToFullY, se::Candidate* out,
                 int maxOut, uint8_t* scratch, size_t scratchBytes);
int runLocalizer(const se::ImageView& in160x120, float scaleToFullX, float scaleToFullY, se::Candidate* out,
                 int maxOut, uint8_t* scratch, size_t scratchBytes, const LocalizerParams& params);

// CNN only: writes the int32 head [kGridH][kGridW][kHeadC] (bit-exact with reference_infer.py).
// forceScalar selects the scalar reference kernels even in SIMD builds (parity tests).
se::Status runLocalizerGraph(const se::ImageView& in160x120, int32_t* headOut, uint8_t* scratch, size_t scratchBytes,
                             bool forceScalar = false);

// Calibrated P(code) of one component (the minCalibrated filter); exposed for tests.
float calibratedCodeProb(float score, float peak, int cells, float kindFrac, float kindProb, float aspect, float orientMag,
                         float orientCoh, bool is2D);
// Post-processing only (heatmap -> candidates), from the int32 head.
int localizerPostprocess(const int32_t* head, float scaleToFullX, float scaleToFullY, se::Candidate* out, int maxOut,
                         const LocalizerParams& params);

// Area-average resize of any Y8 frame to 160x120 (dst must be 160x120, stride >= 160).
// NOTE: duplicates what frame ops (another module) may provide later; kept local so core/ml is standalone.
void resizeTo160x120(const se::ImageView& src, se::ImageView dst);

// Version of the active localizer weights (model.h: SE_ML_MODEL_VERSION).
int modelVersion();

}  // namespace se::ml
