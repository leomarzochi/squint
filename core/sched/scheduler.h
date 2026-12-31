// Per-frame scheduler (docs/06 "Scheduler", docs/02 per-frame sequence): deadline, stage cost model,
// priority queue of cascade work items, adaptive degradation and the tier configuration.
// No heap allocation: everything is fixed-size and lives inside the engine.
#pragma once
#include <cstdint>

namespace se {

// Monotonic clock in ms (emscripten_get_now in WASM, steady_clock natively).
double schedNowMs();

// ---- Tier configuration (docs/03 "Device tiering", docs/00: N = 3 on tier-low) ---------------
struct TierConfig {
  int tier = 2;           // 1 low, 2 mid, 3 high
  int nCandidates = 4;    // top-N candidates decoded per frame (3 / 4 / 6)
  int maxLevel = 6;       // docs/04 §7 cascade level cap (4 / 6 / 6)
  double budgetMs = 33;   // used when the caller passes budget_ms <= 0 in live mode
};
// tier: 1 low, 2 mid, 3 high; anything else (0 = auto) -> mid.
TierConfig tierConfig(int tier);

// ---- Live budget shaping (agent K) --------------------------------------------------------------
// Blurry or repeatedly failing frames would spend the whole 60-100 ms budget of slower devices, so the camera would
// run at ~10 fps exactly when the user is moving. The policy caps those frames to `capMs`; the unfinished
// cascade resumes on the next (fresh) frame through the tracker's resume position (carry-over).
struct BudgetPolicy {
  float blurSharp = 0.25f;  // normalized sharpness (0..1) below which a frame counts as blurry
  double capMs = 33.0;      // soft budget of a blurry / failing frame (never above the caller's budget, fits 20 fps); 0 = no cap and
                            // no load adaptation (deterministic runs)
  double capShare = 0.4;    // the cap is at least this share of the caller's budget: slow devices get longer budgets
  int failStreak = 2;       // frames in a row that hit the deadline without a read -> cap sharp frames too
  int fullEvery = 0;        // in a capped run, every Nth frame gets the full budget; 0 = never (best on clips)
};

// ---- Deadline ---------------------------------------------------------------------------------
class Scheduler {
 public:
  // budgetMs <= 0 -> no deadline (still images / se_decode_image).
  void begin(double budgetMs) { beginAt(schedNowMs(), budgetMs); }
  void beginAt(double startMs, double budgetMs);
  bool hasDeadline() const { return deadline_ > 0; }
  double startMs() const { return start_; }
  double elapsed() const { return schedNowMs() - start_; }
  // ms left until the deadline (1e9 without a deadline). Can be negative once expired.
  double timeLeft() const;
  bool expired() const { return timeLeft() <= 0; }
  // Non-interruptible work estimated at estMs fits before the deadline.
  bool canAfford(double estMs) const { return timeLeft() >= estMs; }
  // C-style hook for the modules (Code128Options::timeUp, QrOptions::timeUp): ctx = Scheduler*.
  static bool timeUp(void* ctx);

  // Moves the deadline earlier to start + budgetMs (never later). No-op without a deadline.
  void capBudget(double budgetMs);
  // Live mode, once the frame statistics are known: applies the BudgetPolicy cap. Returns true if
  // the frame was capped. No-op (false) without a deadline (still images).
  bool shapeBudget(float sharp01);
  // Live mode, after the frame: feeds the failure streak (read = something emitted or suppressed).
  void endFrame(bool read, bool deadlineHit);
  // Code 128 level 1 (heavy-blur model, 3-8 ms, interruptible): run it when the level-0 attempt says
  // it is worth it (decode1d estimateLevel1Worth, 0..1), or when there is plenty of time left.
  bool allowC128Level1(float worth, double estMs) const;
  void setPolicy(const BudgetPolicy& p) { policy_ = p; }
  const BudgetPolicy& policy() const { return policy_; }
  bool capped() const { return capped_; }
  int failStreak() const { return streak_; }

 private:
  double start_ = 0;
  double deadline_ = 0;  // absolute ms; 0 = none
  BudgetPolicy policy_;
  int streak_ = 0;        // consecutive live frames with a deadline hit and no read
  int cappedRun_ = 0;     // consecutive capped frames
  bool capped_ = false;
};

// ---- Stage cost model --------------------------------------------------------------------------
// EMA of measured costs of non-interruptible stages, so the scheduler can skip a stage that would
// overrun the deadline. Costs are per call, normalized by a size unit (pixels, or 1).
enum class Stage : int32_t {
  Ml = 0,         // CNN 160x120 (per call)
  LocLinear,      // localizeLinear (per kpx of input)
  LocQr,          // localizeQR (per kpx of input)
  ZxingRoi,       // zxing on an ROI crop (per kpx)
  ZxingFull,      // zxing full frame (per kpx)
  Glare,          // full-frame glare mask (per kpx)
  Preprocess,     // one ROI preprocess op (per kpx)
  Count
};
class CostModel {
 public:
  CostModel();
  // Measured `ms` for `units` (kpx or 1).
  void update(Stage s, double ms, double units = 1.0);
  double estimate(Stage s, double units = 1.0) const;
  void seed(Stage s, double msPerUnit) { perUnit_[static_cast<int>(s)] = static_cast<float>(msPerUnit); }

 private:
  float perUnit_[static_cast<int>(Stage::Count)];
};

// ---- Work queue --------------------------------------------------------------------------------
// One (item, cascade step) pair. Lower priority value runs first:
//   priority = cls * 100 + level * 10 + (1 - score)      cls 0 = tracker fast path, 1 = candidates
struct WorkItem {
  float priority = 0;
  int16_t item = 0;   // index into the frame's item table
  int16_t pos = 0;    // position in the item's step list
};
inline float workPriority(int cls, int level, float score) {
  const float s = score < 0 ? 0.f : (score > 1 ? 1.f : score);
  return static_cast<float>(cls * 100 + level * 10) + (1.f - s);
}

class WorkQueue {
 public:
  static constexpr int kCapacity = 128;
  void clear() { n_ = 0; seq_ = 0; }
  bool push(const WorkItem& w);  // false if full
  bool pop(WorkItem* out);       // smallest priority first; FIFO among equal priorities
  int size() const { return n_; }
  bool empty() const { return n_ == 0; }
  // Read access to the pending items (heap order), e.g. to store resumable state at the deadline.
  const WorkItem& at(int i) const { return heap_[i].w; }

 private:
  struct Entry { WorkItem w; uint32_t seq; };
  static bool less(const Entry& a, const Entry& b) {
    return a.w.priority < b.w.priority || (a.w.priority == b.w.priority && a.seq < b.seq);
  }
  Entry heap_[kCapacity];
  int n_ = 0;
  uint32_t seq_ = 0;
};

// ---- Adaptive degradation (docs/06) ------------------------------------------------------------
// Mean engine time per frame above 1/12 s for 2 s -> shrink the max cascade level and N by one step;
// below 1/20 s for 2 s -> grow back by one step, up to the tier configuration.
class Adaptive {
 public:
  static constexpr float kLowFps = 12.f, kHighFps = 20.f;
  static constexpr double kHoldMs = 2000.0;
  void reset(const TierConfig& base);
  void setBase(const TierConfig& base);  // tier change: keep the measured fps, clamp the caps
  // busyMs: engine time of the frame. Not the frame interval: JS idles at 8 fps on purpose, which is not a slow device.
  void onFrame(double tsMs, double busyMs);
  int maxLevel() const { return maxLevel_; }
  int nCandidates() const { return n_; }
  float fps() const { return fps_; }  // sustainable rate: 1000 / mean engine ms
  int steps() const { return steps_; }   // degradation steps currently applied (0 = none)

 private:
  TierConfig base_;
  int maxLevel_ = 6, n_ = 4, steps_ = 0;
  double lastTs_ = -1, lowSince_ = -1, highSince_ = -1;
  float fps_ = 0;
  float emaBusy_ = 0;
};

}  // namespace se
