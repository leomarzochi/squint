// P1.2 CameraController + P4.8 low-light loop and focus kick (docs/03).
import type { ScanErrorCode, Tier } from './types.js';
import { ScanError } from './types.js';
import type { StorageLike } from './tier.js';

// ---------- pure helpers (unit-tested) ----------

/**
 * `shortSide` (720 or 1080) overrides the tier's resolution. The scanner passes its `resolution` option
 * (default 720: 1280x720 on every tier, which is what the engine processes; docs/03 "Power").
 */
export function buildVideoConstraints(tier: Tier, deviceId?: string, shortSide?: number): MediaStreamConstraints {
  const s = shortSide ?? (tier === 'high' ? 1080 : 720);
  const video: MediaTrackConstraints = {
    width: { ideal: Math.round((s * 16) / 9) },
    height: { ideal: s },
    frameRate: { ideal: 30, min: 15 },
  };
  if (deviceId) video.deviceId = { exact: deviceId };
  else video.facingMode = { ideal: 'environment' };
  return { audio: false, video };
}

const REAR = /\b(back|rear|environment|world)\b|facing back|背面|后置/i;
const FRONT = /\b(front|user|face ?time|selfie)\b|facing front/i;
const BAD_LENS = /ultra|wide|0[.,]5|tele|macro|depth|infrared|\bir\b|virtual|obs/i;

/** Heuristic score for a camera label: higher = better main rear camera. */
export function scoreDeviceLabel(label: string): number {
  let s = 0;
  if (REAR.test(label)) s += 10;
  if (FRONT.test(label)) s -= 20;
  if (BAD_LENS.test(label)) s -= 8;
  // Android "camera2 0, facing back" is the main sensor; higher indexes are auxiliary lenses.
  const m = /camera2? (\d+)/i.exec(label);
  if (m) s -= Math.min(5, Number(m[1]));
  // iOS "Back Camera" (main) vs "Back Dual Wide Camera" / "Back Triple Camera" (virtual, may pick ultra-wide close-up).
  if (/^back camera$/i.test(label.trim())) s += 3;
  if (/dual|triple/i.test(label)) s -= 2;
  return s;
}

export interface DeviceLike { deviceId: string; label: string; kind: string }

/** Ordered rear-camera candidates (best first). Empty if labels are unavailable. */
export function rankRearDevices(devices: DeviceLike[]): DeviceLike[] {
  const vids = devices.filter((d) => d.kind === 'videoinput' && d.deviceId);
  if (!vids.some((d) => d.label)) return [];
  return vids
    .map((d, i) => ({ d, s: scoreDeviceLabel(d.label), i }))
    .filter((x) => x.s > -20)
    .sort((a, b) => b.s - a.s || a.i - b.i)
    .map((x) => x.d);
}

export function pickRearDevice(devices: DeviceLike[]): DeviceLike | null {
  return rankRearDevices(devices)[0] ?? null;
}

/** Extended capability keys from Image Capture / MediaStream Image Capture (not in lib.dom). */
export interface ExtCapabilities {
  focusMode?: string[];
  exposureMode?: string[];
  whiteBalanceMode?: string[];
  pointsOfInterest?: unknown;
  zoom?: { min: number; max: number; step?: number };
  torch?: boolean;
  exposureCompensation?: { min: number; max: number; step?: number };
  focusDistance?: { min: number; max: number; step?: number };
}
export type ExtConstraintSet = Record<string, unknown>;

/**
 * docs/03: continuous focus/exposure/white balance, POI at the center (or ROI center) and a 1.5-2x zoom
 * for small codes, each only when getCapabilities() lists it. Returns one advanced set per feature so a
 * browser rejecting one does not drop the rest.
 */
export function computeAdvancedConstraints(
  caps: ExtCapabilities,
  opts: { userZoom?: number; poi?: { x: number; y: number }; targetZoom?: number } = {},
): ExtConstraintSet[] {
  const sets: ExtConstraintSet[] = [];
  if (caps.focusMode?.includes('continuous')) sets.push({ focusMode: 'continuous' });
  if (caps.exposureMode?.includes('continuous')) sets.push({ exposureMode: 'continuous' });
  if (caps.whiteBalanceMode?.includes('continuous')) sets.push({ whiteBalanceMode: 'continuous' });
  if (caps.pointsOfInterest !== undefined) sets.push({ pointsOfInterest: [opts.poi ?? { x: 0.5, y: 0.5 }] });
  if (caps.zoom && caps.zoom.max > caps.zoom.min) {
    const want = opts.userZoom ?? opts.targetZoom ?? 1.5;
    const z = clamp(want, caps.zoom.min, Math.min(caps.zoom.max, opts.userZoom !== undefined ? caps.zoom.max : 2));
    if (z > caps.zoom.min || opts.userZoom !== undefined) sets.push({ zoom: z });
  }
  return sets;
}

export function mapGetUserMediaError(e: unknown): ScanError {
  const name = (e as { name?: string })?.name ?? '';
  const msg = (e as { message?: string })?.message ?? String(e);
  let code: ScanErrorCode = 'camera-not-found';
  if (name === 'NotAllowedError' || name === 'SecurityError' || name === 'PermissionDeniedError') code = 'camera-denied';
  else if (name === 'NotReadableError' || name === 'TrackStartError' || name === 'AbortError') code = 'camera-in-use';
  else if (name === 'NotFoundError' || name === 'OverconstrainedError' || name === 'DevicesNotFoundError') code = 'camera-not-found';
  else if (name === 'TypeError') code = 'unsupported-browser';
  return new ScanError(code, `${name || 'Error'}: ${msg}`, false, e);
}

function clamp(v: number, lo: number, hi: number): number { return Math.max(lo, Math.min(hi, v)); }

// ---------- low-light loop (docs/03 "Low-light control loop") ----------

export type LowLightAction =
  | { type: 'exposure'; value: number }
  | { type: 'torch'; on: boolean }
  | { type: 'torchHint'; show: boolean };

export interface LowLightOptions {
  torchMode: 'off' | 'manual' | 'auto';
  exposure: { min: number; max: number; step?: number } | null;
  torchSupported: boolean;
  /** initial exposure compensation (EV) */
  initialEv?: number;
}

export class LowLightController {
  static readonly DARK = 50;
  static readonly VERY_DARK = 40;
  static readonly HINT_OFF = 60;
  static readonly BRIGHT = 110;
  static readonly TORCH_OFF_LUMA = 170;
  static readonly SAT_GLARE = 0.08;
  static readonly HYSTERESIS_MS = 3000;
  static readonly STEP_EV = 1 / 3;
  static readonly MIN_STEP_INTERVAL_MS = 450;
  /** Never trade frame rate for exposure below this (docs/03: >= 15 fps). */
  static readonly MIN_FPS = 15;
  /** EV is raised only while the camera delivers at least this many fps (1 fps headroom). */
  static readonly EV_UP_MIN_FPS = 16;
  /** Full-res noise sigma (Y levels) above which a dark frame is gain-limited: more EV only adds noise. */
  static readonly NOISY = 7;
  static readonly STUCK_MS = 1000;

  ev: number;
  torchOn = false;
  hint = false;
  private veryDarkSince: number | null = null;
  private limitedSince: number | null = null;
  private brightSince: number | null = null;
  private lastToggle = -Infinity;
  private lastStep = -Infinity;
  private autoEnabled = false;

  constructor(private opts: LowLightOptions) {
    this.ev = opts.initialEv ?? 0;
  }

  setTorchMode(m: LowLightOptions['torchMode']): void { this.opts = { ...this.opts, torchMode: m }; }
  /** Tell the loop about a torch change made by the user (it counts for the hysteresis). */
  notifyTorch(on: boolean, now: number): void {
    if (on !== this.torchOn) this.lastToggle = now;
    this.torchOn = on;
    this.autoEnabled = false;
  }

  /**
   * One control step (~2 Hz). `noiseSigma` (engine full-res noise, Y levels) and `cameraFps`
   * (frames the camera delivers per second, processed + dropped) are optional; without them the
   * loop behaves as luma-only.
   */
  update(t: { meanLuma: number; saturatedRatio: number; noiseSigma?: number; cameraFps?: number },
    now: number): LowLightAction[] {
    const out: LowLightAction[] = [];
    const L = LowLightController;
    const exp = this.opts.exposure;
    const step = Math.max(exp?.step ?? 0, L.STEP_EV);
    const canStep = now - this.lastStep >= L.MIN_STEP_INTERVAL_MS;
    const fps = t.cameraFps;
    const fpsLow = fps !== undefined && fps > 0 && fps < L.MIN_FPS;
    const fpsTight = fps !== undefined && fps > 0 && fps < L.EV_UP_MIN_FPS;
    const noisy = (t.noiseSigma ?? 0) >= L.NOISY;

    // 1. exposure compensation. Longer exposure lowers the frame rate: back off below 15 fps, and do
    // not raise EV without 1 fps of headroom or when the frame is already gain-limited (noisy).
    if (exp && canStep) {
      if (fpsLow && this.ev > Math.max(0, exp.min) + 1e-6) {
        this.ev = Math.max(Math.max(0, exp.min), this.ev - step);
        if (this.ev < 1e-6) this.ev = 0;
        this.lastStep = now;
        out.push({ type: 'exposure', value: round3(this.ev) });
      } else if (t.meanLuma < L.DARK && !fpsTight && !noisy && this.ev < exp.max - 1e-6) {
        this.ev = Math.min(exp.max, this.ev + step);
        this.lastStep = now;
        out.push({ type: 'exposure', value: round3(this.ev) });
      } else if ((t.meanLuma > L.BRIGHT || t.saturatedRatio > L.SAT_GLARE) && this.ev > Math.max(0, exp.min) + 1e-6) {
        this.ev = Math.max(Math.max(0, exp.min), this.ev - step);
        if (this.ev < 1e-6) this.ev = 0;
        this.lastStep = now;
        out.push({ type: 'exposure', value: round3(this.ev) });
      }
    }

    // 2. still very dark after 1 s (or exposure not controllable) → hint / auto torch
    if (t.meanLuma < L.VERY_DARK) {
      if (this.veryDarkSince === null) this.veryDarkSince = now;
    } else {
      this.veryDarkSince = null;
    }
    // Dark and exposure cannot help (EV at max, frame-rate floor, or gain noise): count as stuck too.
    const evExhausted = !exp || this.ev >= exp.max - 1e-6 || fpsTight || noisy;
    if (t.meanLuma < L.DARK && evExhausted) {
      if (this.limitedSince === null) this.limitedSince = now;
    } else {
      this.limitedSince = null;
    }
    const stuckDark = (this.veryDarkSince !== null && (now - this.veryDarkSince >= L.STUCK_MS || !exp)) ||
      (this.limitedSince !== null && now - this.limitedSince >= L.STUCK_MS);
    if (stuckDark && !this.torchOn && !this.hint && this.opts.torchSupported) {
      this.hint = true;
      out.push({ type: 'torchHint', show: true });
    } else if (this.hint && (t.meanLuma >= L.HINT_OFF || this.torchOn)) {
      this.hint = false;
      out.push({ type: 'torchHint', show: false });
    }
    const canToggle = now - this.lastToggle >= L.HYSTERESIS_MS;
    if (this.opts.torchMode === 'auto' && this.opts.torchSupported && canToggle) {
      if (stuckDark && !this.torchOn) {
        this.torchOn = true;
        this.autoEnabled = true;
        this.lastToggle = now;
        if (this.hint) { this.hint = false; out.push({ type: 'torchHint', show: false }); }
        out.push({ type: 'torch', on: true });
      } else if (this.torchOn && this.autoEnabled) {
        // 3. torch glare (saturation) keeps the torch on; only a very bright, unsaturated scene for 3 s turns it off.
        const bright = t.meanLuma > L.TORCH_OFF_LUMA && t.saturatedRatio <= L.SAT_GLARE;
        if (bright) {
          if (this.brightSince === null) this.brightSince = now;
          if (now - this.brightSince >= L.HYSTERESIS_MS) {
            this.torchOn = false;
            this.autoEnabled = false;
            this.lastToggle = now;
            this.brightSince = null;
            out.push({ type: 'torch', on: false });
          }
        } else {
          this.brightSince = null;
        }
      }
    }
    return out;
  }
}

function round3(v: number): number { return Math.round(v * 1000) / 1000; }

// ---------- focus kick (docs/03) ----------

export class FocusKicker {
  static readonly NO_DECODE_MS = 600;
  /** SE engine ABI 2 sharpness = v / (v + 300) of the Laplacian variance on the 1/4 downsample; < 0.15 = blurry (api.h). */
  static readonly ENGINE_LOW_SHARPNESS = 0.15;
  /** JS luma stats (luma.ts: mean |gradient| / 64) for comparator backends. */
  static readonly JS_LOW_SHARPNESS = 0.15;
  /** @deprecated use lowSharpness / ENGINE_LOW_SHARPNESS */
  static readonly LOW_SHARPNESS = 0.15;
  static readonly MIN_INTERVAL_MS = 2500;
  /** Threshold in the units of the active backend's sharpness telemetry. Scanner sets it from 'ready'. */
  lowSharpness: number;
  constructor(lowSharpness = FocusKicker.ENGINE_LOW_SHARPNESS) {
    this.lowSharpness = lowSharpness;
  }
  private candidateSince: number | null = null;
  private lastDecode = -Infinity;
  private lastKick = -Infinity;

  notifyDecode(now: number): void {
    this.lastDecode = now;
    this.candidateSince = null;
  }

  /** `candidate` in normalized coordinates (0..1), or null. Returns a POI to kick focus at, or null. */
  update(s: { candidate: { x: number; y: number } | null; sharpness: number }, now: number): { x: number; y: number } | null {
    if (!s.candidate) {
      this.candidateSince = null;
      return null;
    }
    if (this.candidateSince === null) this.candidateSince = now;
    const since = Math.max(this.candidateSince, this.lastDecode);
    if (now - since > FocusKicker.NO_DECODE_MS && s.sharpness < this.lowSharpness && now - this.lastKick >= FocusKicker.MIN_INTERVAL_MS) {
      this.lastKick = now;
      return s.candidate;
    }
    return null;
  }
}

// ---------- controller ----------

export interface CameraDeps {
  mediaDevices?: Pick<MediaDevices, 'getUserMedia' | 'enumerateDevices'>;
  storage?: StorageLike;
  log?: (...a: unknown[]) => void;
  setTimeout?: (fn: () => void, ms: number) => unknown;
  /** Defaults to navigator.permissions (camera permission revoke watch). */
  permissions?: { query(d: { name: string }): Promise<{ state: string; onchange: ((e: unknown) => void) | null }> };
}

const DEVICE_KEY = 'wse.cameraId';

export class CameraController {
  stream: MediaStream | null = null;
  deviceLabel = '';
  private userZoom: number | undefined;
  private shortSide: number | undefined;
  private md: Pick<MediaDevices, 'getUserMedia' | 'enumerateDevices'> | undefined;
  private log: (...a: unknown[]) => void;
  /** Camera unplugged / permission revoked / muted for > MUTE_GRACE_MS. `fatal` = track ended or denied: stream is stopped. */
  onLost: ((e: ScanError, fatal: boolean) => void) | undefined;
  static readonly MUTE_GRACE_MS = 3000;
  private unwatch: (() => void) | null = null;

  constructor(private deps: CameraDeps = {}) {
    this.md = deps.mediaDevices ?? (globalThis as { navigator?: Navigator }).navigator?.mediaDevices;
    this.log = deps.log ?? (() => {});
  }

  get track(): MediaStreamTrack | null { return this.stream?.getVideoTracks()[0] ?? null; }
  get capabilities(): ExtCapabilities {
    const t = this.track as (MediaStreamTrack & { getCapabilities?: () => unknown }) | null;
    try { return (t?.getCapabilities?.() ?? {}) as ExtCapabilities; } catch { return {}; }
  }
  get settings(): Record<string, unknown> {
    try { return (this.track?.getSettings() ?? {}) as Record<string, unknown>; } catch { return {}; }
  }
  get torchSupported(): boolean { return this.capabilities.torch === true; }
  get exposureRange(): { min: number; max: number; step?: number } | null { return this.capabilities.exposureCompensation ?? null; }

  private async open(c: MediaStreamConstraints): Promise<MediaStream> {
    if (!this.md?.getUserMedia) throw new ScanError('unsupported-browser', 'navigator.mediaDevices.getUserMedia is unavailable (needs HTTPS)');
    try { return await this.md.getUserMedia(c); } catch (e) { throw mapGetUserMediaError(e); }
  }

  /** Use an existing stream (tests, replay harness). */
  async useStream(stream: MediaStream): Promise<void> {
    this.stop();
    this.stream = stream;
    this.deviceLabel = this.track?.label ?? '';
    this.watch();
    await this.applyDefaults();
  }

  /** ended (unplug, revoke) is fatal; mute is only reported if it lasts; permission 'denied' is fatal. */
  private watch(): void {
    this.unwatch?.();
    const t = this.track;
    if (!t) return;
    const st = this.deps.setTimeout ?? ((fn: () => void, ms: number) => setTimeout(fn, ms));
    let muteGen = 0;
    const lost = (code: ScanErrorCode, msg: string, fatal: boolean) => {
      if (fatal) this.stop();
      this.onLost?.(new ScanError(code, msg, true), fatal);
    };
    const onEnded = () => lost('camera-lost', 'camera track ended (unplugged or stopped)', true);
    const onMute = () => { const g = ++muteGen; st(() => { if (g === muteGen && t.muted) lost('camera-lost', 'camera muted', false); }, CameraController.MUTE_GRACE_MS); };
    const onUnmute = () => { muteGen++; };
    t.addEventListener?.('ended', onEnded);
    t.addEventListener?.('mute', onMute);
    t.addEventListener?.('unmute', onUnmute);
    let perm: { onchange: ((e: unknown) => void) | null } | null = null;
    const pm = this.deps.permissions ?? ((globalThis as { navigator?: { permissions?: unknown } }).navigator?.permissions as CameraDeps['permissions']);
    void pm?.query({ name: 'camera' }).then((p) => {
      if (this.track !== t) return;
      perm = p;
      p.onchange = () => { if (p.state === 'denied') lost('camera-denied', 'camera permission revoked', true); };
    }).catch(() => {});
    this.unwatch = () => {
      muteGen++;
      t.removeEventListener?.('ended', onEnded); t.removeEventListener?.('mute', onMute); t.removeEventListener?.('unmute', onUnmute);
      if (perm) perm.onchange = null;
      this.unwatch = null;
    };
  }

  async start(opts: { tier: Tier; deviceId?: string; resolution?: number }): Promise<MediaStream> {
    this.stop();
    this.shortSide = opts.resolution;
    const cached = opts.deviceId ?? this.readCache();
    if (cached) {
      try {
        this.stream = await this.open(buildVideoConstraints(opts.tier, cached, this.shortSide));
      } catch (e) {
        if (opts.deviceId) throw e;
        this.clearCache();
      }
    }
    if (!this.stream) {
      this.stream = await this.open(buildVideoConstraints(opts.tier, undefined, this.shortSide));
      await this.reselectRear(opts.tier);
    }
    this.deviceLabel = this.track?.label ?? '';
    this.watch();
    const id = (this.settings.deviceId as string | undefined) ?? '';
    if (id) this.writeCache(id);
    this.log('camera', { label: this.deviceLabel, deviceId: id, settings: this.settings });
    await this.applyDefaults();
    return this.stream;
  }

  /** After permission, labels are visible: switch to the best rear lens (avoid ultra-wide), prefer continuous focus. */
  private async reselectRear(tier: Tier): Promise<void> {
    if (!this.md?.enumerateDevices) return;
    let devices: DeviceLike[];
    try { devices = await this.md.enumerateDevices(); } catch { return; }
    const ranked = rankRearDevices(devices);
    if (!ranked.length) return;
    const hasContinuous = () => {
      const f = this.capabilities.focusMode;
      return !f || f.includes('continuous');
    };
    const switchTo = async (id: string): Promise<boolean> => {
      this.stream?.getTracks().forEach((t) => t.stop());
      try {
        this.stream = await this.open(buildVideoConstraints(tier, id, this.shortSide));
        return true;
      } catch {
        this.stream = await this.open(buildVideoConstraints(tier, undefined, this.shortSide));
        return false;
      }
    };
    const best = ranked[0]!;
    const curId = this.settings.deviceId as string | undefined;
    if (best.deviceId !== curId && scoreDeviceLabel(best.label) > scoreDeviceLabel(this.track?.label ?? '')) {
      if (!(await switchTo(best.deviceId))) return;
    }
    // Prefer a lens with continuous focus (fixed-focus lenses cannot read close codes).
    const second = ranked[1];
    if (!hasContinuous() && second && second.deviceId !== this.settings.deviceId) {
      const back = this.settings.deviceId as string | undefined;
      if ((await switchTo(second.deviceId)) && !hasContinuous() && back) await switchTo(back);
    }
  }

  async applyDefaults(poi?: { x: number; y: number }): Promise<void> {
    const t = this.track;
    if (!t) return;
    const sets = computeAdvancedConstraints(this.capabilities, { userZoom: this.userZoom, ...(poi ? { poi } : {}) });
    for (const s of sets) {
      try { await t.applyConstraints({ advanced: [s as MediaTrackConstraintSet] }); } catch (e) { this.log('applyConstraints rejected', s, e); }
    }
  }

  private async apply(set: ExtConstraintSet): Promise<boolean> {
    const t = this.track;
    if (!t) return false;
    try {
      await t.applyConstraints({ advanced: [set as MediaTrackConstraintSet] });
      return true;
    } catch (e) {
      this.log('applyConstraints rejected', set, e);
      return false;
    }
  }

  async setTorch(on: boolean): Promise<boolean> {
    if (!this.torchSupported) return false;
    return this.apply({ torch: on });
  }
  async setZoom(z: number): Promise<boolean> {
    const r = this.capabilities.zoom;
    if (!r) return false;
    this.userZoom = clamp(z, r.min, r.max);
    return this.apply({ zoom: this.userZoom });
  }
  async setPointOfInterest(p: { x: number; y: number }): Promise<boolean> {
    if (this.capabilities.pointsOfInterest === undefined) return false;
    return this.apply({ pointsOfInterest: [p] });
  }
  async setExposureCompensation(ev: number): Promise<boolean> {
    const r = this.exposureRange;
    if (!r) return false;
    return this.apply({ exposureCompensation: clamp(ev, r.min, r.max) });
  }
  /** Single-shot focus at p (normalized), then back to continuous. */
  async focusKick(p: { x: number; y: number }): Promise<boolean> {
    const c = this.capabilities;
    if (!c.focusMode?.includes('single-shot')) return false;
    const set: ExtConstraintSet = { focusMode: 'single-shot' };
    if (c.pointsOfInterest !== undefined) set.pointsOfInterest = [p];
    const ok = await this.apply(set);
    const st = this.deps.setTimeout ?? ((fn: () => void, ms: number) => setTimeout(fn, ms));
    if (ok && c.focusMode.includes('continuous')) st(() => void this.apply({ focusMode: 'continuous' }), 800);
    return ok;
  }

  stop(): void {
    this.unwatch?.();
    this.stream?.getTracks().forEach((t) => t.stop());
    this.stream = null;
  }

  private storage(): StorageLike | undefined {
    if (this.deps.storage) return this.deps.storage;
    try { return (globalThis as { localStorage?: StorageLike }).localStorage; } catch { return undefined; }
  }
  private readCache(): string | null { try { return this.storage()?.getItem(DEVICE_KEY) ?? null; } catch { return null; } }
  private writeCache(id: string): void { try { this.storage()?.setItem(DEVICE_KEY, id); } catch { /* ignore */ } }
  private clearCache(): void { try { this.storage()?.removeItem(DEVICE_KEY); } catch { /* ignore */ } }
}
