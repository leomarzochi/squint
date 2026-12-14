import { describe, expect, it, vi } from 'vitest';
import {
  buildVideoConstraints, CameraController, computeAdvancedConstraints, FocusKicker, LowLightController,
  mapGetUserMediaError, pickRearDevice, rankRearDevices, scoreDeviceLabel,
} from '../src/camera';
import { framePointToVideoNorm } from '../src/scanner';

const dev = (deviceId: string, label: string) => ({ deviceId, label, kind: 'videoinput' });

describe('constraints', () => {
  it('builds tier constraints, deviceId wins over facingMode, never below 15 fps', () => {
    const lo = buildVideoConstraints('low').video as MediaTrackConstraints;
    expect(lo.width).toEqual({ ideal: 1280 });
    expect(lo.facingMode).toEqual({ ideal: 'environment' });
    expect(lo.frameRate).toEqual({ ideal: 30, min: 15 });
    const hi = buildVideoConstraints('high', 'abc').video as MediaTrackConstraints;
    expect(hi.height).toEqual({ ideal: 1080 });
    expect(hi.deviceId).toEqual({ exact: 'abc' });
    expect(hi.facingMode).toBeUndefined();
  });
  it('advanced constraints only for listed capabilities, zoom clamped to 1.5..2 by default', () => {
    expect(computeAdvancedConstraints({})).toEqual([]);
    const all = computeAdvancedConstraints({
      focusMode: ['manual', 'continuous'], exposureMode: ['continuous'], whiteBalanceMode: ['manual'],
      pointsOfInterest: {}, zoom: { min: 1, max: 8 },
    });
    expect(all).toEqual([{ focusMode: 'continuous' }, { exposureMode: 'continuous' }, { pointsOfInterest: [{ x: 0.5, y: 0.5 }] }, { zoom: 1.5 }]);
    expect(computeAdvancedConstraints({ zoom: { min: 1, max: 1.2 } })).toEqual([{ zoom: 1.2 }]);
    expect(computeAdvancedConstraints({ zoom: { min: 1, max: 8 } }, { userZoom: 5 })).toEqual([{ zoom: 5 }]);
    expect(computeAdvancedConstraints({ zoom: { min: 1, max: 1 } })).toEqual([]);
  });
  it('maps getUserMedia errors', () => {
    expect(mapGetUserMediaError({ name: 'NotAllowedError' }).code).toBe('camera-denied');
    expect(mapGetUserMediaError({ name: 'NotReadableError' }).code).toBe('camera-in-use');
    expect(mapGetUserMediaError({ name: 'OverconstrainedError' }).code).toBe('camera-not-found');
    expect(mapGetUserMediaError({ name: 'NotFoundError' }).code).toBe('camera-not-found');
  });
});

describe('device selection', () => {
  it('prefers the main rear camera over ultra-wide / tele / front', () => {
    const android = [
      dev('f', 'camera2 1, facing front'), dev('uw', 'camera2 2, facing back'), dev('m', 'camera2 0, facing back'),
      dev('w', 'Back Ultra Wide Camera'),
    ];
    expect(pickRearDevice(android)?.deviceId).toBe('m');
    const ios = [dev('f', 'Front Camera'), dev('t', 'Back Triple Camera'), dev('uw', 'Back Ultra Wide Camera'), dev('b', 'Back Camera')];
    expect(pickRearDevice(ios)?.deviceId).toBe('b');
    expect(scoreDeviceLabel('0.5x back')).toBeLessThan(scoreDeviceLabel('back'));
  });
  it('no labels (before permission) → no pick', () => {
    expect(pickRearDevice([dev('a', ''), dev('b', '')])).toBeNull();
    expect(rankRearDevices([{ deviceId: 'x', label: 'mic', kind: 'audioinput' }])).toEqual([]);
  });
});

function fakeTrack(caps: Record<string, unknown>, deviceId: string, label: string) {
  const applied: unknown[] = [];
  return {
    applied,
    label,
    stop: vi.fn(),
    getCapabilities: () => caps,
    getSettings: () => ({ deviceId }),
    applyConstraints: vi.fn(async (c: { advanced: unknown[] }) => { applied.push(...c.advanced); }),
  };
}
function fakeStream(t: ReturnType<typeof fakeTrack>) {
  return { getVideoTracks: () => [t], getTracks: () => [t] } as unknown as MediaStream;
}

describe('CameraController', () => {
  it('opens facingMode first, switches to the best rear lens, caches it, applies defaults', async () => {
    const tracks: Record<string, ReturnType<typeof fakeTrack>> = {
      uw: fakeTrack({ focusMode: ['manual'] }, 'uw', 'camera2 2, facing back'),
      m: fakeTrack({ focusMode: ['continuous', 'single-shot'], torch: true, zoom: { min: 1, max: 4 } }, 'm', 'camera2 0, facing back'),
    };
    const calls: MediaStreamConstraints[] = [];
    const md = {
      getUserMedia: vi.fn(async (c: MediaStreamConstraints) => {
        calls.push(c);
        const id = ((c.video as MediaTrackConstraints).deviceId as { exact?: string } | undefined)?.exact ?? 'uw';
        return fakeStream(tracks[id]!);
      }),
      enumerateDevices: vi.fn(async () => [dev('uw', 'camera2 2, facing back'), dev('m', 'camera2 0, facing back')] as MediaDeviceInfo[]),
    };
    const store = new Map<string, string>();
    const storage = { getItem: (k: string) => store.get(k) ?? null, setItem: (k: string, v: string) => void store.set(k, v), removeItem: (k: string) => void store.delete(k) };
    const cam = new CameraController({ mediaDevices: md, storage });
    await cam.start({ tier: 'low' });
    expect(calls).toHaveLength(2);
    expect(tracks.uw!.stop).toHaveBeenCalled();
    expect(cam.deviceLabel).toBe('camera2 0, facing back');
    expect(store.get('wse.cameraId')).toBe('m');
    expect(tracks.m!.applied).toEqual([{ focusMode: 'continuous' }, { zoom: 1.5 }]);
    expect(cam.torchSupported).toBe(true);
    expect(await cam.setTorch(true)).toBe(true);
    expect(tracks.m!.applied.at(-1)).toEqual({ torch: true });

    // second start uses the cached device directly
    calls.length = 0;
    await cam.start({ tier: 'low' });
    expect(calls).toHaveLength(1);
    expect((calls[0]!.video as MediaTrackConstraints).deviceId).toEqual({ exact: 'm' });
  });

  it('focus kick: single-shot + POI, then back to continuous', async () => {
    const t = fakeTrack({ focusMode: ['continuous', 'single-shot'], pointsOfInterest: {} }, 'a', 'Back Camera');
    let later: (() => void) | null = null;
    const cam = new CameraController({ setTimeout: (fn) => (later = fn) });
    await cam.useStream(fakeStream(t));
    t.applied.length = 0;
    expect(await cam.focusKick({ x: 0.3, y: 0.6 })).toBe(true);
    expect(t.applied).toEqual([{ focusMode: 'single-shot', pointsOfInterest: [{ x: 0.3, y: 0.6 }] }]);
    later!();
    await Promise.resolve();
    expect(t.applied.at(-1)).toEqual({ focusMode: 'continuous' });
  });

  it('unsupported features return false without throwing', async () => {
    const t = fakeTrack({}, 'a', 'x');
    const cam = new CameraController();
    await cam.useStream(fakeStream(t));
    expect(await cam.setTorch(true)).toBe(false);
    expect(await cam.setExposureCompensation(1)).toBe(false);
    expect(await cam.focusKick({ x: 0.5, y: 0.5 })).toBe(false);
  });

  it('maps permission denial', async () => {
    const cam = new CameraController({ mediaDevices: { getUserMedia: async () => { throw Object.assign(new Error('no'), { name: 'NotAllowedError' }); }, enumerateDevices: async () => [] } });
    await expect(cam.start({ tier: 'low' })).rejects.toMatchObject({ code: 'camera-denied' });
  });
});

describe('LowLightController', () => {
  const dark = { meanLuma: 30, saturatedRatio: 0 };
  it('steps EV up while dark, then suggests/enables torch after 1 s (auto)', () => {
    const c = new LowLightController({ torchMode: 'auto', exposure: { min: -2, max: 1 }, torchSupported: true });
    expect(c.update(dark, 0)).toEqual([{ type: 'exposure', value: 0.333 }]);
    expect(c.update(dark, 500)).toEqual([{ type: 'exposure', value: 0.667 }]);
    const a = c.update(dark, 1000);
    expect(a).toContainEqual({ type: 'exposure', value: 1 });
    expect(a).toContainEqual({ type: 'torch', on: true });
    expect(c.torchOn).toBe(true);
  });
  it('manual mode only shows the hint; no exposure control → hint immediately', () => {
    const c = new LowLightController({ torchMode: 'manual', exposure: null, torchSupported: true });
    expect(c.update(dark, 0)).toEqual([{ type: 'torchHint', show: true }]);
    expect(c.update({ meanLuma: 80, saturatedRatio: 0 }, 500)).toEqual([{ type: 'torchHint', show: false }]);
  });
  it('torch glare keeps the torch on; very bright for 3 s turns it off; 3 s hysteresis', () => {
    const c = new LowLightController({ torchMode: 'auto', exposure: null, torchSupported: true });
    c.update(dark, 0);
    expect(c.torchOn).toBe(true);
    // glare: saturated → stays on regardless of time
    for (let t = 500; t < 10000; t += 500) c.update({ meanLuma: 200, saturatedRatio: 0.2 }, t);
    expect(c.torchOn).toBe(true);
    // very bright, not saturated: off only after 3 s sustained
    c.update({ meanLuma: 200, saturatedRatio: 0 }, 10000);
    c.update({ meanLuma: 200, saturatedRatio: 0 }, 12000);
    expect(c.torchOn).toBe(true);
    expect(c.update({ meanLuma: 200, saturatedRatio: 0 }, 13000)).toContainEqual({ type: 'torch', on: false });
    // dark again right away: hysteresis blocks re-enabling for 3 s
    c.update(dark, 13500);
    c.update(dark, 15000);
    expect(c.torchOn).toBe(false);
    c.update(dark, 16100);
    expect(c.torchOn).toBe(true);
  });
  it('user-set torch is never auto-disabled', () => {
    const c = new LowLightController({ torchMode: 'auto', exposure: null, torchSupported: true });
    c.notifyTorch(true, 0);
    for (let t = 0; t < 20000; t += 500) c.update({ meanLuma: 220, saturatedRatio: 0 }, t);
    expect(c.torchOn).toBe(true);
  });
  it('never raises EV below 16 fps and backs off below 15 fps', () => {
    const c = new LowLightController({ torchMode: 'off', exposure: { min: -2, max: 2 }, torchSupported: false, initialEv: 1 });
    expect(c.update({ ...dark, cameraFps: 15.5 }, 0)).toEqual([]);
    expect(c.update({ ...dark, cameraFps: 12 }, 500)).toEqual([{ type: 'exposure', value: 0.667 }]);
    expect(c.update({ ...dark, cameraFps: 30 }, 1000)).toEqual([{ type: 'exposure', value: 1 }]);
  });
  it('fps floor or gain noise makes a dim (not very dark) scene suggest / enable the torch after 1 s', () => {
    const m = new LowLightController({ torchMode: 'manual', exposure: { min: -2, max: 2 }, torchSupported: true });
    const dim = { meanLuma: 45, saturatedRatio: 0 };
    expect(m.update({ ...dim, cameraFps: 15 }, 0)).toEqual([]);
    expect(m.update({ ...dim, cameraFps: 15 }, 1000)).toEqual([{ type: 'torchHint', show: true }]);
    const a = new LowLightController({ torchMode: 'auto', exposure: { min: -2, max: 2 }, torchSupported: true });
    expect(a.update({ ...dim, noiseSigma: 9, cameraFps: 30 }, 0)).toEqual([]);
    expect(a.update({ ...dim, noiseSigma: 9, cameraFps: 30 }, 1100)).toContainEqual({ type: 'torch', on: true });
  });
  it('without noise / fps inputs behaves as luma-only', () => {
    const c = new LowLightController({ torchMode: 'auto', exposure: { min: -2, max: 2 }, torchSupported: true });
    expect(c.update({ meanLuma: 45, saturatedRatio: 0 }, 0)).toEqual([{ type: 'exposure', value: 0.333 }]);
    expect(c.update({ meanLuma: 45, saturatedRatio: 0, noiseSigma: 2, cameraFps: 30 }, 1100))
      .toEqual([{ type: 'exposure', value: 0.667 }]);
  });
  it('steps EV back down when bright', () => {
    const c = new LowLightController({ torchMode: 'off', exposure: { min: -2, max: 2 }, torchSupported: false, initialEv: 1 });
    expect(c.update({ meanLuma: 150, saturatedRatio: 0 }, 0)).toEqual([{ type: 'exposure', value: 0.667 }]);
  });
});

describe('FocusKicker', () => {
  it('kicks after 600 ms of undecoded blurry candidate, rate-limited', () => {
    const k = new FocusKicker();
    const c = { candidate: { x: 0.4, y: 0.5 }, sharpness: 0.05 };
    expect(k.update(c, 0)).toBeNull();
    expect(k.update(c, 500)).toBeNull();
    expect(k.update(c, 700)).toEqual({ x: 0.4, y: 0.5 });
    expect(k.update(c, 1500)).toBeNull();
    expect(k.update(c, 3300)).toEqual({ x: 0.4, y: 0.5 });
  });
  it('no kick when sharp, when decoding, or without candidate', () => {
    const k = new FocusKicker();
    expect(k.update({ candidate: { x: 0, y: 0 }, sharpness: 0.5 }, 0)).toBeNull();
    expect(k.update({ candidate: { x: 0, y: 0 }, sharpness: 0.5 }, 1000)).toBeNull();
    k.notifyDecode(1000);
    expect(k.update({ candidate: { x: 0, y: 0 }, sharpness: 0.01 }, 1200)).toBeNull();
    expect(k.update({ candidate: null, sharpness: 0.01 }, 5000)).toBeNull();
  });
  it('threshold is per backend units (engine 0..1 by default, configurable)', () => {
    expect(new FocusKicker().lowSharpness).toBe(FocusKicker.ENGINE_LOW_SHARPNESS);
    const k = new FocusKicker(0.3);
    const c = { candidate: { x: 0.5, y: 0.5 }, sharpness: 0.2 }; // blurry for 0.3, sharp for the 0.15 default
    k.update(c, 0);
    expect(k.update(c, 700)).toEqual({ x: 0.5, y: 0.5 });
    const d = new FocusKicker();
    d.update(c, 0);
    expect(d.update(c, 700)).toBeNull();
  });
});

describe('camera loss', () => {
  const mk = () => {
    const t = Object.assign(new EventTarget(), { label: 'cam', muted: false, stop: vi.fn(), getSettings: () => ({}), getCapabilities: () => ({}), applyConstraints: async () => {} });
    const stream = { getVideoTracks: () => [t], getTracks: () => [t] } as unknown as MediaStream;
    let permCb: (() => void) | null = null;
    const perm = { state: 'granted', set onchange(f: (() => void) | null) { permCb = f; }, get onchange() { return permCb; } };
    const timers: Array<() => void> = [];
    const cam = new CameraController({ permissions: { query: async () => perm as never }, setTimeout: (fn) => timers.push(fn) });
    const lost: Array<[string, boolean]> = [];
    cam.onLost = (e, fatal) => lost.push([e.code, fatal]);
    return { t, stream, cam, perm, lost, timers, fire: () => permCb?.() };
  };
  it('ended: fatal, stream stopped, restart works', async () => {
    const { t, stream, cam, lost } = mk();
    await cam.useStream(stream);
    t.dispatchEvent(new Event('ended'));
    expect(lost).toEqual([['camera-lost', true]]);
    expect(cam.stream).toBeNull();
    await cam.useStream(stream);
    t.dispatchEvent(new Event('ended'));
    expect(lost).toHaveLength(2);
  });
  it('mute: only reported if it lasts; unmute cancels', async () => {
    const { t, stream, cam, lost, timers } = mk();
    await cam.useStream(stream);
    t.muted = true; t.dispatchEvent(new Event('mute'));
    t.muted = false; t.dispatchEvent(new Event('unmute'));
    timers.forEach((f) => f());
    expect(lost).toEqual([]);
    t.muted = true; t.dispatchEvent(new Event('mute'));
    timers.at(-1)!();
    expect(lost).toEqual([['camera-lost', false]]);
    expect(cam.stream).toBe(stream);
  });
  it('permission revoked: camera-denied, fatal; stop() detaches listeners', async () => {
    const { t, stream, cam, perm, lost, fire } = mk();
    await cam.useStream(stream);
    await Promise.resolve();
    perm.state = 'denied'; fire();
    expect(lost).toEqual([['camera-denied', true]]);
    lost.length = 0;
    t.dispatchEvent(new Event('ended'));
    expect(lost).toEqual([]);
  });
});

describe('focus kick orientation', () => {
  it('maps landscape frame point onto a portrait video (iOS), identity otherwise', () => {
    expect(framePointToVideoNorm({ x: 320, y: 90 }, 1280, 720, 720, 1280)).toEqual({ x: 0.875, y: 0.25 });
    expect(framePointToVideoNorm({ x: 320, y: 90 }, 1280, 720, 1280, 720)).toEqual({ x: 0.25, y: 0.125 });
    expect(framePointToVideoNorm({ x: 320, y: 90 }, 1280, 720)).toEqual({ x: 0.25, y: 0.125 });
  });
});
