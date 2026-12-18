// P1.6 demo: live scanning with backend switch, overlay, telemetry, torch and record mode.
import { createScanner, detectCapabilities, drawQuads, type BackendKind, type FramePath, type Scanner, type ScanResult, type Telemetry } from "@leomarzochi/squint";
import { ClipWriter } from "@leomarzochi/squint/clip";

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const video = $<HTMLVideoElement>("video");
const overlay = $<HTMLCanvasElement>("overlay");
const statusEl = $<HTMLSpanElement>("status");
const resumeBtn = $<HTMLButtonElement>("resume");
resumeBtn.onclick = () => { resumeBtn.hidden = true; scanner?.resume(); };
const resultsEl = $<HTMLUListElement>("results");
const telEl = $<HTMLPreElement>("telemetry");
const hudEl = $<HTMLDivElement>("hud");
// ?path=worker-mstp|mstp|videoframe|webgl|bitmap forces the frame path (A/B on a phone); default auto.
const forcedPath = new URLSearchParams(location.search).get("path") as FramePath | null;
const torchBtn = $<HTMLButtonElement>("torch");
const recBtn = $<HTMLButtonElement>("rec");
const recInfo = $<HTMLSpanElement>("recInfo");

let scanner: Scanner | null = null;
let live: { r: ScanResult; at: number }[] = [];
let torchOn = false;
let recorder: { w: ClipWriter; maxMs: number; t0: number } | null = null;

function setStatus(msg: string, err = false): void {
  statusEl.textContent = msg;
  statusEl.className = err ? "err" : "";
}

const fmt = (n: number, d = 1) => (Number.isFinite(n) ? n.toFixed(d) : "-");

function renderTelemetry(t: Telemetry): void {
  if (!$<HTMLInputElement>("debug").checked) { hudEl.textContent = ""; return; }
  const s = t.stageMs;
  const info = scanner?.info;
  const a = t.acquireMs;
  const ps = t.processSize ? ` → ${t.processSize.w}x${t.processSize.h}` : "";
  // Compact perf HUD over the video, made for screenshots.
  hudEl.textContent = [
    `${t.framePath ?? "?"} (${t.ingestPath ?? "?"})  ${t.variant}  tier ${t.tier}`,
    `${t.frameWidth}x${t.frameHeight}${ps}  ${fmt(t.fps, 0)} fps  drop ${t.droppedFrames}`,
    `acquire main ${fmt(a?.main ?? NaN)}  worker ${fmt(a?.worker ?? NaN)} ms`,
    `engine ${fmt(t.engineMs ?? NaN)} ms  latency ${fmt(t.latencyMs ?? NaN, 0)} ms`,
    `${t.duty ?? "?"} @ ${t.rateFps ? t.rateFps + " fps cap" : "uncapped"}  throttled ${t.throttledFrames ?? 0}${t.paused ? "  PAUSED" : ""}`,
    `TTFR ${t.ttfrMs != null ? fmt(t.ttfrMs, 0) + " ms" : "-"}  coi ${self.crossOriginIsolated}`,
  ].join("\n");
  telEl.textContent = [
    `path     ${t.framePath ?? "?"}   acquire main ${fmt(a?.main ?? NaN, 2)} ms  worker ${fmt(a?.worker ?? NaN, 2)} ms   engine ${fmt(t.engineMs ?? NaN)} ms`,
    `ttfr     ${t.ttfrMs != null ? fmt(t.ttfrMs, 0) + " ms" : "-"}   latency ${fmt(t.latencyMs ?? NaN, 0)} ms`,
    `backend  ${t.backend ?? "?"}   variant ${t.variant}   tier ${t.tier}`,
    `frame    ${t.frameWidth}x${t.frameHeight}  path ${t.ingestPath ?? "?"}  src ${info?.frameSource ?? "?"}`,
    `fps      ${fmt(t.fps, 0)}   dropped ${t.droppedFrames}`,
    `ms       ingest ${fmt(s.ingest)}  stats ${fmt(s.stats)}  track ${fmt(s.track)}`,
    `         localize ${fmt(s.localize)}  decode ${fmt(s.decode)}  total ${fmt(s.total)}`,
    `luma     ${fmt(t.meanLuma)}   noise σ ${fmt(t.noiseSigma)}   glare ${fmt(t.saturatedRatio * 100)}%   sharp ${fmt(t.sharpness, 2)}`,
    t.candidates !== undefined ? `cands    ${t.candidates}` : "",
    `camera   ${scanner?.camera.deviceLabel || "?"}`,
    `bench    ${fmt(info?.benchMs ?? NaN)} ms   ${info?.version ?? ""}`,
  ].filter(Boolean).join("\n");
}

function addResult(r: ScanResult): void {
  live.push({ r, at: performance.now() });
  const li = document.createElement("li");
  li.textContent = r.text;
  const small = document.createElement("small");
  small.textContent = `${r.symbology} · frame ${r.frameId} · ${new Date().toLocaleTimeString()}`;
  li.append(small);
  resultsEl.prepend(li);
  while (resultsEl.children.length > 30) resultsEl.lastElementChild?.remove();
  navigator.vibrate?.(30);
}

function drawLoop(): void {
  const now = performance.now();
  live = live.filter((x) => now - x.at < 800);
  drawQuads(overlay, video, live.map((x) => x.r));
  requestAnimationFrame(drawLoop);
}

function startRecording(): void {
  if (!scanner) return;
  const tags = $<HTMLInputElement>("tags").value.split(",").map((s) => s.trim()).filter(Boolean);
  const expectedText = $<HTMLInputElement>("expected").value.trim();
  const nav = navigator as Navigator & { deviceMemory?: number };
  const w = new ClipWriter({
    source: "demo-record",
    tags,
    notes: $<HTMLInputElement>("notes").value.trim(),
    ...(expectedText ? { expected: [{ symbology: $<HTMLSelectElement>("expectedSym").value as "qr" | "code128", text: expectedText }] } : {}),
    device: {
      userAgent: navigator.userAgent,
      platform: navigator.platform,
      hardwareConcurrency: navigator.hardwareConcurrency,
      deviceMemory: nav.deviceMemory,
      screen: `${screen.width}x${screen.height}@${devicePixelRatio}`,
      cameraLabel: scanner.camera.deviceLabel,
      cameraSettings: scanner.camera.settings,
      backend: scanner.info.backend,
      variant: scanner.info.variant,
      tier: scanner.info.tier,
      frameSource: scanner.info.frameSource,
    },
  });
  recorder = { w, maxMs: Number($<HTMLInputElement>("maxSec").value || 6) * 1000, t0: performance.now() };
  scanner.setConfig({ debug: { echoFrames: true, skipDecode: $<HTMLInputElement>("recordOnly").checked } });
  recBtn.textContent = "■ Stop";
  recInfo.className = "rec-on";
}

function stopRecording(): void {
  const rec = recorder;
  recorder = null;
  scanner?.setConfig({ debug: { echoFrames: false, skipDecode: false } });
  recBtn.textContent = "● Record";
  recInfo.className = "";
  if (!rec || rec.w.frameCount === 0) {
    recInfo.textContent = "nothing recorded";
    return;
  }
  const h = rec.w.header();
  const blob = rec.w.toBlob();
  const a = document.createElement("a");
  const tag = h.tags.length ? h.tags.join("-").replace(/[^\w-]+/g, "_") + "-" : "";
  a.download = `${tag}${new Date().toISOString().replace(/[:.]/g, "-")}.seclip`;
  a.href = URL.createObjectURL(blob);
  a.click();
  setTimeout(() => URL.revokeObjectURL(a.href), 10_000);
  recInfo.textContent = `${h.frameCount} frames ${h.width}x${h.height} @ ${h.fps} fps, ${(blob.size / 1e6).toFixed(1)} MB`;
}

async function start(): Promise<void> {
  await stop();
  const backend = $<HTMLSelectElement>("backend").value as BackendKind;
  setStatus(`loading ${backend}…`);
  $<HTMLButtonElement>("start").disabled = true;
  try {
    const s = await createScanner({
      symbologies: ["qr", "code128"],
      backend,
      wasmBaseUrl: new URL("engine/", document.baseURI).href,
      beep: $<HTMLInputElement>("beep").checked,
      torch: $<HTMLSelectElement>("torchMode").value as "manual" | "auto" | "off",
      createWorker: () => new Worker(new URL("./engine-worker.ts", import.meta.url), { type: "module" }),
    });
    scanner = s;
    s.on("result", addResult);
    s.on("telemetry", renderTelemetry);
    s.on("error", (e) => setStatus(`${e.code}: ${e.message}`, !e.recoverable));
    s.on("power", (p) => {
      if (p.state !== "running") hudEl.textContent = `${p.state} (${p.reason})`;
      resumeBtn.hidden = p.reason !== "camera-lost" || p.state === "running";
    });
    s.on("torch", (t) => {
      torchOn = t.on;
      torchBtn.disabled = !t.supported;
      torchBtn.textContent = t.on ? "Torch off" : "Torch";
      torchBtn.classList.toggle("pulse", t.suggested && !t.on);
    });
    s.on("echo", (f) => {
      if (!recorder) return;
      recorder.w.addFrame(f.y, f.width, f.height, f.timestamp);
      const el = performance.now() - recorder.t0;
      recInfo.textContent = `REC ${recorder.w.frameCount} frames · ${(recorder.w.bytes / 1e6).toFixed(0)} MB · ${(el / 1000).toFixed(1)} s`;
      if (el >= recorder.maxMs) stopRecording();
    });
    await s.attach(video, forcedPath ? { frameSource: forcedPath } : {});
    setStatus(`${s.info.backend} · ${s.info.variant} (${s.info.variantReason}) · tier ${s.info.tier} · ${s.info.frameSource} · ${s.camera.deviceLabel}`);
    $<HTMLButtonElement>("stop").disabled = false;
    recBtn.disabled = false;
  } catch (e) {
    const err = e as { code?: string; message?: string };
    setStatus(`${err.code ?? "error"}: ${err.message ?? String(e)}${backend === "se" ? " — is dist/engine built? try zxing-wasm" : ""}`, true);
    await stop();
  } finally {
    $<HTMLButtonElement>("start").disabled = false;
  }
}

async function stop(): Promise<void> {
  if (recorder) stopRecording();
  const s = scanner;
  scanner = null;
  await s?.destroy();
  hudEl.textContent = "";
  $<HTMLButtonElement>("stop").disabled = true;
  torchBtn.disabled = true;
  recBtn.disabled = true;
}

$<HTMLButtonElement>("start").onclick = () => void start();
$<HTMLButtonElement>("stop").onclick = () => void stop().then(() => setStatus("stopped"));
$<HTMLSelectElement>("backend").onchange = () => { if (scanner) void start(); };
$<HTMLSelectElement>("torchMode").onchange = () => scanner?.setConfig({ torch: $<HTMLSelectElement>("torchMode").value as "manual" | "auto" | "off" });
torchBtn.onclick = async () => { if (scanner) await scanner.setTorch(!torchOn); };
recBtn.onclick = () => (recorder ? stopRecording() : startRecording());
const beepBox = $<HTMLInputElement>("beep");
try { beepBox.checked = localStorage.getItem("wse.demo.beep") !== "0"; } catch { /* storage blocked */ }
beepBox.onchange = () => {
  try { localStorage.setItem("wse.demo.beep", beepBox.checked ? "1" : "0"); } catch { /* ignore */ }
  scanner?.setConfig({ beep: beepBox.checked });
};
$<HTMLInputElement>("debug").onchange = (e) => ($<HTMLElement>("debugPanel").hidden = !(e.target as HTMLInputElement).checked);

void detectCapabilities().then((c) => {
  $<HTMLDivElement>("caps").textContent =
    `simd ${c.simd} · threads ${c.threads} (crossOriginIsolated ${self.crossOriginIsolated}) · MSTP ${c.mstp} · BarcodeDetector ${c.barcodeDetector} · cores ${navigator.hardwareConcurrency}`;
  if (!c.barcodeDetector) ($<HTMLSelectElement>("backend").querySelector('option[value="native"]') as HTMLOptionElement).disabled = true;
});
requestAnimationFrame(drawLoop);
