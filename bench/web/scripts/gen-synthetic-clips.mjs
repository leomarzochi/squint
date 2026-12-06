#!/usr/bin/env node
// Generates synthetic .seclip clips (and one .y4m) for end-to-end replay checks.
// Codes come from zxing-wasm's writer (module matrix only); rendering, motion, blur, noise and glare are ours.
// Usage: node scripts/gen-synthetic-clips.mjs [--set basic|hard] [--out clips/<set>] [--frames 45] [--w 640 --h 360]
//   basic (default): agent B's plumbing clips -> clips/synthetic
//   hard (agent I, wave 2): moving glare, oscillating motion-blur sweeps, dim + noise -> clips/hard (60 frames each)
import { mkdirSync, writeFileSync } from "node:fs";
import { dirname, join, resolve } from "node:path";
import { fileURLToPath } from "node:url";
import { writeBarcode } from "zxing-wasm/writer";

const here = dirname(fileURLToPath(import.meta.url));
const args = Object.fromEntries(
  process.argv.slice(2).reduce((a, v, i, arr) => (v.startsWith("--") ? [...a, [v.slice(2), arr[i + 1]]] : a), []),
);
const SET = args.set ?? "basic";
const OUT = resolve(args.out ?? join(here, SET === "hard" ? "../clips/hard" : "../clips/synthetic"));
const W = Number(args.w ?? 640), H = Number(args.h ?? 360), FPS = 30;
let N = Number(args.frames ?? (SET === "hard" ? 60 : 45));

// ---------- deterministic RNG ----------
function rng(seed) {
  let s = seed >>> 0 || 1;
  return () => ((s ^= s << 13), (s ^= s >>> 17), (s ^= s << 5), (s >>> 0) / 4294967296);
}
function gauss(r) {
  const u = Math.max(1e-12, r()), v = r();
  return Math.sqrt(-2 * Math.log(u)) * Math.cos(2 * Math.PI * v);
}

// ---------- symbols ----------
async function symbol(text, format) {
  const r = await writeBarcode(text, { format, scale: 1, withQuietZones: false });
  if (r.error) throw new Error(`${format}: ${r.error}`);
  const { data, width, height } = r.symbol;
  if (format === "Code128") {
    // 1D: keep one row of modules; height is ours.
    const row = new Uint8Array(width);
    for (let x = 0; x < width; x++) row[x] = data[x] ? 1 : 0; // 1 = white
    return { kind: "1d", modulesX: width, modulesY: 1, get: (mx) => row[mx] };
  }
  return { kind: "2d", modulesX: width, modulesY: height, get: (mx, my) => (data[my * width + mx] ? 1 : 0) };
}

// ---------- renderer ----------
/**
 * Renders one sharp frame into `acc` (float accumulation, weight w).
 * pose: { cx, cy, angle, module }  (code center in px, rotation rad, module size px)
 */
function renderInto(acc, sym, pose, scene, wgt) {
  const { cx, cy, angle, module } = pose;
  const ca = Math.cos(angle), sa = Math.sin(angle);
  const quiet = sym.kind === "1d" ? 10 : 4;
  const codeW = sym.modulesX * module;
  const codeH = sym.kind === "1d" ? Math.max(40, codeW * 0.35) : sym.modulesY * module;
  const labelHW = codeW / 2 + quiet * module;
  const labelHH = codeH / 2 + (sym.kind === "1d" ? 3 : quiet) * module;
  const paper = scene.paper, ink = scene.ink;
  for (let y = 0; y < H; y++) {
    for (let x = 0; x < W; x++) {
      // background: soft gradient + texture
      let v = scene.bg + 30 * Math.sin(x * 0.013 + y * 0.007) + 12 * Math.sin(x * 0.11) * Math.sin(y * 0.09);
      // 2x2 supersampling inside the label
      const dx0 = x + 0.5 - cx, dy0 = y + 0.5 - cy;
      const u0 = ca * dx0 + sa * dy0, v0 = -sa * dx0 + ca * dy0;
      if (Math.abs(u0) <= labelHW + 1 && Math.abs(v0) <= labelHH + 1) {
        let sum = 0;
        for (let sy = 0; sy < 2; sy++) for (let sx = 0; sx < 2; sx++) {
          const dx = x + 0.25 + 0.5 * sx - cx, dy = y + 0.25 + 0.5 * sy - cy;
          const u = ca * dx + sa * dy, vv = -sa * dx + ca * dy;
          let s;
          if (Math.abs(u) > labelHW || Math.abs(vv) > labelHH) s = v;
          else {
            const mx = Math.floor((u + codeW / 2) / module), my = Math.floor((vv + codeH / 2) / module);
            const inCode = mx >= 0 && mx < sym.modulesX && (sym.kind === "1d" ? Math.abs(vv) <= codeH / 2 : my >= 0 && my < sym.modulesY);
            s = inCode ? (sym.get(mx, my) ? paper : ink) : paper;
          }
          sum += s;
        }
        v = sum / 4;
      }
      acc[y * W + x] += v * wgt;
    }
  }
}

function makeClip(sym, spec, seed) {
  const r = rng(seed);
  const frames = [];
  const acc = new Float32Array(W * H);
  for (let i = 0; i < N; i++) {
    acc.fill(0);
    const t = i / (N - 1);
    const p0 = spec.pose(t);
    // motion blur = temporal integration over the exposure along the path
    const blurPx = spec.blur ? spec.blur(t) : 0;
    const steps = Math.max(1, Math.ceil(blurPx));
    for (let k = 0; k < steps; k++) {
      const f = steps === 1 ? 0 : k / (steps - 1) - 0.5;
      renderInto(acc, sym, { ...p0, cx: p0.cx + f * blurPx * (spec.blurDir?.[0] ?? 1), cy: p0.cy + f * blurPx * (spec.blurDir?.[1] ?? 0) }, spec.scene, 1 / steps);
    }
    const y = new Uint8Array(W * H);
    const gain = spec.gain ?? 1, sigma = spec.noise ?? 1.5;
    const glare = spec.glare;
    for (let p = 0; p < W * H; p++) {
      let v = acc[p] * gain;
      if (glare) {
        const gx = (p % W) - glare.x(t), gy = Math.floor(p / W) - (typeof glare.y === "function" ? glare.y(t) : glare.y);
        v += glare.amp * Math.exp(-(gx * gx + gy * gy) / (2 * glare.r * glare.r));
      }
      v += sigma * gauss(r);
      y[p] = v < 0 ? 0 : v > 255 ? 255 : Math.round(v);
    }
    frames.push(y);
  }
  return frames;
}

// ---------- container writers (format: bench/web/CLIP_FORMAT.md) ----------
function seclip(header, frames) {
  let json = Buffer.from(JSON.stringify(header), "utf8");
  const pad = (8 - ((12 + json.length) % 8)) % 8;
  const head = Buffer.alloc(12 + json.length + pad, 0x20);
  head.write("SECLIP01", 0, "ascii");
  head.writeUInt32LE(json.length + pad, 8);
  json.copy(head, 12);
  return Buffer.concat([head, ...frames.map((f) => Buffer.from(f.buffer, f.byteOffset, f.byteLength))]);
}
function y4m(frames) {
  const chroma = Buffer.alloc(2 * Math.ceil(W / 2) * Math.ceil(H / 2), 128);
  const parts = [Buffer.from(`YUV4MPEG2 W${W} H${H} F${FPS}:1 Ip A1:1 C420jpeg\n`, "ascii")];
  for (const f of frames) parts.push(Buffer.from("FRAME\n", "ascii"), Buffer.from(f.buffer, f.byteOffset, f.byteLength), chroma);
  return Buffer.concat(parts);
}

// ---------- clip specs ----------
const ease = (t) => 1 - Math.pow(1 - Math.min(1, t), 3); // decelerating
const scene = (bg = 90, paper = 225, ink = 25) => ({ bg, paper, ink });
const SPECS = [
  {
    name: "qr-clean-drift", text: "WSE-QR-0001 hello", format: "QRCode", tags: ["synthetic", "clean"],
    pose: (t) => ({ cx: W * (0.4 + 0.2 * t), cy: H * 0.5, angle: 0.1, module: 6 }), scene: scene(),
  },
  {
    name: "qr-motion-blur-settle", text: "https://example.com/p/42?x=1", format: "QRCode", tags: ["synthetic", "motion", "blur-motion"],
    // fast sweep that settles: heavy blur at the start, sharp at the end
    pose: (t) => ({ cx: W * (0.15 + 0.55 * ease(t * 1.6)), cy: H * 0.5, angle: -0.05, module: 6 }),
    blur: (t) => 26 * Math.max(0, 1 - t * 1.6), blurDir: [1, 0], scene: scene(),
  },
  {
    name: "qr-dark-noise", text: "DARK-0.25 test", format: "QRCode", tags: ["synthetic", "dark", "noise"],
    pose: (t) => ({ cx: W * 0.5 + 10 * Math.sin(6 * t), cy: H * 0.5, angle: 0.3, module: 6 }),
    gain: 0.22, noise: 4, scene: scene(),
  },
  {
    name: "qr-small-glare", text: "SMALL-MOD-3PX", format: "QRCode", tags: ["synthetic", "small", "glare"],
    pose: (t) => ({ cx: W * 0.5, cy: H * 0.5 + 8 * t, angle: 0.05, module: 3.2 }),
    glare: { x: (t) => W * (0.35 + 0.3 * t), y: H * 0.45, r: 28, amp: 140 }, scene: scene(),
  },
  {
    name: "code128-clean-drift", text: "WSE128-ABC-123456", format: "Code128", tags: ["synthetic", "clean"],
    pose: (t) => ({ cx: W * (0.45 + 0.1 * t), cy: H * 0.5, angle: 0.03, module: 2.4 }), scene: scene(),
  },
  {
    name: "code128-tilt-blur-settle", text: "00123456789012", format: "Code128", tags: ["synthetic", "motion", "angle-10"],
    pose: (t) => ({ cx: W * (0.3 + 0.2 * ease(t * 1.5)), cy: H * 0.5, angle: 0.18, module: 2.6 }),
    blur: (t) => 14 * Math.max(0, 1 - t * 1.5), blurDir: [1, 0], scene: scene(110, 235, 30),
  },
];

// ---------- hard set (agent I): the conditions where temporal logic should beat a per-frame decoder ----------
// Oscillating hand shake: blur ~ |speed|, sharp only near the turning points (t = 0.25, 0.75 for 2 cycles).
const shake = (amp, cycles) => (t) => amp * Math.sin(2 * Math.PI * cycles * t);
const shakeBlur = (peak, cycles) => (t) => peak * Math.abs(Math.cos(2 * Math.PI * cycles * t));
const HARD_SPECS = [
  {
    name: "qr-moving-glare", text: "GLARE-SWEEP qr 0042", format: "QRCode", tags: ["synthetic", "hard", "glare", "moving-glare"],
    pose: (t) => ({ cx: W * 0.5, cy: H * 0.5 + 6 * Math.sin(3 * t), angle: 0.12, module: 5 }),
    glare: { x: (t) => W * (0.3 + 0.4 * t), y: (t) => H * (0.42 + 0.12 * Math.sin(5 * t)), r: 42, amp: 420 }, scene: scene(85, 215, 30),
  },
  {
    name: "code128-moving-glare", text: "GLR128-778899", format: "Code128", tags: ["synthetic", "hard", "glare", "moving-glare"],
    pose: (t) => ({ cx: W * 0.5, cy: H * 0.5, angle: 0.04, module: 2.6 }),
    glare: { x: (t) => W * (0.2 + 0.6 * t), y: (t) => H * (0.5 + 0.04 * Math.sin(7 * t)), r: 50, amp: 600 }, scene: scene(95, 225, 28),
  },
  {
    name: "qr-motion-sweep", text: "https://example.com/shake?id=7", format: "QRCode", tags: ["synthetic", "hard", "motion", "blur-motion", "sweep"],
    pose: (t) => ({ cx: W * 0.5 + shake(60, 2)(t), cy: H * 0.5, angle: -0.08, module: 5 }),
    blur: shakeBlur(22, 2), blurDir: [1, 0], scene: scene(),
  },
  {
    name: "code128-motion-sweep", text: "SWEEP-1D-24680", format: "Code128", tags: ["synthetic", "hard", "motion", "blur-motion", "sweep"],
    pose: (t) => ({ cx: W * 0.5 + shake(50, 2)(t), cy: H * 0.5, angle: 0.05, module: 2.6 }),
    blur: shakeBlur(12, 2), blurDir: [1, 0], scene: scene(110, 235, 30),
  },
  {
    name: "qr-dim-noise", text: "DIM-0.12 sigma6", format: "QRCode", tags: ["synthetic", "hard", "dark", "noise"],
    pose: (t) => ({ cx: W * 0.5 + 12 * Math.sin(4 * t), cy: H * 0.5, angle: 0.2, module: 4.5 }),
    gain: 0.12, noise: 6, scene: scene(),
  },
  {
    name: "code128-dim-noise", text: "DIM128-13579", format: "Code128", tags: ["synthetic", "hard", "dark", "noise"],
    pose: (t) => ({ cx: W * 0.5 + 10 * Math.sin(4 * t), cy: H * 0.5, angle: 0.06, module: 2.8 }),
    gain: 0.14, noise: 5, scene: scene(),
  },
  {
    name: "qr-dim-noise-shake", text: "DIM+SHAKE qr", format: "QRCode", tags: ["synthetic", "hard", "dark", "noise", "motion"],
    pose: (t) => ({ cx: W * 0.5 + shake(30, 1.5)(t), cy: H * 0.5, angle: 0.1, module: 5 }),
    blur: shakeBlur(10, 1.5), blurDir: [1, 0], gain: 0.16, noise: 5, scene: scene(),
  },
];

mkdirSync(OUT, { recursive: true });
let seed = SET === "hard" ? 5678 : 1234;
for (const spec of SET === "hard" ? HARD_SPECS : SPECS) {
  const sym = await symbol(spec.text, spec.format);
  const t0 = Date.now();
  const frames = makeClip(sym, spec, seed++);
  const header = {
    format: "seclip", version: 1, width: W, height: H, pixelFormat: "Y8", frameCount: N, fps: FPS,
    timestampsMs: frames.map((_, i) => Math.round((i * 1000 * 1000) / FPS) / 1000),
    createdAt: new Date().toISOString(), source: "synthetic:gen-synthetic-clips.mjs",
    device: { generator: "bench/web/scripts/gen-synthetic-clips.mjs" }, tags: spec.tags,
    expected: [{ symbology: spec.format === "QRCode" ? "qr" : "code128", text: spec.text }],
  };
  const file = join(OUT, `${spec.name}.seclip`);
  writeFileSync(file, seclip(header, frames));
  if (spec.name === "qr-clean-drift") writeFileSync(join(OUT, `${spec.name}.y4m`), y4m(frames));
  console.log(`${spec.name}: ${N} frames ${W}x${H} in ${Date.now() - t0} ms → ${file}`);
}
