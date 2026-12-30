// Internal: the engine state behind the C ABI and the per-frame pipeline (docs/02 per-frame
// sequence). Only core/api includes this.
#pragma once
#include <cstddef>
#include <cstdint>

#include "api/api.h"
#include "common/types.h"
#include "decode1d/code128.h"
#include "mem/arena.h"
#include "sched/scheduler.h"
#include "track/tracker.h"

namespace se::pipe {

// Cascade steps (docs/04 §7). Each step is one atomic unit of work (<= ~3 ms target); its docs
// level is kStepLevel[step] (capped by the tier / adaptive max level).
enum Step : int8_t {
  // Code 128 (decode1d)
  kC0Raw = 0,     // L0 edge reader on the frame
  kC1Blur,        // L1 model-based heavy-blur stage (skip rule, see pipeline.cpp)
  kC2Stretch,     // percentile stretch / gamma on the ROI crop -> L0
  kC3Clahe,       // CLAHE-lite crop -> L0
  kC4Sauvola,     // Sauvola crop -> L0
  kC5Upsample,    // 2x bicubic crop (small modules) -> L0
  kC6Deblur,      // Wiener (motion along the scan) / Gaussian deblur on a rotated crop -> L0 (+L1 still)
  kC7Temporal,    // temporal denoise over the frame history -> L0
  // QR (decode2d)
  kQ0Raw,         // effort 0 on the frame (+ fusion accumulate / try)
  kQ1Effort1,     // effort 1 on the frame
  kQ2Stretch,     // stretch / gamma crop -> effort 0
  kQ3Clahe,       // CLAHE crop -> effort 0
  kQ4Sauvola20,   // Sauvola k = 0.2 / 0.34 / 0.5 crops -> effort 0
  kQ4Sauvola34,
  kQ4Sauvola50,
  kQ5Upsample,    // 2x bicubic crop -> effort 1
  kQ6Deblur,      // Wiener / Gaussian deblur crop -> effort 1
  kQ7Temporal,    // temporal denoise crop -> effort 0
  kQMlQuad,       // effort 2 on an ML-only quad (no finder)
  // shared
  kZxingRoi,      // vanilla zxing restricted to the candidate ROI (safety net)
  kStepCount
};
extern const int8_t kStepLevel[kStepCount];
extern const char* const kStepName[kStepCount];

// se_result.source values
enum Source : int32_t { kSrcRaw = 0, kSrcCrop = 1, kSrcFusion = 2, kSrcTemporal = 3, kSrcZxingRoi = 4, kSrcZxingFull = 5 };

constexpr int kMaxCands = 24;
constexpr int kMaxItems = 16;
constexpr int kMaxSteps = 16;

struct Item {
  Candidate c;
  int track = -1;
  int cls = 1;          // 0 = tracker fast path, 1 = candidates
  bool fromMl = false;  // ML-only evidence
  bool first = false;   // front of the queue (Track::qrFirst)
  bool fullQr = false;  // from the whole-frame QR finder (localize phase 6)
  bool fromFallback = false;  // full-res fallback localizer candidate (phase 3/4)
  int8_t steps[kMaxSteps];
  int nSteps = 0;
  int c128LinesTried = -1;  // from the L0 attempt this frame (skip rule for L1)
  float c128L1Worth = 1.f;  // estimateLevel1Worth of the L0 attempt this frame (1 = unknown: allow)
  int c128Anchored = -1;    // L0 longest anchored partial (symbols); -1 = L0 not run
  float c128EdgeDensity = 0;  // L0 line-0 edge density (inverted-polarity gate)
  float c128Module = 0;       // L0 line-0 measured module, full-res px (0 = not measured)
  bool decoded = false;
  bool qrSoftAdded = false;
  bool qrMeshTried = false;  // the QR warp-mesh fallback already ran for this item this frame
};

// Live 2-frame confirmation of weak Code 128 reads (confidence < kWeakConf): the same text on the
// same track (or both untracked) within kWeakFrames earlier frames (status/J.md, soak false reads).
constexpr float kWeakConf = 0.7f;
constexpr int kWeakSlots = 4;
constexpr uint32_t kWeakFrames = 2;
struct WeakRead {
  uint32_t seq = 0;  // 0 = empty
  int32_t trackId = -1;
  int32_t len = 0;
  char text[kMaxTextBytes];
};

// Chunked Code 128 level 1 (decode1d Code128Resume), one slot per tracker slot: progress saved when
// the deadline cut the model-based stage, continued on the same track within kC1ResumeFrames frames.
constexpr uint32_t kC1ResumeFrames = 15;  // ~0.5 s at 30 fps; the track keeps the code identity
struct C1Resume {
  int32_t trackId = -1;
  uint32_t seq = 0;  // frame of the last level-1 call
  Code128Resume rs;
};

// Cross-frame Code 128 symbol votes (decode1d Code128Accum), one slot per tracker slot (agent W).
struct C128Acc {
  int32_t trackId = -1;
  uint32_t seq = 0;  // frame of the last update
  Code128Accum acc;
};

namespace detail {
// Test-only: > 0 makes every chunked level-1 call suspend after this many timeUp polls (on top of the
// deadline), so tests can force chunking independently of machine speed / load.
extern int g_c1TestPolls;
}  // namespace detail

}  // namespace se::pipe

struct se_engine {
  se_config cfg;
  // frames: slot `writeSlot` is the JS write buffer, the history ring holds the last processed ones
  se::FramePool frames;
  int writeSlot = -1;
  se::FrameHistory history;
  int fw = 0, fh = 0;
  uint8_t* rgba = nullptr;
  size_t rgbaCap = 0;
  se::Arena arena;
  float pendingIngestMs = 0;
  // pipeline state
  se::Scheduler sched;
  se::CostModel cost;
  se::Adaptive adaptive;
  se::TierConfig tier;
  se::Tracker tracker;
  se::Confirmer confirmer;
  uint32_t seq = 0;            // processed live frames
  se::pipe::WeakRead weak[se::pipe::kWeakSlots];
  se::pipe::C1Resume c1Resume[se::Tracker::kMaxTracks];
  se::pipe::C128Acc c128Acc[se::Tracker::kMaxTracks];
  int roiKey[4] = {0, 0, 0, 0};  // ROI of the tracker state (pipeline coords), reset on change
  float stepCost[se::pipe::kStepCount];
  double zxingFullLastTs = -1e18;
  // per-frame scratch tables
  se::pipe::Item items[se::pipe::kMaxItems];
  int nItems = 0;
  se::DecodeResult scratchResults[SE_MAX_RESULTS];
  uint32_t scratchFlags[SE_MAX_RESULTS];
  se_result results[SE_MAX_RESULTS];
  int resultCount = 0;
  struct se_telemetry tel;
};

namespace se::pipe {
// Initializes the pipeline state (after cfg / frames / arena). Returns false on failure.
bool init(se_engine* e);
// Applies a new config (tier change, ROI change resets the tracker).
void configChanged(se_engine* e);
// Runs the pipeline on `frame` (the ROI view of the current write slot, offset ox/oy in the full
// frame). still = se_decode_image (no deadline, full cascade, no tracker / cool-down state).
// Writes e->results / e->resultCount and the telemetry fields it owns. Returns the result count.
int run(se_engine* e, const ImageView& frame, int ox, int oy, double tsMs, double budgetMs, bool still);
// Normalized sharpness (0..1) from the variance of the Laplacian on the 1/4 downsample.
float normalizeSharpness(float lapVar);
}  // namespace se::pipe
