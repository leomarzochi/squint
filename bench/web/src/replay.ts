// P2.4 replay page: clip → fake camera → createScanner (real worker + backend) → JSON metrics.
// Automation: replay.html?clip=/clips/<name>&backend=zxing|se|native&speed=1&auto=1
//   window.__replayDone === true when finished; window.__replayResult holds the JSON.
import { createScanner, type Variant, type BackendKind, type FramePath, type Scanner, type ScanResult, type StageName, type Telemetry } from "@leomarzochi/squint";
import { decodeClip, type ClipData } from "@leomarzochi/squint/clip";
import { createClipCamera, type FakeCamera } from "./fake-camera";

export interface ReplayResult {
  clip: string;
  backend: BackendKind;
  ok: boolean;
  error?: string;
  width: number;
  height: number;
  frameCount: number;
  fps: number;
  durationMs: number;
  expected: string[];
  /** A correct read happened (or, without ground truth, any read). */
  read: boolean;
  /** 0-based clip frame index whose frame produced the first correct read. */
  firstReadFrameIndex: number | null;
  /** = firstReadFrameIndex + 1 (frames shown up to and including that frame). */
  framesToFirstRead: number | null;
  /** From playback start (clip frame 0 drawn) to the main thread receiving the first correct result. */
  timeToFirstReadMs: number | null;
  /** From attach() resolving (docs/06 definition). */
  timeToFirstReadFromAttachMs: number | null;
  firstReadText: string | null;
  wrongReads: number;
  reads: { text: string; symbology: string; clipFrameIndex: number; atMs: number }[];
  framesProcessed: number;
  framesDropped: number;
  perFrameMs: number[];
  stageMs: Record<StageName, { median: number; p95: number }>;
  info: Scanner["info"] | null;
  /** Frame-path timing (medians over processed frames); absent with scanners older than agent S. */
  timing?: {
    framePath: string;
    ingestPath: string;
    acquireMainMs: number;
    acquireWorkerMs: number;
    engineMs: number;
    latencyMs: number;
    /** Processed frames per second of playback. */
    fps: number;
    /** Scanner-reported attach() → first result. */
    ttfrMs: number | null;
  };
  crossOriginIsolated: boolean;
  userAgent: string;
}

declare global {
  interface Window { __replayDone?: boolean; __replayResult?: ReplayResult; __replay?: (clipUrl: string, backend: BackendKind) => Promise<ReplayResult> }
}

export interface ReplayOptions {
  speed?: number;
  graceMs?: number;
  variant?: Variant;
  /** Upscale the clip (see createClipCamera), e.g. 3 = 1920x1080 from 640x360. */
  scale?: number;
  /** Processing resolution (short side), default 720. */
  resolution?: 720 | 1080;
  /** Use the scanner's default power settings (rate cap, idle duty cycle) instead of uncapped. */
  defaultPower?: boolean;
  /** Forced tier (default mid). */
  tier?: "low" | "mid" | "high";
  /** Force a frame path (attach({ frameSource })); undefined/'auto' = the scanner's choice. */
  path?: string;
}

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const out = $<HTMLPreElement>("out");

function quantile(xs: number[], q: number): number {
  if (!xs.length) return 0;
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.floor(q * (s.length - 1) + 0.5))]!;
}

export async function replayClip(clip: ClipData, name: string, backend: BackendKind, opts: ReplayOptions = {}): Promise<ReplayResult> {
  const h = clip.header;
  const expected = (h.expected ?? []).map((e) => e.text);
  const base: ReplayResult = {
    clip: name, backend, ok: false, width: h.width, height: h.height, frameCount: h.frameCount, fps: h.fps,
    durationMs: h.timestampsMs[h.frameCount - 1] ?? 0, expected, read: false, firstReadFrameIndex: null, framesToFirstRead: null,
    timeToFirstReadMs: null, timeToFirstReadFromAttachMs: null, firstReadText: null, wrongReads: 0, reads: [],
    framesProcessed: 0, framesDropped: 0, perFrameMs: [], stageMs: {} as ReplayResult["stageMs"], info: null,
    crossOriginIsolated: self.crossOriginIsolated, userAgent: navigator.userAgent,
  };
  // Our scanner gets the fake stream via attach({stream}); the getUserMedia override (installFakeGetUserMedia)
  // is for unmodified third-party flows (comparators), where lens re-selection cannot restart it.
  const cam: FakeCamera = createClipCamera(clip, { speed: opts.speed ?? 1, scale: opts.scale ?? 1 });
  let scanner: Scanner | null = null;
  const stages: Record<StageName, number[]> = { ingest: [], stats: [], track: [], localize: [], decode: [], total: [] };
  let lastTel: Telemetry | null = null;
  const tm = { main: [] as number[], worker: [] as number[], engine: [] as number[], latency: [] as number[] };
  try {
    scanner = await createScanner({
      symbologies: ["qr", "code128"],
      backend,
      variant: opts.variant ?? "auto",
      wasmBaseUrl: new URL("/engine/", location.href).href,
      duplicateCooldownMs: 0,
      tier: opts.tier ?? "mid",
      resolution: opts.resolution ?? 720,
      // Path benchmarks run uncapped; power=default measures the shipped rate cap + idle duty cycle.
      ...(opts.defaultPower ? {} : { power: { maxFps: 0, idleFps: 0 } }),
      createWorker: () => new Worker(new URL("./engine-worker.ts", import.meta.url), { type: "module" }),
      debug: { telemetryEveryFrame: true },
    });
    base.info = scanner.info;
    const sc = scanner;
    const errors: string[] = [];
    sc.on("error", (e) => errors.push(`${e.code}: ${e.message}`));
    sc.on("telemetry", (t) => {
      lastTel = t;
      base.perFrameMs.push(t.stageMs.total);
      if (t.acquireMs) { tm.main.push(t.acquireMs.main); tm.worker.push(t.acquireMs.worker); }
      if (t.engineMs !== undefined) tm.engine.push(t.engineMs);
      if (t.latencyMs !== undefined) tm.latency.push(t.latencyMs);
      for (const k of Object.keys(stages) as StageName[]) stages[k].push(t.stageMs[k]);
    });
    let attachedAt = NaN;
    sc.on("result", (r: ScanResult) => {
      const c = cam;
      const idx = c.frameAt(r.timestamp);
      const atMs = performance.now() - c.startedAt;
      base.reads.push({ text: r.text, symbology: r.symbology, clipFrameIndex: idx, atMs });
      const correct = expected.length === 0 || expected.includes(r.text);
      if (!correct) base.wrongReads++;
      if (correct && !base.read) {
        base.read = true;
        base.firstReadFrameIndex = idx;
        base.framesToFirstRead = idx + 1;
        base.timeToFirstReadMs = atMs;
        base.timeToFirstReadFromAttachMs = performance.now() - attachedAt;
        base.firstReadText = r.text;
      }
    });
    const video = $<HTMLVideoElement>("video");
    cam.start();
    const path = opts.path && opts.path !== "auto" ? (opts.path as FramePath) : undefined;
    await sc.attach(video, { stream: cam.stream, ...(path ? { frameSource: path } : {}) });
    attachedAt = performance.now();
    base.info = sc.info;
    await cam.done;
    // let the last in-flight frame finish
    await new Promise((r) => setTimeout(r, opts.graceMs ?? 600));
    base.framesProcessed = base.perFrameMs.length;
    const lt = lastTel as Telemetry | null;
    base.framesDropped = lt?.droppedFrames ?? 0;
    if (lt?.framePath) {
      const playMs = Math.max(1, (cam.drawTimes.at(-1) ?? 0) - cam.startedAt);
      base.timing = {
        framePath: lt.framePath, ingestPath: lt.ingestPath ?? "?",
        acquireMainMs: quantile(tm.main, 0.5), acquireWorkerMs: quantile(tm.worker, 0.5), engineMs: quantile(tm.engine, 0.5),
        latencyMs: quantile(tm.latency, 0.5), fps: (base.perFrameMs.length * 1000) / playMs, ttfrMs: lt.ttfrMs ?? null,
      };
    }
    if (errors.length) base.error = errors.join("; ");
    base.ok = true;
  } catch (e) {
    base.error = (e as Error)?.message ?? String(e);
  } finally {
    cam.stop();
    await scanner?.destroy();
  }
  for (const k of Object.keys(stages) as StageName[]) base.stageMs[k] = { median: quantile(stages[k], 0.5), p95: quantile(stages[k], 0.95) };
  return base;
}

/**
 * Live mode (replay.html?live=5&path=…&tier=high): the browser's own camera (Playwright: WebKit mock camera,
 * Chromium --use-fake-device-for-media-stream) for N seconds. No ground truth; measures the frame path on
 * real camera frames (NV12 on WebKit), which a canvas-backed fake camera cannot reproduce.
 */
async function liveRun(seconds: number, path: string, tier: "low" | "mid" | "high", variant: Variant) {
  const tels: Telemetry[] = [];
  const sc = await createScanner({
    symbologies: ["qr", "code128"], backend: "se", variant, tier,
    resolution: Number(new URLSearchParams(location.search).get("res") ?? 720) as 720 | 1080,
    ...(new URLSearchParams(location.search).get("power") === "default" ? {} : { power: { maxFps: 0, idleFps: 0 } }),
    wasmBaseUrl: new URL("/engine/", location.href).href,
    createWorker: () => new Worker(new URL("./engine-worker.ts", import.meta.url), { type: "module" }),
    debug: { telemetryEveryFrame: true },
  });
  sc.on("telemetry", (t) => tels.push(t));
  const errors: string[] = [];
  sc.on("error", (e) => errors.push(`${e.code}: ${e.message}`));
  const t0 = performance.now();
  await sc.attach($<HTMLVideoElement>("video"), path !== "auto" ? { frameSource: path as FramePath } : {});
  const attachMs = performance.now() - t0;
  await new Promise((r) => setTimeout(r, seconds * 1000));
  const last = tels.at(-1);
  const pick = (f: (t: Telemetry) => number | undefined) => quantile(tels.map(f).filter((x): x is number => x !== undefined), 0.5);
  const res = {
    live: true, path: last?.framePath, ingestPath: last?.ingestPath, info: sc.info, attachMs,
    frame: last ? `${last.frameWidth}x${last.frameHeight}` : null, camera: sc.camera.settings,
    framesProcessed: tels.length, fps: tels.length / seconds, droppedFrames: last?.droppedFrames,
    acquireMainMs: pick((t) => t.acquireMs?.main), acquireWorkerMs: pick((t) => t.acquireMs?.worker),
    engineMs: pick((t) => t.engineMs), latencyMs: pick((t) => t.latencyMs), errors,
    duty: last?.duty, rateFps: last?.rateFps, throttledFrames: last?.throttledFrames,
  };
  await sc.destroy();
  return res;
}

async function fetchClip(url: string): Promise<ClipData> {
  const r = await fetch(url);
  if (!r.ok) throw new Error(`fetch ${url}: ${r.status}`);
  return decodeClip(await r.arrayBuffer(), url);
}

function show(r: ReplayResult): void {
  const { perFrameMs, ...rest } = r;
  out.textContent = JSON.stringify({ ...rest, perFrameMs: `[${perFrameMs.length} values]` }, null, 2);
}

window.__replay = async (clipUrl: string, backend: BackendKind) => {
  const clip = await fetchClip(clipUrl);
  const r = await replayClip(clip, clipUrl.split("/").pop() ?? clipUrl, backend);
  show(r);
  return r;
};

async function main(): Promise<void> {
  const q = new URLSearchParams(location.search);
  const backendSel = $<HTMLSelectElement>("backend");
  const clipSel = $<HTMLSelectElement>("clipSel");
  if (q.get("backend")) backendSel.value = q.get("backend")!;
  try {
    const list = (await (await fetch("/clips/index.json")).json()) as string[];
    for (const f of list.filter((f) => /\.(seclip|y4m)$/.test(f))) clipSel.add(new Option(f, `/clips/${f}`));
  } catch { /* no listing */ }

  $<HTMLButtonElement>("run").onclick = async () => {
    const file = $<HTMLInputElement>("file").files?.[0];
    const speed = Number($<HTMLInputElement>("speed").value) || 1;
    out.textContent = "running…";
    try {
      const clip = file ? decodeClip(await file.arrayBuffer(), file.name) : await fetchClip(clipSel.value);
      show(await replayClip(clip, file?.name ?? clipSel.value, backendSel.value as BackendKind, { speed }));
    } catch (e) {
      out.textContent = String(e);
    }
  };

  if (q.get("live")) {
    let r: unknown;
    try {
      r = await liveRun(Number(q.get("live")) || 5, q.get("path") ?? "auto", (q.get("tier") ?? "high") as "low" | "mid" | "high", (q.get("variant") ?? "auto") as Variant);
    } catch (e) {
      r = { live: true, ok: false, error: String(e) };
    }
    out.textContent = JSON.stringify(r, null, 2);
    (window as unknown as { __liveResult: unknown }).__liveResult = r;
    window.__replayDone = true;
    return;
  }

  if (q.get("auto") === "1" && q.get("clip")) {
    const clipUrl = q.get("clip")!;
    let r: ReplayResult;
    try {
      const clip = await fetchClip(clipUrl);
      r = await replayClip(clip, clipUrl.split("/").pop() ?? clipUrl, (q.get("backend") ?? "zxing") as BackendKind, {
        speed: Number(q.get("speed") ?? 1), variant: (q.get("variant") ?? "auto") as Variant,
        scale: Number(q.get("scale") ?? 1), path: q.get("path") ?? "auto",
        tier: (q.get("tier") ?? "mid") as "low" | "mid" | "high",
        resolution: Number(q.get("res") ?? 720) as 720 | 1080,
        defaultPower: q.get("power") === "default",
      });
    } catch (e) {
      r = { clip: clipUrl, backend: (q.get("backend") ?? "zxing") as BackendKind, ok: false, error: String(e) } as ReplayResult;
    }
    show(r);
    window.__replayResult = r;
    window.__replayDone = true;
  }
}

void main();
