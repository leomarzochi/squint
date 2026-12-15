# core/api
C ABI (docs/08, `api.h`, ABI v2). Struct layouts fixed + static_asserted; JS reads by byte offset.
- `api.cpp`: engine lifetime, frame slots (1 write + up to 4 history, rotated after each live frame:
  JS must fetch `se_frame_buffer` every frame), config, telemetry, `se_bench_tier`.
- `pipeline.cpp` (`engine.h`): stats (1/4) -> [A] tracker fast path -> [B] ML (160x120, cadence) +
  localizeLinear (1/2 or full) + localizeQR (ML ROIs x2 live / full frame still) -> IoU merge -> [C] rank,
  top N -> [D/E] cascade steps via WorkQueue + deadline -> fallback localizers if nothing read (full-res
  localizeLinear when the frame was localized at 1/2; 2x upsampled QR finder on ML 2D boxes <= 160 px; live, the
  full-res Code 128 pass runs right after level 0 unless a finder-backed QR candidate is in the frame; still,
  fallback 1D items run c128-blur at decoder level 2) ->
  zxing ROI step + full-frame cadence -> [F] confirm. Live: Code 128 reads with confidence < 0.7 need the same
  text on the same track within 2 frames. c128-raw retries L0 with negated polarity when it saw edges but no
  start/stop anchor (inverted codes, se_result.flags bit0).
  Still mode (`se_decode_image`): pass A classic, levels 0-1; pass B ML + full cascade; zxing tryHarder last.
- `zxing_bridge.cpp`: only TU including zxing (exceptions on, all caught).
- Debug: `SE_PIPE_PROFILE=1` prints per-step calls/hits/ms at exit.
Cost: live bounded by `budget_ms` (5 ms budget -> worst ~5.1 ms native); still images see status/G.md.
