# M status
- done: docs/08 (SE_PIPE 0x40/0x80, flags bit0 Code128, weak C128 +1 frame), js types: ScanResult.inverted/mirrored/gs1, SE_PIPE.fallbackLoc/budgetCapped, decodePipelineFlags, decodeResultFlags
- tests: +2 in js/test/se-wasm.test.ts. npm test 76/76 pass. typecheck ok.
- dist rebuilt (npm run build). size ok: wrapper 25.8/30 KB, wasm 395-408/470 KB.
- no js CHANGELOG exists, none added.
- note: docs section appended at end of docs/08 (was last section ABI v2? check order ok).
## Requests
- none

# M: ML v3 (motion-blur retrain) - NOT activated, v1 stays
- why v2 failed: motion only 30% of mix, x0.35 in train_small -> motion-8 85.5->80.3 (model, not FP filter).
- v3: v2 fp32 + train_motion (12k, motion 3-15px always, 12% neg w/ motion), 1500 steps lr5e-4, QAT 400 (workers 0), calib on val_syn/small/neg/motion, min_score 0.3 min_calib 0.03. run: ml/localizer/run_v3.sh. qat.py persistent_workers fix.
- model.h: SE_ML_USE_V3 ifdef for A/B (default v1). build/M-v1 vs build/M-v3 same tree.
- ml-only quick recall v1->v3: small-1.5 75.0->92.1, small-1.2 51.3->69.7; motion-2/5/8 100->98.7, clean 100->97.4; FP/frame up most buckets.
- e2e quick (side by side, repeat 3): overall 83.91->84.11, hard 81.86->82.09, 0 false. small-1.5 85.5->90.8, small-1.2 18.4->22.4, contrast-25 +1.3.
  FAIL: blur-motion-8 85.5->81.6 (-3 img), contrast-10 23.7->21.1, defocus-2 -1. p95 flags: motion-5 +24%, defocus-2 +44%, glare-stripe +20% (load noise likely).
- gate fail -> v1 kept. WASM/size/runtime not run (same arch: 28.0k params, same cost).
- motion data did not fix motion-8: loss likely FP-filter/candidate ranking or v2 small-module bias, not lack of motion data. Next: train from v1 fp32 (not v2) w/ motion + small mix, or sweep min_score/min_calib on e2e motion-8.
## Requests
- none
