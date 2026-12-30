# R-live: live vs still gap + se-bench live reset

## Bench fix
- ours-live kept one engine over all suite images: tracks + 1.5 s cooldown leaked. New `Engine::reset()` (untimed, new engine) before each image and each `--repeat` pass. Soak never calls it.
- `--live-twice` quick 1419 -> 1529, zxing-samples 78 -> 142. Old live-twice figures (S1, S4, S7) are not comparable.
- Fresh engine = frames 1-2 only: the every-4th-frame full zxing pass never runs in `--live-twice` (21 quick + 9 zxing-samples reads a real clip gets by frame 4).

## Gap still -> live (reads lost; quick 156, zxing-samples 13; each image counted once, first cause in this order)
| cause | quick | zxing-samples |
|---|---|---|
| QR deblur gate (sharp >= 0.45, noise hides the blur) | 37 | 0 |
| C128 stretch / CLAHE contrast gate | 22 | 1 |
| zxing full-frame cadence (bench artefact, above) | 21 | 9 |
| no whole-frame QR finder in live (ML ROIs only) | 16 | 0 |
| C128 level-1 gate on sharp frames | 6 | 0 |
| zxing tryHarder / rotate / invert | 4 | 3 |
| QR mesh under glare / minSlack 2 | 2 | 0 |
| zxing on the deblurred C128 crop (false-read gate, keep) | 42 | 0 |
| several gates together | 6 | 0 |
- 0 reads alone: weak 2-frame confirmation, sauvola rotation, crop level 1, tracker. nCand 4 vs 8: +1. maxLevel is 6 on the default tier.

## Changes (core/api/pipeline.cpp, live only)
- QR deblur up to sharp 0.7 when the crop's motion PSF is >= 5 px, conf >= 0.35.
- C128 stretch / CLAHE at any contrast when level 0 anchored >= 4 symbols.
- live quick 1529 -> 1582 (+53 -0), zxing-samples 142 -> 143, 0 false. Still 1676 / 155 unchanged.
- cost on soak negatives (640x360, native): deblur +0.3 ms, stretch + CLAHE +0.4 ms per frame.
- soak 50k deterministic, default seed and 20261208: 0 false each. The thresholds were tuned on synth-quick.
- 30 ms budget: quick 1511, 1514 -> 1524, 1540 (two runs each, loaded host, blurry-frame 12 ms cap off); median ms unchanged within noise.

## Not done (recommendations)
- QR-only full-frame zxing every frame (or every 2nd): ~+0.2 ms median at 640x360 native, up to 21 + 9 reads 1-3 frames earlier. Not measured at 720p.
- whole-frame QR finder: +36 / -11 reads, but +30 ms/frame without a deadline (fake candidates run the cascade). Only worth it with few candidates or a low cadence.
- C128 level 1 on sharp frames: +10 reads, ~+2.4 ms/frame.
