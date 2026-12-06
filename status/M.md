# M status
- done: docs/08 (SE_PIPE 0x40/0x80, flags bit0 Code128, weak C128 +1 frame), js types: ScanResult.inverted/mirrored/gs1, SE_PIPE.fallbackLoc/budgetCapped, decodePipelineFlags, decodeResultFlags
- tests: +2 in js/test/se-wasm.test.ts. npm test 76/76 pass. typecheck ok.
- dist rebuilt (npm run build). size ok: wrapper 25.8/30 KB, wasm 395-408/470 KB.
- no js CHANGELOG exists, none added.
- note: docs section appended at end of docs/08 (was last section ABI v2? check order ok).
## Requests
- none
