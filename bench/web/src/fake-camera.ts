// Fake camera: plays a decoded clip into a canvas.captureStream(0) track at the recorded timestamps.
// installFakeGetUserMedia() overrides navigator.mediaDevices.getUserMedia/enumerateDevices so any
// unmodified scanner (ours, or an open-source comparator) receives the same stream.
import type { ClipData } from "@leomarzochi/squint/clip";

export interface FakeCamera {
  stream: MediaStream;
  /** performance.now() when frame i was drawn (requestFrame called). */
  drawTimes: number[];
  /** performance.now() of frame 0, NaN before start. */
  startedAt: number;
  started: boolean;
  /** Resolves after the last frame has been drawn. */
  done: Promise<void>;
  start(): void;
  stop(): void;
  /** Index of the last clip frame drawn at or before time t (performance.now clock), -1 if none. */
  frameAt(t: number): number;
}

type CanvasTrack = MediaStreamTrack & { requestFrame?: () => void };

/**
 * `scale` > 1 upscales every clip frame (bilinear, on the canvas) so the stream has phone-camera
 * resolution, e.g. 3 turns 640x360 clips into 1920x1080. Frame acquisition cost scales with the stream
 * size, so the frame-path benchmarks use it; decoding sees a softer but equivalent image.
 */
export function createClipCamera(clip: ClipData, opts: { speed?: number; holdLastMs?: number; scale?: number } = {}): FakeCamera {
  const { width: w, height: h, frameCount, timestampsMs } = clip.header;
  const speed = opts.speed ?? 1;
  const scale = Math.max(1, opts.scale ?? 1);
  const src = document.createElement("canvas");
  src.width = w;
  src.height = h;
  const ctx = src.getContext("2d", { alpha: false })!;
  let canvas = src;
  let out: CanvasRenderingContext2D | null = null;
  if (scale > 1) {
    canvas = document.createElement("canvas");
    canvas.width = Math.round(w * scale);
    canvas.height = Math.round(h * scale);
    out = canvas.getContext("2d", { alpha: false })!;
    out.imageSmoothingEnabled = true;
  }
  const img = ctx.createImageData(w, h);
  const u32 = new Uint32Array(img.data.buffer);
  const stream = canvas.captureStream(0);
  const track = stream.getVideoTracks()[0] as CanvasTrack;
  let timer: ReturnType<typeof setTimeout> | null = null;
  let resolveDone!: () => void;
  const done = new Promise<void>((r) => (resolveDone = r));
  let stopped = false;

  const draw = (i: number) => {
    const y = clip.frame(i);
    for (let k = 0; k < y.length; k++) {
      const v = y[k]!;
      u32[k] = (0xff000000 | (v << 16) | (v << 8) | v) >>> 0;
    }
    ctx.putImageData(img, 0, 0);
    if (out) out.drawImage(src, 0, 0, canvas.width, canvas.height);
    track.requestFrame?.();
    cam.drawTimes[i] = performance.now();
  };

  const cam: FakeCamera = {
    stream,
    drawTimes: [],
    startedAt: NaN,
    started: false,
    done,
    start() {
      if (cam.started) return;
      cam.started = true;
      const t0 = performance.now();
      cam.startedAt = t0;
      let i = 0;
      const step = () => {
        if (stopped) return;
        draw(i);
        i++;
        if (i >= frameCount) {
          // keep the track alive a little so in-flight frames finish
          timer = setTimeout(() => resolveDone(), opts.holdLastMs ?? 0);
          return;
        }
        const due = t0 + (timestampsMs[i]! - timestampsMs[0]!) / speed;
        timer = setTimeout(step, Math.max(0, due - performance.now()));
      };
      step();
    },
    stop() {
      stopped = true;
      if (timer) clearTimeout(timer);
      track.stop();
      resolveDone();
    },
    frameAt(t: number) {
      let lo = 0, hi = cam.drawTimes.length - 1, ans = -1;
      while (lo <= hi) {
        const mid = (lo + hi) >> 1;
        const dt = cam.drawTimes[mid];
        if (dt !== undefined && dt <= t + 0.5) { ans = mid; lo = mid + 1; } else hi = mid - 1;
      }
      return ans;
    },
  };
  return cam;
}

/** Override getUserMedia/enumerateDevices. `getStream` is called per getUserMedia call; playback starts then. */
export function installFakeGetUserMedia(getStream: () => FakeCamera, label = "Fake clip camera (back)"): void {
  const md = navigator.mediaDevices ?? ({} as MediaDevices);
  if (!navigator.mediaDevices) Object.defineProperty(navigator, "mediaDevices", { value: md, configurable: true });
  const device = { deviceId: "fake-clip-camera", groupId: "fake", kind: "videoinput", label, toJSON() { return this; } } as MediaDeviceInfo;
  Object.defineProperty(md, "getUserMedia", {
    configurable: true,
    value: async (c?: MediaStreamConstraints) => {
      if (c && !c.video) throw new DOMException("fake camera has video only", "NotFoundError");
      const cam = getStream();
      cam.start();
      return cam.stream;
    },
  });
  Object.defineProperty(md, "enumerateDevices", { configurable: true, value: async () => [device] });
}
