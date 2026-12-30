// ours: the engine through its C ABI (core/api/api.h, docs/08). se_decode_image = still image, full cascade.
// Compiled only when the se_api target exists (bench/cli/CMakeLists.txt).
#include "api/api.h"
#include "api/engine.h"
#include "engine.h"

#include <cstring>

namespace bench {
namespace {

class Ours : public Engine {
 public:
  Ours() { create(); }
  ~Ours() override {
    if (e_) se_destroy(e_);
  }
  void decode(const uint8_t* y, int w, int h, DecodeOutput& out) override { run(y, w, h, -1, 0, out); }

 protected:
  void create() {
    se_config cfg;
    memset(&cfg, 0, sizeof cfg);
    cfg.symbologies = SE_SYM_QR | SE_SYM_CODE128;
    cfg.max_width = 4096;
    cfg.max_height = 4096;
    e_ = se_create(&cfg);
  }
  // tsMs < 0: still image (se_decode_image, full cascade); else live frame (se_process_frame, tracker state kept).
  void run(const uint8_t* y, int w, int h, double tsMs, double budgetMs, DecodeOutput& out) {
    if (!e_) return;
    uint8_t* buf = se_frame_buffer(e_, w, h);
    if (!buf) return;
    int stride = se_frame_stride(e_);
    for (int r = 0; r < h; ++r) memcpy(buf + size_t(r) * stride, y + size_t(r) * w, size_t(w));
    int n = tsMs < 0 ? se_decode_image(e_, w, h) : se_process_frame(e_, w, h, tsMs, budgetMs);
    if (const struct se_telemetry* t = se_telemetry(e_)) {
      static const char* names[SE_STAGE_COUNT] = {"ingest", "stats", "track", "localize", "decode", "total", "s6", "s7"};
      for (int s = 0; s < SE_STAGE_COUNT; ++s)
        if (t->stage_ms[s] > 0) out.stages.emplace_back(names[s], double(t->stage_ms[s]));
    }
    if (n <= 0) return;
    int count = 0;
    const se_result* res = se_results(e_, &count);
    for (int i = 0; i < count && res; ++i) {
      if (res[i].status != 0) continue;
      Detection d;
      d.symbology = res[i].symbology == SE_SYM_QR ? "qr" : res[i].symbology == 2 ? "code128" : "other";
      d.text.assign(res[i].text, size_t(res[i].text_len));
      memcpy(d.quad, res[i].quad, sizeof d.quad);
      out.detections.push_back(std::move(d));
    }
  }

 protected:
  se_engine* e_ = nullptr;
};

// ours-live: the same engine through se_process_frame (live path: budget, tracker, confirmation, fusion).
// For stills (suite runs) main.cpp calls reset() before every image; for the soak, frames come as coherent clips.
class OursLive final : public Ours {
 public:
  void decode(const uint8_t* y, int w, int h, DecodeOutput& out) override {
    ts_ += 33.333;
    run(y, w, h, ts_, 1e9, out);
  }
  void decodeFrame(const uint8_t* y, int w, int h, double tsMs, double budgetMs, DecodeOutput& out) override {
    run(y, w, h, tsMs, budgetMs, out);
  }
  // A new engine: tracks, duplicate cool-down, weak reads, frame counter, budget streaks and costs all start fresh.
  void reset() override {
    if (e_) se_destroy(e_);
    create();
    ts_ = 0;
    if (deterministic_) setDeterministic();
  }
  // The only wall-clock use left once the budget is huge is the blurry/failing-frame cap (BudgetPolicy).
  void setDeterministic() override {
    deterministic_ = true;
    if (!e_) return;
    se::BudgetPolicy bp = e_->sched.policy();
    bp.capMs = 0;
    e_->sched.setPolicy(bp);
  }

 private:
  double ts_ = 0;
  bool deterministic_ = false;
};

EngineRegistrar reg("ours", "squint via C ABI se_decode_image (core/api/api.h)",
                    [] { return std::unique_ptr<Engine>(new Ours()); });
EngineRegistrar regLive("ours-live", "squint via C ABI se_process_frame (live path, temporal state)",
                        [] { return std::unique_ptr<Engine>(new OursLive()); });

}  // namespace
}  // namespace bench
