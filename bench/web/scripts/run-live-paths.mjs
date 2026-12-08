#!/usr/bin/env node
// Frame-path benchmark on the browser's own camera: WebKit mock camera (NV12, like iOS), Chromium fake device.
// Usage: node scripts/run-live-paths.mjs [--browser webkit,chromium] [--paths auto,worker-mstp,videoframe,webgl,bitmap]
//                                       [--seconds 5] [--tier high] [--out results/live-paths.json]
// No barcodes in these streams: it measures acquire / engine ms and fps per path, not reads.
import { mkdirSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { chromium, firefox, webkit } from "playwright";
import { createServer } from "vite";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const argv = process.argv.slice(2);
const opt = (k, d) => { const i = argv.indexOf(`--${k}`); return i >= 0 && argv[i + 1] ? argv[i + 1] : d; };
const browsers = opt("browser", "webkit,chromium").split(",");
const paths = opt("paths", "auto,worker-mstp,mstp,videoframe,webgl,bitmap").split(",");
const seconds = Number(opt("seconds", 5));
const tier = opt("tier", "high");
const res = opt("res", "720");
const power = opt("power", "off");
const outFile = resolve(opt("out", join(root, "results/live-paths.json")));

const server = await createServer({ configFile: join(root, "vite.config.ts"), root, logLevel: "warn", server: { port: 0, host: "127.0.0.1" } });
await server.listen();
const base = server.resolvedUrls.local[0];
const results = [];
try {
  for (const bn of browsers) {
    const bt = bn === "webkit" ? webkit : bn === "firefox" ? firefox : chromium;
    const launch = bn === "chromium"
      ? { args: ["--use-fake-device-for-media-stream", "--use-fake-ui-for-media-stream", "--autoplay-policy=no-user-gesture-required"] }
      : bn === "firefox" ? { firefoxUserPrefs: { "media.navigator.streams.fake": true, "media.navigator.permission.disabled": true } } : {};
    const browser = await bt.launch(launch);
    const ctx = await browser.newContext(bn === "chromium" ? { permissions: ["camera"] } : {});
    for (const p of paths) {
      const page = await ctx.newPage();
      let r;
      try {
        await page.goto(`${base}replay.html?live=${seconds}&path=${p}&tier=${tier}&res=${res}&power=${power}`);
        await page.waitForFunction(() => window.__replayDone === true, null, { timeout: (seconds + 30) * 1000 });
        r = await page.evaluate(() => window.__liveResult);
      } catch (e) { r = { error: String(e) }; }
      results.push({ browser: bn, forced: p, ...r });
      const f = (x) => (typeof x === "number" ? x.toFixed(1) : "-");
      console.log(`${bn.padEnd(8)} ${p.padEnd(11)} -> ${String(r.path ?? "-").padEnd(11)} ${String(r.ingestPath ?? "-").padEnd(12)} ${r.frame ?? "-"}  fps=${f(r.fps)}  acqMain=${f(r.acquireMainMs)}  acqWorker=${f(r.acquireWorkerMs)}  engine=${f(r.engineMs)}  latency=${f(r.latencyMs)}  drop=${r.droppedFrames ?? "-"}  thr=${r.throttledFrames ?? "-"} ${r.duty ?? ""}${r.error ? "  ERR " + r.error : ""}`);
      await page.close();
    }
    await browser.close();
  }
} finally {
  await server.close();
}
mkdirSync(dirname(outFile), { recursive: true });
writeFileSync(outFile, JSON.stringify({ createdAt: new Date().toISOString(), seconds, tier, results }, null, 2));
console.log(`wrote ${outFile}`);
