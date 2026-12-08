#!/usr/bin/env node
// Runs replay.html headless (desktop Chrome via Playwright) for every clip in a folder and backend.
// Usage:
//   node scripts/run-replay.mjs [--clips clips/synthetic] [--backend zxing,se] [--out results/replay.json]
//                               [--variant auto|simd-mt|simd-st|scalar-st] [--speed 1] [--headed] [--require-read] [--timeout 60000]
// Uses the installed Google Chrome (channel "chrome"); set CHROME_PATH or --browser chromium to change.
import { existsSync, mkdirSync, readdirSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { chromium, firefox, webkit } from "playwright";
import { createServer } from "vite";

const here = dirname(fileURLToPath(import.meta.url));
const root = resolve(here, "..");
const argv = process.argv.slice(2);
const flag = (k) => argv.includes(`--${k}`);
const opt = (k, d) => {
  const i = argv.indexOf(`--${k}`);
  return i >= 0 && argv[i + 1] && !argv[i + 1].startsWith("--") ? argv[i + 1] : d;
};

const clipsDir = resolve(opt("clips", join(root, "clips/synthetic")));
const backends = opt("backend", "zxing").split(",").filter(Boolean);
const outFile = resolve(opt("out", join(root, `results/replay-${new Date().toISOString().replace(/[:.]/g, "-")}.json`)));
const timeout = Number(opt("timeout", 60000));
const speed = Number(opt("speed", 1));
const variant = opt("variant", "auto");
// Frame path forced via attach({ frameSource }) (auto = the scanner's own choice).
const framePath = opt("path", "auto");
// Upscale the clips in the fake camera (3 = 1920x1080 from the 640x360 clips): realistic acquire cost.
const scale = Number(opt("scale", 1));
const tier = opt("tier", "mid");
const res = opt("res", "720");
const power = opt("power", "off"); // off = uncapped; default = the scanner's shipped rate cap + idle cycle
const browserName = opt("browser", "chrome");

if (!existsSync(clipsDir)) {
  console.error(`clips dir not found: ${clipsDir} (run: npm run gen-clips)`);
  process.exit(2);
}
const clips = readdirSync(clipsDir).filter((f) => /\.(seclip|y4m)$/.test(f)).sort();
if (!clips.length) {
  console.error(`no .seclip/.y4m in ${clipsDir}`);
  process.exit(2);
}
if (backends.includes("se") && !existsSync(resolve(root, "../../dist/engine"))) {
  console.warn("warning: dist/engine does not exist yet; backend 'se' will fail to load");
}

process.env.CLIPS_DIR = clipsDir;
const server = await createServer({
  configFile: join(root, "vite.config.ts"),
  root,
  logLevel: "warn",
  server: { port: 0, host: "127.0.0.1", strictPort: false },
});
await server.listen();
const base = server.resolvedUrls.local[0];

const isChromium = browserName === "chrome" || browserName === "chromium";
const launch = { headless: !flag("headed") };
if (isChromium) launch.args = ["--autoplay-policy=no-user-gesture-required"];
if (process.env.CHROME_PATH && isChromium) launch.executablePath = process.env.CHROME_PATH;
else if (browserName === "chrome") launch.channel = "chrome";
const browserType = isChromium ? chromium : browserName === "webkit" ? webkit : browserName === "firefox" ? firefox : null;
if (!browserType) {
  console.error(`unknown --browser ${browserName} (chrome|chromium|webkit|firefox)`);
  process.exit(2);
}
const browser = await browserType.launch(launch);
const results = [];
let failed = false;
try {
  const ctx = await browser.newContext();
  if (!flag("no-warmup")) {
    // A cold Vite dev server transforms the worker + zxing-wasm on first request (seconds), which
    // would distort the first clip's numbers. Run one discarded replay per backend first.
    for (const backend of backends) {
      const page = await ctx.newPage();
      try {
        await page.goto(`${base}replay.html?auto=1&backend=${backend}&speed=4&clip=${encodeURIComponent(`/clips/${clips[0]}`)}`);
        await page.waitForFunction(() => window.__replayDone === true, null, { timeout });
      } catch { /* the real run reports errors */ }
      await page.close();
    }
  }
  for (const backend of backends) {
    for (const clip of clips) {
      const page = await ctx.newPage();
      const logs = [];
      page.on("console", (m) => logs.push(`[${m.type()}] ${m.text()}`));
      page.on("pageerror", (e) => logs.push(`[pageerror] ${e.message}`));
      const url = `${base}replay.html?auto=1&backend=${backend}&variant=${variant}&speed=${speed}&path=${framePath}&scale=${scale}&tier=${tier}&res=${res}&power=${power}&clip=${encodeURIComponent(`/clips/${clip}`)}`;
      let r;
      try {
        await page.goto(url);
        await page.waitForFunction(() => window.__replayDone === true, null, { timeout });
        r = await page.evaluate(() => window.__replayResult);
      } catch (e) {
        r = { clip, backend, ok: false, error: String(e) };
      }
      if (!r.ok || r.error) r.consoleTail = logs.slice(-15);
      results.push(r);
      const pf = r.perFrameMs ?? [];
      const med = pf.length ? [...pf].sort((a, b) => a - b)[pf.length >> 1] : NaN;
      console.log(
        `${backend.padEnd(6)} ${clip.padEnd(34)} ${r.read ? "READ" : "miss"}  ` +
          `f2fr=${String(r.framesToFirstRead ?? "-").padStart(3)}  ttfr=${r.timeToFirstReadMs != null ? r.timeToFirstReadMs.toFixed(0).padStart(5) + "ms" : "    -  "}  ` +
          `proc=${String(r.framesProcessed ?? 0).padStart(3)}/${r.frameCount ?? "?"}  drop=${r.framesDropped ?? "-"}  ` +
          `med=${Number.isFinite(med) ? med.toFixed(1) : "-"}ms  wrong=${r.wrongReads ?? "-"}` +
          (r.timing ? `  path=${r.timing.framePath}  acqMain=${r.timing.acquireMainMs.toFixed(1)}  acqWorker=${r.timing.acquireWorkerMs.toFixed(1)}  engine=${r.timing.engineMs.toFixed(1)}  fps=${r.timing.fps.toFixed(1)}` : `  ingest=${(r.stageMs?.ingest?.median ?? NaN).toFixed(1)}`) +
          `${r.error ? "  ERR " + r.error : ""}`,
      );
      if (!r.ok || (flag("require-read") && r.expected?.length && !r.read)) failed = true;
      await page.close();
    }
  }
} finally {
  await browser.close();
  await server.close();
}
mkdirSync(dirname(outFile), { recursive: true });
writeFileSync(outFile, JSON.stringify({ createdAt: new Date().toISOString(), browser: browserName, framePath, scale, tier, res, power, clipsDir, backends, variant, speed, results }, null, 2));
console.log(`\nwrote ${outFile}`);
process.exit(failed ? 1 : 0);
