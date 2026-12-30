# decode1d/

**code128** (`code128.{h,cpp}`, `code128_tables.h`): the grayscale sub-pixel Code 128 reader (docs/04 §6a, P3.7;
glare part of P4.4).

- **Input:** the full-res Y8 frame, one `Candidate` (full-res), `Code128Options`, an optional glare mask (same
  geometry and stride as the frame, nonzero = untrusted) and caller scratch (`decodeCode128ScratchBytes(opt)`,
  266 KB with the defaults).
- **Output:** `se::DecodeResult` (text, quad with p0→p1 along the reading direction, confidence, status) and an
  optional `Code128Info`.
- **Level 0 (edge stage):** N scanlines (default 10, each a mean of 5 rows) are sampled bilinearly straight from
  the frame. The DoG derivative then gives extrema above a noise-adaptive threshold, which are refined to
  sub-pixel, and each edge is moved to its local mid-level crossing (this removes the blur bias on narrow
  elements). Then a beam search over symbols scored by e2e distances, with merged-narrow-element hypotheses, both
  directions, start- and stop-anchored passes, and per-position voting across lines (glare stitching).
- **Level 1 (model-based stage, heavy blur):** the profile is fitted as `a + c·(bars ⊗ Gaussian ⊗ box)`. It
  finds the extent, N, the start code and the kernel from the start/stop patterns, then fits each symbol by
  least-squares residual against all 103 candidates.
- **Acceptance (zero false reads):**
  - Only the cheapest completion of a pass may be accepted. The checksum verifies it and never selects among
    alternatives.
  - A single-line read must be strict (every e2e within 0.35 module).
  - Soft reads need agreement between the two edge estimators, or ≥ 2 lines with clear per-symbol margins.
  - Model-based reads need ≥ 2 agreeing lines with residual margins ≥ 25 noise variances.
  - Stitched reads without a full line take the stop side only from stop anchors whose module unit is within
    15% of the start anchors' unit (a stop-less pattern otherwise yields spurious stops at another scale).
- **Level-1 chunking (agent N):** with `Code128Options::resume` (`Code128Resume`, caller-owned, ~9 KB) the
  model-based stage is split into chunks of ~0.1–0.5 ms (extent-search slices, kernel-fit steps, 4 symbols) with
  `timeUp()` polled between them. A cut-off call returns `OutOfBudget` (`Code128Info::suspended`) and the next call
  continues (the edge line, ~0.15 ms, is re-run). On the same frame the result equals one uninterrupted call
  (`bench_decode1d l1chunk`: 0 mismatches); on a later frame a run in progress is re-aligned on its scanline's edges.
- **Notch pruning (agent W):** a narrow element (< 1.5 modules) whose luminance never reaches its side of the local
  mid level (a speck or metallic sparkle inside a bar or space) is removed together with its two edges before the beam
  search. This works for either polarity.
- **Full-height lines** (`detail::g_c128Wide`, on): when the thin lines fail at level 0 and the bars are at least 12 px
  tall, 3 more lines (whole height, then each half) average along the bars. The lean of the bars is fitted from anchored
  thin lines. These lines overlap the thin ones, so they never count as independent scanlines for a stop or a length.
- **Cross-frame accumulation (agent W):** with `Code128Options::accum` (`Code128Accum`, caller-owned, one per live
  track), a call that reads nothing adds its anchored partial reads to the accumulator as per-frame best symbols per
  index from the start and from the stop, together with a length estimate. A read is accepted when every position has
  a decisive symbol seen in at least 3 frames, and the start code and length are each seen in at least 2 frames. The
  checksum only verifies the result and never selects it. Confidence is 0.6, so the live 2-frame confirmation still
  applies. `mixedPolarity` (anchors of either polarity) is available but off by default. Reads with an empty payload
  are rejected.
- **Stop-anchor rule:** a lone stop anchor (no start side, no second anchor) never yields a read, in the stitch
  branch (`g_stitchStopCheck`) or in the accumulator. This removed the false reads found by the soak.
- **Accept paths** (`Code128Info.acceptPath`): 0 strict, 1 edge estimators agree, 2 stitched votes, 3 model-based,
  4 cross-frame accumulator, 5 accumulator erasure solve (one unreadable position is solved from the checksum, flag
  `g_c128Erasure`, on; not yet tested on real clips).
- **Polarity-flip rectify** (`g_c128Rectify`, off): helps glare. Its wrong read on soak seed 20261208 clip 2549
  (an accumulator N vote from a checksum-failed structure on one scanline) is fixed: that vote now needs at least
  2 scanlines. It stays off because it gains no live read on the real glare clips: the symbol at the polarity flip
  is consistently misread (Qr_glare 55-55 position 3, "Q" read as symbol 70), and the start code there is
  ambiguous between A and B.
- **Inverted codes:** `Code128Options::invertPolarity` negates each sampled profile (light bars on dark).
- **Cost (native Mac):** 0.07–0.2 ms per candidate for a clean read at level 0, 1–4 ms when level 0 fails on a
  hard frame, and 3–6 ms at level 1. `timeUp()` is polled between scanlines (and between level-1 chunks).

**tests/**: the Code 128 encoder and renderer (blur, contrast, noise, glare, rotation), the negative generator,
the pipeline harness, the zxing baseline, `bench_decode1d` (rates / neg / timing / synth / fixtures / e2efile) and
`synth_to_pgm.py` (agent C's PNG sets → PGM list).
