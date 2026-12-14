/* web-scan-engine C ABI (docs/08-public-api.md). Exported to WASM as _se_*.
 *
 * All structs are plain 4-byte-field PODs with FIXED byte layouts (asserted in api.cpp) so the
 * JS worker can read them through HEAPU8/HEAP32/HEAPF32 views without bindings.
 *
 * Lifetime: pointers returned by se_frame_buffer / se_rgba_buffer / se_results / se_telemetry
 * point into the engine's fixed WASM heap (no memory growth) and stay valid until the next call
 * on the same engine (frame buffers: until se_destroy). One engine per worker thread.
 */
#ifndef SE_API_H
#define SE_API_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ABI history: 1 = wave-1 vanilla zxing path; 2 = wave-2 pipeline (se_config min_len_qr /
 * duplicate_cooldown_ms / engine_flags, se_result level / source, telemetry candidates + candidate
 * center + tracks + cascade_steps + adaptive_steps + sharpness_raw + pipeline_flags, normalized
 * sharpness, se_bench_tier). */
#define SE_ABI_VERSION 2
#define SE_MAX_TEXT_BYTES 4096
#define SE_MAX_RESULTS 8

/* Symbology bitmask for se_config.symbologies (v1: QR + Code 128 only). */
#define SE_SYM_QR 0x1
#define SE_SYM_CODE128 0x2

/* Stage indices into se_telemetry.stage_ms. */
#define SE_STAGE_INGEST 0   /* filled by se_ingest_rgba; the JS side adds its own copy time */
#define SE_STAGE_STATS 1    /* downsample + computeStats */
#define SE_STAGE_TRACK 2    /* tracker fast path [A] */
#define SE_STAGE_LOCALIZE 3 /* ML + 1D + QR finder localizers, merge, ranking [B][C] */
#define SE_STAGE_DECODE 4   /* cascade over the candidates + zxing fallback [D][E][F] */
#define SE_STAGE_TOTAL 5
#define SE_STAGE_COUNT 8

/* Engine configuration. Zero-initialized fields take the defaults noted. 64 bytes. */
typedef struct se_config {
  int32_t symbologies;    /*  0: SE_SYM_* mask; 0 -> QR | Code128 */
  int32_t max_width;      /*  4: frame buffer capacity; 0 -> 1920 */
  int32_t max_height;     /*  8: 0 -> 1080 (any w x h with stride*h <= capacity fits) */
  int32_t max_results;    /* 12: per frame, 1..SE_MAX_RESULTS; 0 -> 1 (v1: single code) */
  int32_t tier;           /* 16: 0 auto, 1 low, 2 mid, 3 high (informational for now) */
  int32_t min_len_code128;/* 20: minimum text length for Code128; 0 -> 1 */
  float roi_x;            /* 24: normalized region of interest; roi_w <= 0 -> full frame */
  float roi_y;            /* 28 */
  float roi_w;            /* 32 */
  float roi_h;            /* 36 */
  int32_t try_harder;     /* 40: se_process_frame: 1 = zxing fallback with tryHarder/rotate/invert (slow) */
  int32_t min_len_qr;     /* 44: minimum text length (bytes) for QR; 0 -> 1 */
  int32_t duplicate_cooldown_ms; /* 48: (symbology, text) cool-down of se_process_frame; 0 -> 1500,
                                     < 0 -> continuous (no dedupe: every read is reported) */
  int32_t engine_flags;   /* 52: SE_ENGINE_* bits (debug / bench switches), 0 = everything on */
  int32_t reserved[2];    /* 56..63 */
} se_config;

/* se_config.engine_flags */
#define SE_ENGINE_NO_ZXING 0x1    /* disable the zxing fallback steps (ROI + full frame) */
#define SE_ENGINE_NO_ML 0x2       /* disable the ML localizer (QR finder then runs on the whole frame) */
#define SE_ENGINE_NO_TRACKER 0x4  /* live path without tracks / fusion / temporal denoise */

/* One decoded code. 4160 bytes. */
typedef struct se_result {
  int32_t symbology;      /*  0: 1 = QR, 2 = Code128 (se::Symbology) */
  int32_t text_len;       /*  4: bytes in text (UTF-8), text is also NUL-terminated */
  float quad[8];          /*  8: x0,y0 .. x3,y3 (TL, TR, BR, BL) in full-frame pixels */
  float confidence;       /* 40: 0..1 (decoder margin: Code128 strict 0.95, QR 1 - ecUsed/ec, zxing 0.85) */
  int32_t track_id;       /* 44: tracker id (> 0) in se_process_frame; -1 for se_decode_image */
  int32_t status;         /* 48: se::Status of this result (0 = Ok) */
  int32_t flags;          /* 52: bit0 inverted, bit1 mirrored, bit2 GS1 */
  int32_t level;          /* 56: docs/04 §7 cascade level (0..6) of the step that decoded it */
  int32_t source;         /* 60: 0 own decoder on the frame, 1 on a preprocessed crop, 2 multi-frame
                                 fusion, 3 temporal denoise, 4 zxing on the ROI, 5 zxing full frame */
  char text[SE_MAX_TEXT_BYTES]; /* 64 */
} se_result;

/* Per-frame telemetry. 128 bytes. Deliberately NOT typedef'd: like `struct stat` / `stat()`,
 * the tag `struct se_telemetry` and the getter function `se_telemetry()` coexist (docs/08 name). */
struct se_telemetry {
  int32_t frame_count;    /*  0: frames processed since create */
  int32_t result_count;   /*  4: results of the last call */
  int32_t width;          /*  8 */
  int32_t height;         /* 12 */
  float stage_ms[SE_STAGE_COUNT]; /* 16: SE_STAGE_* */
  float mean_luma;        /* 48 */
  float noise_sigma;      /* 52 */
  float saturated_ratio;  /* 56 */
  float sharpness;        /* 60: 0..1 = v / (v + 300), v = variance of the 4-neighbour Laplacian on the
                                 1/4 downsample (raw v in sharpness_raw); < ~0.15 = blurry */
  int32_t p2;             /* 64 */
  int32_t p50;            /* 68 */
  int32_t p98;            /* 72 */
  int32_t last_status;    /* 76: se::Status of the last call */
  double ts_ms;           /* 80: timestamp passed to se_process_frame */
  int32_t arena_high_water_kb; /* 88 */
  int32_t heap_allocs;    /* 92: operator-new calls during the last call (debug counter builds, else 0) */
  int32_t candidates;     /* 96: candidates after localization + merge (before top-N) */
  float candidate_x;      /* 100: best undecoded candidate center, normalized 0..1 of the frame width; -1 = none */
  float candidate_y;      /* 104: same, of the frame height */
  int32_t tracks;         /* 108: live tracks after the frame */
  int32_t cascade_steps;  /* 112: cascade steps executed this call */
  int32_t adaptive_steps; /* 116: adaptive degradation steps applied (0 = full tier config) */
  float sharpness_raw;    /* 120: unnormalized Laplacian variance (see sharpness) */
  int32_t pipeline_flags; /* 124: SE_PIPE_* bits */
};

/* se_telemetry.pipeline_flags */
#define SE_PIPE_DEADLINE_HIT 0x1   /* work was left when the budget ran out (resumes next frame) */
#define SE_PIPE_ML_RAN 0x2
#define SE_PIPE_ZXING_ROI 0x4
#define SE_PIPE_ZXING_FULL 0x8
#define SE_PIPE_FUSION 0x10        /* a QR fusion decode was attempted */
#define SE_PIPE_STILL 0x20         /* se_decode_image */
#define SE_PIPE_FALLBACK_LOC 0x40  /* fallback localizers added candidates (full-res Code 128, 2x QR ROIs) */
#define SE_PIPE_BUDGET_CAPPED 0x80 /* live: blurry / failing frame, budget capped (sched BudgetPolicy) */
#define SE_PIPE_C1_CHUNKED 0x100   /* live: Code 128 level 1 was cut by the deadline or resumed from an earlier frame */

typedef struct se_engine se_engine;

/* Returns NULL on invalid config / out of memory. cfg may be NULL (defaults). */
se_engine* se_create(const se_config* cfg);
/* Y8 buffer for a w x h frame. Row stride is se_frame_stride(e) (= w rounded up to 16); JS must
 * write rows at that stride (VideoFrame.copyTo layout). Returns NULL if w x h exceeds capacity. */
uint8_t* se_frame_buffer(se_engine* e, int w, int h);
int se_frame_stride(se_engine* e);
/* RGBA fallback path: JS writes tightly packed RGBA (stride 4*w) here, then se_ingest_rgba
 * converts it into the Y8 frame buffer (SIMD). */
uint8_t* se_rgba_buffer(se_engine* e, int w, int h);
int se_ingest_rgba(se_engine* e, int w, int h);
/* Live path: decode the frame in the frame buffer within budget_ms. Returns the result count
 * (>= 0) or -(se::Status) on error. */
int se_process_frame(se_engine* e, int w, int h, double ts_ms, double budget_ms);
/* Results of the last se_process_frame / se_decode_image. */
const se_result* se_results(se_engine* e, int* count);
const struct se_telemetry* se_telemetry(se_engine* e);
/* Still image: full cascade, no deadline. Same return convention as se_process_frame. */
int se_decode_image(se_engine* e, int w, int h);
void se_set_config(se_engine* e, const se_config* cfg);
void se_destroy(se_engine* e);

/* Introspection for the JS side. */
int se_abi_version(void);
int se_sizeof_config(void);
int se_sizeof_result(void);
int se_sizeof_telemetry(void);
const char* se_version(void);   /* "0.2.0+<variant>+ml<n>", n = localizer model version */
/* Device-tier micro-benchmark (docs/03): ms of one run of the tier workload = 20 x (2x downsample of a
 * synthetic 1280x720 frame + Sauvola w15 on a 320x180 tile) + 1 ML localizer pass (160x120); the
 * median of the runs that fit in ~150-200 ms of wall time. Allocates its buffers on entry and frees
 * them (init-time only, never per frame). Independent of any engine. */
double se_bench_tier(void);
/* Convenience for JS without struct layouts: a zeroed config inside the engine module heap. */
se_config* se_config_alloc(void);
void se_config_free(se_config* c);

#ifdef __cplusplus
}
#endif

#endif /* SE_API_H */
