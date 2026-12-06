# bench/web: browser harness (P2.4 / P2.5)

Replays recorded or synthetic clips through the **real** Scanner → worker → backend path, using a fake
camera (`canvas.captureStream(0)` + `requestFrame()` at each clip timestamp → MediaStreamTrackProcessor).

```sh
cd bench/web && npm install
npm run gen-clips                       # 6 synthetic .seclip + 1 .y4m → clips/synthetic (deterministic)
node scripts/run-replay.mjs --backend se,zxing --require-read            # headless Chrome, JSON → results/
node scripts/run-replay.mjs --clips ~/clips/real --backend se --variant simd-st --out results/real.json
npm run dev                             # http://localhost:8891/replay.html (pick a served clip or drop a file)
```

- Backends: `se` (ours, `dist/engine/engine-<variant>.js`), `zxing` (zxing-wasm 3.1.8, vanilla zxing-cpp),
  `native` (BarcodeDetector). `--variant auto|simd-mt|simd-st|scalar-st` applies to `se`.
- Per clip and backend the JSON holds: `read`, `firstReadFrameIndex`, `framesToFirstRead`,
  `timeToFirstReadMs` (from clip frame 0), `timeToFirstReadFromAttachMs`, `wrongReads`, every read with its
  clip frame index, `perFrameMs` (total per processed frame), per-stage median/p95, drops and scanner info.
- The runner does one discarded warm-up replay per backend (a cold Vite dev server transforms the worker
  on first request). Pass `--no-warmup` to skip it.
- It uses the installed Google Chrome (`channel: "chrome"`). Set `CHROME_PATH=...` or pass `--browser chromium`
  after `npx playwright install chromium`.
- `--speed 2` replays at 2x. TTFR is then in wall-clock ms, not clip ms.
- Clip format: [CLIP_FORMAT.md](CLIP_FORMAT.md). Real clips come from the demo's record mode.
- Comparators are open-source scanners only (docs/07).

Known limitation: in headless desktop Chrome on macOS, `BarcodeDetector.detect()` never settles, so
`native` shows `framesProcessed: 0`. On clips longer than 5 s, the worker watchdog reports it as
`worker-crashed`. Use the `native` comparator on Android Chrome.
