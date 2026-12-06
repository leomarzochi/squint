// P2.4 replay page: clip → fake camera → createScanner (real worker + backend) → JSON metrics.
// Automation: replay.html?clip=/clips/<name>&backend=zxing|se|native&speed=1&auto=1
//   window.__replayDone === true when finished; window.__replayResult holds the JSON.
import { createScanner, type Variant, type BackendKind, type Scanner, type ScanResult, type StageName, type Telemetry } from "web-scan-engine";
import { decodeClip, type ClipData } from "web-scan-engine/clip";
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
  crossOriginIsolated: boolean;
  userAgent: string;
}

declare global {
  interface Window { __replayDone?: boolean; __replayResult?: ReplayResult; __replay?: (clipUrl: string, backend: BackendKind) => Promise<ReplayResult> }
}

const $ = <T extends HTMLElement>(id: string) => document.getElementById(id) as T;
const out = $<HTMLPreElement>("out");

function quantile(xs: number[], q: number): number {
  if (!xs.length) return 0;
  const s = [...xs].sort((a, b) => a - b);
  return s[Math.min(s.length - 1, Math.floor(q * (s.length - 1) + 0.5))]!;
}

export async function replayClip(clip: ClipData, name: string, backend: BackendKind, opts: { speed?: number; graceMs?: number; variant?: Variant } = {}): Promise<ReplayResult> {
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
  const cam: FakeCamera = createClipCamera(clip, { speed: opts.speed ?? 1 });
  let scanner: Scanner | null = null;
  const stages: Record<StageName, number[]> = { ingest: [], stats: [], track: [], localize: [], decode: [], total: [] };
  let lastTel: Telemetry | null = null;
  try {
    scanner = await createScanner({
      symbologies: ["qr", "code128"],
      backend,
      variant: opts.variant ?? "auto",
      wasmBaseUrl: new URL("/engine/", location.href).href,
      duplicateCooldownMs: 0,
      tier: "mid",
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
    await sc.attach(video, { stream: cam.stream });
    attachedAt = performance.now();
    base.info = sc.info;
    await cam.done;
    // let the last in-flight frame finish
    await new Promise((r) => setTimeout(r, opts.graceMs ?? 600));
    base.framesProcessed = base.perFrameMs.length;
    base.framesDropped = (lastTel as Telemetry | null)?.droppedFrames ?? 0;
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

  if (q.get("auto") === "1" && q.get("clip")) {
    const clipUrl = q.get("clip")!;
    let r: ReplayResult;
    try {
      const clip = await fetchClip(clipUrl);
      r = await replayClip(clip, clipUrl.split("/").pop() ?? clipUrl, (q.get("backend") ?? "zxing") as BackendKind, { speed: Number(q.get("speed") ?? 1), variant: (q.get("variant") ?? "auto") as Variant });
    } catch (e) {
      r = { clip: clipUrl, backend: (q.get("backend") ?? "zxing") as BackendKind, ok: false, error: String(e) } as ReplayResult;
    }
    show(r);
    window.__replayResult = r;
    window.__replayDone = true;
  }
}

void main();
