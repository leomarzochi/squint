// C ABI implementation (docs/08). The per-frame pipeline lives in pipeline.cpp (engine.h); this file
// owns the engine lifetime, the frame buffers (write slot + history ring), config and telemetry.
#include "api/api.h"

#include <cstddef>
#include <cstdio>
#include <cstring>
#include <new>

#include "api/clock.h"
#include "api/engine.h"
#include "api/zxing_bridge.h"
#include "frame/frame_ops.h"
#include "ml/localizer.h"
#include "mem/arena.h"
#include "mem/malloc_counter.h"
#include "preprocess/preprocess.h"
#include "simd/simd.h"

// ---- Fixed ABI layouts (the JS worker reads these by byte offset) ----------------------------
static_assert(sizeof(se_config) == 64, "se_config layout");
static_assert(offsetof(se_config, try_harder) == 40, "se_config layout");
static_assert(offsetof(se_config, min_len_qr) == 44 && offsetof(se_config, duplicate_cooldown_ms) == 48 &&
                  offsetof(se_config, engine_flags) == 52, "se_config layout");
static_assert(sizeof(se_result) == 4160, "se_result layout");
static_assert(offsetof(se_result, level) == 56 && offsetof(se_result, source) == 60, "se_result layout");
static_assert(offsetof(se_result, quad) == 8 && offsetof(se_result, confidence) == 40, "se_result layout");
static_assert(offsetof(se_result, text) == 64, "se_result layout");
static_assert(sizeof(struct se_telemetry) == 128, "se_telemetry layout");
static_assert(offsetof(struct se_telemetry, stage_ms) == 16 && offsetof(struct se_telemetry, mean_luma) == 48, "se_telemetry layout");
static_assert(offsetof(struct se_telemetry, ts_ms) == 80 && offsetof(struct se_telemetry, heap_allocs) == 92, "se_telemetry layout");
static_assert(offsetof(struct se_telemetry, candidates) == 96 && offsetof(struct se_telemetry, candidate_x) == 100 &&
                  offsetof(struct se_telemetry, candidate_y) == 104 && offsetof(struct se_telemetry, tracks) == 108 &&
                  offsetof(struct se_telemetry, cascade_steps) == 112 && offsetof(struct se_telemetry, adaptive_steps) == 116 &&
                  offsetof(struct se_telemetry, sharpness_raw) == 120 && offsetof(struct se_telemetry, pipeline_flags) == 124,
              "se_telemetry layout");
static_assert(SE_MAX_TEXT_BYTES == se::kMaxTextBytes, "text size");

#ifndef SE_VARIANT_NAME
#define SE_VARIANT_NAME "native"
#endif

namespace {
constexpr size_t kFrameArenaBytes = 8u << 20;    // per-frame scratch (all pipeline stages)
constexpr size_t kHistoryBudgetBytes = 20u << 20; // frame history ring (temporal denoise), fixed heap

se_config withDefaults(const se_config* in) {
  se_config c;
  std::memset(&c, 0, sizeof c);
  if (in) c = *in;
  if (c.symbologies == 0) c.symbologies = SE_SYM_QR | SE_SYM_CODE128;
  if (c.max_width <= 0) c.max_width = 1920;
  if (c.max_height <= 0) c.max_height = 1080;
  if (c.max_results <= 0) c.max_results = 1;
  if (c.max_results > SE_MAX_RESULTS) c.max_results = SE_MAX_RESULTS;
  if (c.min_len_code128 <= 0) c.min_len_code128 = 1;
  if (c.min_len_qr <= 0) c.min_len_qr = 1;
  if (c.duplicate_cooldown_ms == 0) c.duplicate_cooldown_ms = 1500;
  if (c.tier < 0 || c.tier > 3) c.tier = 0;
  return c;
}
}  // namespace



namespace {

se::ImageView frameView(se_engine* e, int w, int h) {
  if (e->writeSlot < 0) return {};
  return e->frames.view(e->writeSlot, w, h);
}

int decodeCommon(se_engine* e, int w, int h, double tsMs, double budgetMs, bool still) {
  // The deadline covers the whole call (stats, localization, cascade, fallback).
  e->sched.begin(still ? 0.0 : (budgetMs > 0 ? budgetMs : e->tier.budgetMs));
  se::AllocCounter allocs;
  const double t0 = e->sched.startMs();
  e->resultCount = 0;
  struct se_telemetry& t = e->tel;
  for (float& s : t.stage_ms) s = 0;
  t.width = w;
  t.height = h;
  t.ts_ms = tsMs;
  t.result_count = 0;
  se::ImageView frame = frameView(e, w, h);
  if (!frame.data || w != e->fw || h != e->fh) {
    t.last_status = static_cast<int32_t>(se::Status::InvalidArgument);
    return -static_cast<int>(se::Status::InvalidArgument);
  }
  e->arena.reset();
  ++t.frame_count;

  // Region of interest (normalized) for the live path.
  se::ImageView roi = frame;
  int ox = 0, oy = 0;
  if (!still && e->cfg.roi_w > 0 && e->cfg.roi_h > 0) {
    int x0 = static_cast<int>(e->cfg.roi_x * w), y0 = static_cast<int>(e->cfg.roi_y * h);
    int x1 = static_cast<int>((e->cfg.roi_x + e->cfg.roi_w) * w), y1 = static_cast<int>((e->cfg.roi_y + e->cfg.roi_h) * h);
    x0 = x0 < 0 ? 0 : (x0 > w - 1 ? w - 1 : x0);
    y0 = y0 < 0 ? 0 : (y0 > h - 1 ? h - 1 : y0);
    x1 = x1 <= x0 ? x0 + 1 : (x1 > w ? w : x1);
    y1 = y1 <= y0 ? y0 + 1 : (y1 > h ? h : y1);
    roi = se::subView(frame, x0, y0, x1 - x0, y1 - y0);
    ox = x0;
    oy = y0;
  }

  const int n = se::pipe::run(e, roi, ox, oy, tsMs, budgetMs, still);

  // Live path: the processed frame joins the history ring; the evicted slot becomes the next
  // write buffer (JS fetches se_frame_buffer every frame).
  if (!still) {
    const int evicted = e->history.push(e->writeSlot, e->seq, w, h);
    if (evicted >= 0) e->writeSlot = evicted;
    else {
      int idx = -1;
      for (int i = 0; i < e->frames.count() && idx < 0; ++i) {
        bool inHist = i == e->writeSlot;
        for (int k = 0; k < e->history.size() && !inHist; ++k) inHist = e->history.slot(k) == i;
        if (!inHist) idx = i;
      }
      if (idx >= 0) e->writeSlot = idx;
      else e->history.reset();  // cannot happen: depth + 1 slots
    }
  }

  t.result_count = n < 0 ? 0 : n;
  t.last_status = n < 0 ? -n : static_cast<int32_t>(n ? se::Status::Ok : se::Status::NotFound);
  t.stage_ms[SE_STAGE_TOTAL] = static_cast<float>(se::nowMs() - t0);
  t.arena_high_water_kb = static_cast<int32_t>(e->arena.highWater() / 1024);
  t.heap_allocs = static_cast<int32_t>(allocs.delta());
  return n;
}

}  // namespace

extern "C" {

se_engine* se_create(const se_config* cfg) {
  se_config c = withDefaults(cfg);
  if (c.max_width > 8192 || c.max_height > 8192) return nullptr;
  auto* e = new (std::nothrow) se_engine();
  if (!e) return nullptr;
  e->cfg = c;
  std::memset(&e->tel, 0, sizeof e->tel);
  std::memset(e->results, 0, sizeof e->results);
  // 1 write slot + up to 4 history frames, within the fixed history budget.
  const size_t slotBytes = static_cast<size_t>(se::alignStride(c.max_width)) * static_cast<size_t>(c.max_height);
  int depth = static_cast<int>(kHistoryBudgetBytes / (slotBytes ? slotBytes : 1));
  depth = depth > se::FrameHistory::kDepth ? se::FrameHistory::kDepth : depth;
  if (e->frames.init(1 + depth, c.max_width, c.max_height) != se::Status::Ok ||
      e->arena.init(kFrameArenaBytes) != se::Status::Ok) {
    delete e;
    return nullptr;
  }
  for (int i = 0; i < 1 + depth; ++i) {  // all slots stay owned by the engine (rotation is manual)
    int idx = -1;
    e->frames.acquire(c.max_width, c.max_height, &idx);
    if (i == 0) e->writeSlot = idx;
  }
  e->history.setDepth(depth);
  if (!se::pipe::init(e)) {
    delete e;
    return nullptr;
  }
  return e;
}

uint8_t* se_frame_buffer(se_engine* e, int w, int h) {
  if (!e || !e->frames.fits(w, h)) return nullptr;
  e->fw = w;
  e->fh = h;
  return frameView(e, w, h).data;
}

int se_frame_stride(se_engine* e) { return e && e->fw > 0 ? se::alignStride(e->fw) : 0; }

uint8_t* se_rgba_buffer(se_engine* e, int w, int h) {
  if (!e || w <= 0 || h <= 0 || !e->frames.fits(w, h)) return nullptr;
  const size_t need = static_cast<size_t>(w) * h * 4;
  if (need > e->rgbaCap) {  // one-time growth on the first RGBA frame (not per frame)
    se::alignedFree(e->rgba);
    e->rgba = static_cast<uint8_t*>(se::alignedAlloc(need));
    e->rgbaCap = e->rgba ? need : 0;
    if (!e->rgba) return nullptr;
  }
  return e->rgba;
}

int se_ingest_rgba(se_engine* e, int w, int h) {
  if (!e || !e->rgba || static_cast<size_t>(w) * h * 4 > e->rgbaCap) return -static_cast<int>(se::Status::InvalidArgument);
  uint8_t* y = se_frame_buffer(e, w, h);
  if (!y) return -static_cast<int>(se::Status::InvalidArgument);
  const double t0 = se::nowMs();
  se::rgbaToY(e->rgba, w, h, 4 * w, frameView(e, w, h));
  e->pendingIngestMs = static_cast<float>(se::nowMs() - t0);
  return 0;
}

int se_process_frame(se_engine* e, int w, int h, double ts_ms, double budget_ms) {
  if (!e) return -static_cast<int>(se::Status::InvalidArgument);
  int r = decodeCommon(e, w, h, ts_ms, budget_ms, false);
  e->tel.stage_ms[SE_STAGE_INGEST] = e->pendingIngestMs;
  e->pendingIngestMs = 0;
  return r;
}

int se_decode_image(se_engine* e, int w, int h) {
  if (!e) return -static_cast<int>(se::Status::InvalidArgument);
  return decodeCommon(e, w, h, 0.0, 0.0, true);
}

const se_result* se_results(se_engine* e, int* count) {
  if (count) *count = e ? e->resultCount : 0;
  return e ? e->results : nullptr;
}

const struct se_telemetry* se_telemetry(se_engine* e) { return e ? &e->tel : nullptr; }

void se_set_config(se_engine* e, const se_config* cfg) {
  if (!e || !cfg) return;
  se_config c = withDefaults(cfg);
  // Frame capacity is fixed at create time (fixed heap, no growth).
  c.max_width = e->cfg.max_width;
  c.max_height = e->cfg.max_height;
  e->cfg = c;
  se::pipe::configChanged(e);
}

void se_destroy(se_engine* e) {
  if (!e) return;
  se::alignedFree(e->rgba);
  delete e;
}

int se_abi_version(void) { return SE_ABI_VERSION; }
int se_sizeof_config(void) { return static_cast<int>(sizeof(se_config)); }
int se_sizeof_result(void) { return static_cast<int>(sizeof(se_result)); }
int se_sizeof_telemetry(void) { return static_cast<int>(sizeof(struct se_telemetry)); }
const char* se_version(void) {
  // "0.3.0+<variant>+ml<model version>": the ready message shows which localizer weights are active
  static char buf[48];
  if (!buf[0]) std::snprintf(buf, sizeof buf, "0.3.0+%s+ml%d", SE_VARIANT_NAME, se::ml::modelVersion());
  return buf;
}

double se_bench_tier(void) {
  // docs/03 workload on a synthetic 1280x720 frame: 20 x (2x downsample + Sauvola w15 on a 320x180
  // tile) + one ML pass. Median of the runs that fit in ~150-200 ms. Init-time heap only.
  const int W = 1280, H = 720;
  se::Arena a;
  if (a.init((4u << 20) + se::ml::localizerScratchBytes()) != se::Status::Ok) return -1.0;
  se::ImageView src = a.allocImage(W, H), half = a.allocImage(W / 2, H / 2), bin = a.allocImage(320, 180);
  se::ImageView in = a.allocImage(se::ml::kInW, se::ml::kInH);
  const size_t mlBytes = se::ml::localizerScratchBytes();
  uint8_t* mlScratch = static_cast<uint8_t*>(a.alloc(mlBytes));
  if (!src.data || !half.data || !bin.data || !in.data || !mlScratch) return -1.0;
  uint32_t s = 0x12345678u;
  for (int y = 0; y < H; ++y)
    for (int x = 0; x < W; ++x) {
      s ^= s << 13, s ^= s >> 17, s ^= s << 5;
      src.row(y)[x] = static_cast<uint8_t>(((x / 6 + y / 6) & 1 ? 200 : 40) + (s >> 28));
    }
  se::ThresholdParams tp;
  tp.window = 15;
  double runs[32];
  int nRuns = 0;
  const double tStart = se::nowMs();
  volatile int sink = 0;
  while (nRuns < 32) {
    const double t0 = se::nowMs();
    for (int i = 0; i < 20; ++i) {
      se::downsample2x(src, half);
      se::Arena::Marker m = a.mark();
      se::sauvola(se::subView(half, (i * 16) % 320, (i * 8) % 180, 320, 180), bin, tp, a);
      a.rewind(m);
      sink = sink + bin.row(90)[i];
    }
    se::downsampleTo(src, in);
    se::Candidate c[4];
    sink = sink + se::ml::runLocalizer(in, 8.f, 6.f, c, 4, mlScratch, mlBytes);
    runs[nRuns++] = se::nowMs() - t0;
    const double el = se::nowMs() - tStart;
    if (el >= 150.0 || (el + runs[nRuns - 1] > 200.0 && nRuns >= 1)) break;
  }
  (void)sink;
  for (int i = 1; i < nRuns; ++i)  // insertion sort (<= 32)
    for (int k = i; k > 0 && runs[k] < runs[k - 1]; --k) {
      const double tmp = runs[k];
      runs[k] = runs[k - 1];
      runs[k - 1] = tmp;
    }
  return runs[nRuns / 2];
}

se_config* se_config_alloc(void) {
  auto* c = new (std::nothrow) se_config;
  if (c) std::memset(c, 0, sizeof *c);
  return c;
}
void se_config_free(se_config* c) { delete c; }

}  // extern "C"
