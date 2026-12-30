#include "sched/scheduler.h"

#include <algorithm>

#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#else
#include <chrono>
#endif

namespace se {

double schedNowMs() {
#if defined(__EMSCRIPTEN__)
  return emscripten_get_now();
#else
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
#endif
}

TierConfig tierConfig(int tier) {
  TierConfig c;
  switch (tier) {
    case 1: c.tier = 1, c.nCandidates = 3, c.maxLevel = 4, c.budgetMs = 30; break;
    case 3: c.tier = 3, c.nCandidates = 6, c.maxLevel = 6, c.budgetMs = 33; break;
    default: c.tier = 2, c.nCandidates = 4, c.maxLevel = 6, c.budgetMs = 33; break;
  }
  return c;
}

// ---- Scheduler ---------------------------------------------------------------------------------
void Scheduler::beginAt(double startMs, double budgetMs) {
  start_ = startMs;
  deadline_ = budgetMs > 0 ? startMs + budgetMs : 0;
}

double Scheduler::timeLeft() const { return deadline_ > 0 ? deadline_ - schedNowMs() : 1e9; }

bool Scheduler::timeUp(void* ctx) { return ctx && static_cast<const Scheduler*>(ctx)->expired(); }

void Scheduler::capBudget(double budgetMs) {
  if (deadline_ <= 0) return;
  const double d = start_ + (budgetMs > 0 ? budgetMs : 0.0);
  if (d < deadline_) deadline_ = d;
}

bool Scheduler::shapeBudget(float sharp01) {
  capped_ = false;
  if (deadline_ <= 0 || policy_.capMs <= 0) return false;
  const bool blurry = sharp01 < policy_.blurSharp;
  const bool failing = policy_.failStreak > 0 && streak_ >= policy_.failStreak;
  if (!blurry && !failing) {
    cappedRun_ = 0;
    return false;
  }
  ++cappedRun_;
  if (policy_.fullEvery > 0 && cappedRun_ % policy_.fullEvery == 0) return false;  // a deep frame now and then
  const double cap = std::max(policy_.capMs, policy_.capShare * (deadline_ - start_));
  if (start_ + cap >= deadline_) return false;
  capBudget(cap);
  capped_ = true;
  return true;
}

void Scheduler::endFrame(bool read, bool deadlineHit) {
  if (read) {
    streak_ = 0;
    cappedRun_ = 0;
  } else if (deadlineHit) {
    ++streak_;
  }
}

bool Scheduler::allowC128Level1(float worth, double estMs) const {
  if (deadline_ <= 0) return true;              // still image: full cascade
  if (worth >= 0.25f) return true;              // H: < 0.25 holds 42% of the L1 time on failures, 8% of reads
  return timeLeft() >= 2.0 * (estMs > 0 ? estMs : 5.0);  // a long shot only when there is time to spare
}

// ---- CostModel ---------------------------------------------------------------------------------
CostModel::CostModel() {
  // Conservative desktop-WASM seeds (status/A, D, E, F); replaced by measurements after one call.
  seed(Stage::Ml, 2.0);           // per call
  seed(Stage::LocLinear, 0.003);  // per kpx (0.67 ms at 640x360 native)
  seed(Stage::LocQr, 0.012);      // per kpx (2.2-3.1 ms at 640x360)
  seed(Stage::ZxingRoi, 0.010);
  seed(Stage::ZxingFull, 0.004);
  seed(Stage::Glare, 0.0008);
  seed(Stage::Preprocess, 0.010);
}

void CostModel::update(Stage s, double ms, double units) {
  if (units <= 0 || ms < 0) return;
  float& p = perUnit_[static_cast<int>(s)];
  const float v = static_cast<float>(ms / units);
  // Fast attack on slower measurements (protects the deadline), slow decay on faster ones.
  p = v > p ? 0.5f * p + 0.5f * v : 0.85f * p + 0.15f * v;
}

double CostModel::estimate(Stage s, double units) const { return perUnit_[static_cast<int>(s)] * units; }

// ---- WorkQueue (binary min-heap) ---------------------------------------------------------------
bool WorkQueue::push(const WorkItem& w) {
  if (n_ >= kCapacity) return false;
  int i = n_++;
  Entry e{w, seq_++};
  while (i > 0) {
    const int p = (i - 1) / 2;
    if (!less(e, heap_[p])) break;
    heap_[i] = heap_[p];
    i = p;
  }
  heap_[i] = e;
  return true;
}

bool WorkQueue::pop(WorkItem* out) {
  if (n_ == 0) return false;
  *out = heap_[0].w;
  const Entry last = heap_[--n_];
  int i = 0;
  for (;;) {
    int c = 2 * i + 1;
    if (c >= n_) break;
    if (c + 1 < n_ && less(heap_[c + 1], heap_[c])) ++c;
    if (!less(heap_[c], last)) break;
    heap_[i] = heap_[c];
    i = c;
  }
  if (n_ > 0) heap_[i] = last;
  return true;
}

// ---- Adaptive ----------------------------------------------------------------------------------
void Adaptive::reset(const TierConfig& base) {
  base_ = base;
  maxLevel_ = base.maxLevel;
  n_ = base.nCandidates;
  steps_ = 0;
  lastTs_ = lowSince_ = highSince_ = -1;
  fps_ = 0;
  emaBusy_ = 0;
}

void Adaptive::setBase(const TierConfig& base) {
  base_ = base;
  const int maxSteps = base.maxLevel > base.nCandidates ? base.maxLevel - 1 : base.nCandidates - 1;
  if (steps_ > maxSteps) steps_ = maxSteps;
  maxLevel_ = base.maxLevel - steps_ < 1 ? 1 : base.maxLevel - steps_;
  n_ = base.nCandidates - steps_ < 1 ? 1 : base.nCandidates - steps_;
}

void Adaptive::onFrame(double tsMs, double busyMs) {
  if (lastTs_ >= 0) {
    const double dt = tsMs - lastTs_;
    if (dt > 0 && dt < 2000) {
      const float busy = std::max(0.1f, static_cast<float>(busyMs));
      emaBusy_ = emaBusy_ <= 0 ? busy : 0.8f * emaBusy_ + 0.2f * busy;
      fps_ = 1000.f / emaBusy_;
    } else if (dt >= 2000) {  // pause/resume: start measuring again
      emaBusy_ = 0;
      fps_ = 0;
      lowSince_ = highSince_ = -1;
    }
  }
  lastTs_ = tsMs;
  if (fps_ <= 0) return;
  const int maxSteps = base_.maxLevel > base_.nCandidates ? base_.maxLevel - 1 : base_.nCandidates - 1;
  if (fps_ < kLowFps) {
    highSince_ = -1;
    if (lowSince_ < 0) lowSince_ = tsMs;
    if (tsMs - lowSince_ >= kHoldMs && steps_ < maxSteps) {
      ++steps_;
      lowSince_ = tsMs;  // another 2 s before the next step
    }
  } else if (fps_ > kHighFps) {
    lowSince_ = -1;
    if (highSince_ < 0) highSince_ = tsMs;
    if (tsMs - highSince_ >= kHoldMs && steps_ > 0) {
      --steps_;
      highSince_ = tsMs;
    }
  } else {
    lowSince_ = highSince_ = -1;
  }
  maxLevel_ = base_.maxLevel - steps_ < 1 ? 1 : base_.maxLevel - steps_;
  n_ = base_.nCandidates - steps_ < 1 ? 1 : base_.nCandidates - steps_;
}

}  // namespace se
