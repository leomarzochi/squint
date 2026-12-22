# P35SmallCodes (P3.5 module estimate + gated upsample)

## Diff
- decode1d: `detail::moduleFromEdges` (25th pct of element widths, 0 if < 24 edges), extracted from the L0 line-0 measurement (bit-identical). New `Code128Info::moduleMeasuredPx` (full-res px).
- api: `Item::c128Module` set from C0. Gates (pipeline.cpp constants):
  - C5 upsample: skip if measured >= 3.0 px; else unchanged (localizer < 2.0, unknown -> still).
  - Q5 upsample still: finder module < 2.0 (was 3.0). Live 2.5 unchanged (no live data).
- tests: `code128 module estimate from element edges` (encoded FIXTURE-01 widths x 1.2/2/3.5 px), `code128 fixtures: measured module` (core/tests/data/decode1d, 9 fixtures).
- No SIMD kernel added. No heap alloc (uses existing scratch `tmp`).

## Threshold evidence (forced upsample on every item)
- quick 2052, full --limit 40 (1080), zxing samples (204).
- C5 hits: loc 1.93/meas 2.40, loc 1.83/1.76, loc 1.94/1.89. None at meas >= 3.
- Q5 hits inside the old gate: finder module 1.52-1.59 only. None in 2-3 px on any set.
- Fixture measured vs truth: sharp 2 -> 2.09-2.26, 2.5 -> 2.53, 1.2 -> 1.66; blur 3 -> 4.44 / 5.80 (reads high).

## Results (quick, threads 4, repeat 1)
- reads 1676 -> 1676, per-image identical, 0 false.
- c128-upsample calls 169 -> 150 (474 -> 192 ms total); qr-upsample 415 -> 257 (10.4 -> 7.4 s total).
- ctest native (build/P35SmallCodes-native, SE_MODULES=all): test_frame, test_decode1d, test_api pass.
- p95 not measured fairly (repeat 1, threads 4). Gate only removes calls.

## Requests
- none
