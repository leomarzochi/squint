# core/decode2d: QR finder, soft sampler, erasure-aware decode, fusion

Owner: agent E (wave 1), agent H (wave 2: finder speed, ROI entry point, see status/H.md). Spec: docs/04 §2c, §5 (2D), §6c; roadmap P3.3, P3.8, P4.3, P4.4 (2D), P4.5.

| File | What | In → out | Cost (native, this Mac) |
|---|---|---|---|
| `qr_finder.{h,cpp}` | P3.3 finder-pattern localizer: 15x15 mean threshold from running column sums (SIMD; 5x5-block mean in flat blocks), SIMD run-boundary scan on every 2nd row plus the odd rows around both even neighbours' hits (two-sided fill-in, agent N), 1:1:3:1:1 row runs ±50 %, vertical/horizontal/diagonal cross-checks, clustering, right-isoceles triples validated by both timing patterns (run counts must agree), 2-finder + inferred third (side or diagonal) | Y8 (usually 1/2 downsample) → `se::Candidate` (Matrix2D, full-res quad TL,TR,BR,BL, `moduleEstimatePx`) | ~0.47 ms native at 640x360 (min-of-5, quiet load; every-row scan 0.56, status/N.md); `localizeQRInRois` = same on ROI crops (+ optional 2x bicubic) |
| `qr_sampler.{h,cpp}` | P3.8 grid fit + soft sampling: finder centres (+ perspective guess from per-finder module sizes), alignment-pattern NCC template search (all of them for v≥7, LS homography + IDW residual field), timing-pattern per-row/column offsets, 3x3 bilinear footprint (0.5 module), 7x7-module light/dark threshold, soft bits int8, glare erasures (>30 % of the footprint masked, or saturated when no mask). Optional non-planar warp mesh (`QrSampleParams::mesh`, v ≤ 10): nodes every ≥3 modules fitted outward from the finders by a polarity-free gridness + function-pattern + border score; used by `decodeQR` only as a fallback (effort ≥ 1, 3 found finders, at most one hypothesis and 2 weight variants per call, aborted when the fit stays planar or the deadline hits) | frame + finder triple + version → `QrGrid` | mesh fit ≈ 8 ms per variant |
| `qr_decode.{h,cpp}` | `decodeQR`: finder refinement at the quad corners, orientation hypotheses, version from finder geometry + timing run count + version info (±1 at effort 1), soft format decoding (both mirror orientations), codeword extraction through the placement map, RS per block: hard, then glare erasures, then least-confident codewords as erasures (accepted only with `minSlack` parity to spare), zxing bit-stream decoding. `QrSoftCodewords` export and `QrFusionAccumulator` (P4.5) | frame + Candidate (+ glare mask) → `se::DecodeResult` | |
| `qr_sampler` mesh fallback | for bent codes: `qr::g_meshFallback` (default from the `SE_QR_MESH_FALLBACK` macro, 1; `QRMESH=0|1` in `qr_bench`) retries with a non-planar warp mesh (`QrSampleParams::mesh`, v ≤ 10, about 5-10 ms native) when the homography grid fails; it reads the bent crop in stills. Run it once per item and skip it under glare (open follow-up: it regressed glare-small p95) | | |
| `qr_tables.{h,cpp}`, `qr_version_table.inc` | versions/EC blocks (generated from zxing's QRVersion.cpp), format/version BCH words, masks, function map, placement, block map | | |
| `qr_geom.h` | homography fit (DLT, normalised), inverse, bilinear sampling | | |
| `qr_zxing_bridge.{h,cpp}` | the only TU that includes zxing headers (compiled with exceptions): RS block decode with erasures, bit-stream decode (patch E-1) | | |
| `tests/` | test encoder (byte mode, v1-40), renderer + degradations, scene generator, zxing reference reader, unit tests, `qr_bench` | | |

Scratch: `localizeQRScratchBytes(w,h)` (integral + block ranges + binary image, ~1.2 MB at 640x360) and
`decodeQRScratchBytes(maxVersion)` (~0.4 MB for v40). No heap allocation in our code; zxing allocates in
`ReedSolomonDecode` (librscpp vectors) and `DecodeBitStream` (ByteArray/Content/std::string).

Helpers duplicated locally (dedupe later): block min/max (qr_finder.cpp), bilinear
sampling and homography (qr_geom.h).

Wave 3 (agent K): `localizeQR` skips the half-res level when level 0 already has a strong timing-verified
triple (all finders < 4.5 px modules); ~-20% localizeQR time on the 300-scene set. `decodeQR`: re-sample
variants before the bottom-right anchor search; `QrOptions::maxAnchorRing` (auto: 1 ring live, 4 still).
Native-only profiling counters `qr::g_stats` (`SE_QR_STATS=1` prints them at exit).

S6 (logo / foil codes, status/S6.md): `decodeQR` (effort >= 1) and `QrFusionAccumulator::tryDecode` retry a failed
ec Q/H grid (v2-10) with every codeword touching a centred square (27/33/39 % of the side) erased, the
rest as usual with `minSlack` kept (`qr::g_logoErasure`, A/B hook; ~0.1-0.3 ms per failing grid).
`findFinderNear` has a third, last-resort pass that accepts one open-ended outer dark ring (label cut at the
finder, no quiet zone). `groupHits` keeps a triple whose two timing-pattern dimensions disagree when one of
them equals the geometric dimension (glare streak over one timing row), at half the score.

Wrinkled codes: before the mesh, `fitFinder` hill-climbs a separate affine per finder (a crease bends one corner
only), and mesh nodes within 4 modules of a finder centre stay pinned to that fit. For modules >= 5 px
(`kMeshFirstPx`) the mesh runs before the re-sample variants; `planarVariants` always runs after it, so flat
blurred codes keep their retries. The pipeline (`findQr`, localize phase 6) also runs the finder on the whole
half-size frame in live mode when level 0 gave no finder-backed QR and nothing read. Frames where nothing reads pay for it.

Rubbed-off ink: a crease leaves a thin line brighter than the paper. On mesh grids, a light-looking module crossed by
such a line is judged by its 9 darkest of 25 samples, at half confidence. `QrSoftCodewords` holds the clearest grid of a
call (mean codeword confidence, `quality`); `QrFusionAccumulator` weights grids by `quality` squared, takes a better grid
of the same frame, and gives way to a different format after 3 frames in a row.

Thin ink and cut labels (foil), live only: `localizeQR(thinInk)` is the pipeline's last whole-frame look. When the
nominal 1:1:3:1:1 scan forms no triple, `findOddFinders` scans the same binary image again, first with `ratioInk`: ink
that prints too thin or too bold moves both edges of a dark run, so the distances between like edges stay 2:4:4:2. Then,
within 40 modules of the best hits, with one outer ring open (the label is cut at the finder and the ring runs into a
dark background). A hit needs 2.2 rows per module. `QrOptions::thinInk` does the same in the last `findFinderNear` pass.
The pipeline also allows the warp mesh when the code itself is free of saturated pixels (foil shines around it).
