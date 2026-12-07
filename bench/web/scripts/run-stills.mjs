#!/usr/bin/env node
// Still-image runner for the open-source comparators (P2.5): headless Chrome, one page, one image at a time.
//   node scripts/run-stills.mjs --engine zbar-wasm|jsqr|quagga2|zxing-wasm --suite quick|full|zxing [--repeat 3] [--limit N]
//                               [--buckets a,b] [--out ../report/baselines/<engine>-quick.json]
// Output: the same JSON schema as bench/cli (se-bench), so report.py / scoreboard.py read it unchanged.
// Single-symbology engines (jsqr = QR, quagga2 = Code 128) only run, and are only scored on, their own symbology
// plus the negatives; other items are n/a (not counted as misses). Top-level "supports" lists the symbologies.
import { createServer } from "node:http";
import { readFileSync, existsSync, statSync, writeFileSync, mkdirSync } from "node:fs";
import { dirname, extname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { loadavg } from "node:os";
import { chromium } from "playwright";

const root = resolve(dirname(fileURLToPath(import.meta.url)), "..");
const benchDir = resolve(root, "..");
const args = process.argv.slice(2);
const opt = (n, d) => { const i = args.indexOf("--" + n); return i >= 0 ? args[i + 1] : d; };
const engine = opt("engine");
const suite = opt("suite", "quick");
const repeat = Number(opt("repeat", 3));
const limit = Number(opt("limit", 0));
const bucketFilter = opt("buckets", "");
const SUPPORT = { "zbar-wasm": ["qr", "code128"], "zxing-wasm": ["qr", "code128"], jsqr: ["qr"], quagga2: ["code128"] };
const DESC = {
  "zbar-wasm": "ZBar 0.23 via @undecaf/zbar-wasm 0.11.0 (LGPL-2.1+, bench devDependency only), QR + Code 128 enabled, headless Chrome main thread",
  "zxing-wasm": "zxing-wasm 3.1.8 (zxing-cpp in WASM), readBarcodes QR|Code128, TextMode Plain, headless Chrome main thread",
  jsqr: "jsQR 1.4.0 (Apache-2.0), QR only, inversionAttempts attemptBoth, headless Chrome main thread",
  quagga2: "@ericblade/quagga2 1.14.1 (MIT), Code 128 only, decodeSingle locate:true numOfWorkers:0 (timing includes its image load), headless Chrome",
};
if (!SUPPORT[engine]) { console.error("usage: --engine " + Object.keys(SUPPORT).join("|")); process.exit(2); }
const supports = SUPPORT[engine];
const suiteDir = suite === "quick" || suite === "full" ? join(benchDir, "datasets", "synth-" + suite) : suite === "zxing" ? join(benchDir, "datasets", "zxing-samples") : resolve(suite);
const suiteName = suite === "zxing" ? "zxing-samples" : suite;
const out = resolve(opt("out", join(benchDir, "out", `${engine}-${suiteName}.json`)));

const esc = (s) => {
  const N = ["NUL","SOH","STX","ETX","EOT","ENQ","ACK","BEL","BS","HT","LF","VT","FF","CR","SO","SI","DLE","DC1","DC2","DC3","DC4","NAK","SYN","ETB","CAN","EM","SUB","ESC","FS","GS","RS","US","DEL"];
  return [...s].map((ch) => { const c = ch.codePointAt(0); return c < 32 || c === 127 ? `<${N[c === 127 ? 32 : c]}>` : ch; }).join("");
};
// UTF-8 bytes seen as Latin-1 would break non-ASCII text equally for every engine; compare as decoded strings.

// ---- manifests (same selection rules as se-bench)
const bucketsAll = JSON.parse(readFileSync(join(suiteDir, "suite.json"), "utf8")).buckets;
const items = [], bucketOrder = [];
for (const b of bucketsAll) {
  if (bucketFilter && !("," + bucketFilter + ",").includes("," + b + ",")) continue;
  const m = JSON.parse(readFileSync(join(suiteDir, b, "manifest.json"), "utf8"));
  let its = m.items;
  if (limit > 0 && its.length > limit) { const step = its.length / limit; its = Array.from({ length: limit }, (_, k) => its[Math.floor(k * step)]); }
  bucketOrder.push(m.bucket);
  for (const it of its) items.push({ bucket: m.bucket, file: it.file, path: `/data/${encodeURIComponent(b)}/${encodeURIComponent(it.file)}`, symbology: it.symbology ?? null,
    positive: !!it.symbology, expected: it.text_escaped ?? esc(it.text ?? "") });
}
// n/a filter: run only own-symbology positives and all negatives
const runItems = items.filter((it) => !it.positive || supports.includes(it.symbology));

// ---- static server
const MIME = { ".html": "text/html", ".js": "text/javascript", ".mjs": "text/javascript", ".wasm": "application/wasm", ".png": "image/png", ".json": "application/json" };
const MAP = [["/lib/jsqr/", join(root, "node_modules/jsqr/")], ["/lib/quagga/", join(root, "node_modules/@ericblade/quagga2/")],
  ["/lib/zbar/", join(root, "node_modules/@undecaf/zbar-wasm/")], ["/lib/zxing-wasm/", join(root, "node_modules/zxing-wasm/")],
  ["/data/", suiteDir + "/"], ["/", root + "/"]];
const server = createServer((req, res) => {
  const u = decodeURIComponent(req.url.split("?")[0]);
  for (const [pre, dir] of MAP) if (u.startsWith(pre)) {
    const f = join(dir, u.slice(pre.length));
    if (f.startsWith(dir) && existsSync(f) && statSync(f).isFile()) { res.writeHead(200, { "content-type": MIME[extname(f)] ?? "application/octet-stream" }); return res.end(readFileSync(f)); }
  }
  res.writeHead(404); res.end();
});
await new Promise((r) => server.listen(0, "127.0.0.1", r));
const base = `http://127.0.0.1:${server.address().port}`;

const launch = { headless: true };
if (process.env.CHROME_PATH) launch.executablePath = process.env.CHROME_PATH; else launch.channel = "chrome";
const browser = await chromium.launch(launch);
const page = await browser.newPage();
page.on("pageerror", (e) => console.error("[pageerror]", e.message));
await page.goto(base + "/stills.html");
await page.waitForFunction(() => window.__ready === true, null, { timeout: 30000 });
const t0 = Date.now();
const load0 = loadavg()[0];
// chunked so progress shows and a crash loses little
const CH = 100, res = [];
const paths = runItems.map((i) => i.path);
for (let i = 0; i < paths.length; i += CH) {
  const part = await page.evaluate(([e, p, r]) => window.runStills(e, p, r), [engine, paths.slice(i, i + CH), repeat]);
  res.push(...part);
  process.stderr.write(`\r  ${res.length}/${paths.length}`);
}
process.stderr.write("\n");
const wall = (Date.now() - t0) / 1000;
const load1 = loadavg()[0];
await browser.close(); server.close();

// ---- aggregate (mirrors cli/src/main.cpp)
const pct = (v, p) => { if (!v.length) return 0; const s = [...v].sort((a, b) => a - b); const idx = p * (s.length - 1); const lo = Math.floor(idx), hi = Math.ceil(idx); return s[lo] + (s[hi] - s[lo]) * (idx - lo); };
const rnd = (v, n) => Number(v.toFixed(n));
const outcomes = runItems.map((it, i) => {
  const r = res[i]; let ok = false, nFalse = 0, got = "";
  for (const d of r.det) {
    const e = esc(d.text);
    if (it.positive && e === it.expected && d.sym === it.symbology) ok = true;
    else { nFalse++; if (got.length < 512) got += (got ? " | " : "") + d.sym + ":" + e; }
  }
  return { it, ok, nFalse, got, nResults: r.det.length, ms: r.ms, err: r.err };
});
function agg(list, withStages) {
  const a = { n: list.length, n_pos: 0, read: 0, results: 0, false_reads: 0, false_read_images: 0 }, ms = [], bySym = {};
  for (const o of list) {
    if (o.it.positive) { a.n_pos++; a.read += o.ok; const s = (bySym[o.it.symbology] ??= { n: 0, read: 0 }); s.n++; s.read += o.ok; }
    a.results += o.nResults; a.false_reads += o.nFalse; a.false_read_images += o.nFalse > 0; ms.push(o.ms);
  }
  const mean = ms.length ? ms.reduce((x, y) => x + y, 0) / ms.length : 0;
  const o = { n: a.n, n_pos: a.n_pos, read: a.read, read_rate: a.n_pos ? rnd(a.read / a.n_pos, 4) : null, results: a.results,
    false_reads: a.false_reads, false_read_images: a.false_read_images, false_read_rate: a.results ? rnd(a.false_reads / a.results, 6) : 0,
    ms_mean: rnd(mean, 3), ms_median: rnd(pct(ms, 0.5), 3), ms_p95: rnd(pct(ms, 0.95), 3), load_failed: 0, by_symbology: {} };
  for (const k of Object.keys(bySym).sort()) o.by_symbology[k] = { n: bySym[k].n, read: bySym[k].read, read_rate: rnd(bySym[k].read / bySym[k].n, 4) };
  return o;
}
const buckets = {};
for (const b of bucketOrder) buckets[b] = agg(outcomes.filter((o) => o.it.bucket === b));
const HARD_X = new Set(["clean", "negatives", "angle-0", "small-module-3px"]);
const doc = {
  schema: 1, tool: "run-stills.mjs", engine, engine_description: DESC[engine], supports, suite: suiteName, suite_dir: suiteDir,
  date: new Date().toISOString().slice(0, 19), threads: 1, repeat, loadavg_1m: rnd((load0 + load1) / 2, 2), wall_s: rnd(wall, 2), limit,
  note: "n/a: images of unsupported symbologies are not run and not counted. Timing: browser main thread, headless Chrome, repeat = fastest of N.",
  bucket_order: bucketOrder, buckets,
  overall: agg(outcomes), hard: agg(outcomes.filter((o) => !HARD_X.has(o.it.bucket))),
  images: outcomes.map((o) => { const r = [o.it.bucket + "/" + o.it.file, o.ok ? 1 : 0, rnd(o.ms, 2), o.nFalse]; if (o.nFalse) r.push(o.got); return r; }),
};
mkdirSync(dirname(out), { recursive: true });
writeFileSync(out, JSON.stringify(doc));
console.log(`${engine} ${suiteName}: overall ${doc.overall.read}/${doc.overall.n_pos} hard ${doc.hard.read_rate} false ${doc.overall.false_reads} med ${doc.overall.ms_median}ms p95 ${doc.overall.ms_p95}ms load ${doc.loadavg_1m} wall ${wall.toFixed(0)}s errs ${outcomes.filter((o) => o.err).length}\nwrote ${out}`);
