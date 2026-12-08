/** Read feedback: a short Web Audio beep and optional vibration. No allocations or timers while both are off. */
export class Beeper {
  on = false;
  vibrate = false;
  private ctx: AudioContext | null = null;
  private last = -1e9;

  /** Create or resume the AudioContext. Call from a user gesture (attach, a checkbox click): WebKit needs one. */
  unlock(): void {
    if (!this.on) return;
    try {
      const C: typeof AudioContext | undefined = globalThis.AudioContext ?? (globalThis as { webkitAudioContext?: typeof AudioContext }).webkitAudioContext;
      if (!this.ctx && C) this.ctx = new C();
      void this.ctx?.resume();
    } catch { /* audio unavailable */ }
  }

  /** One beep per call, at most one per 250 ms (continuous mode would otherwise buzz). */
  play(now: number): void {
    if (!this.on && !this.vibrate) return;
    if (now - this.last < 250) return;
    this.last = now;
    try {
      if (this.vibrate) navigator.vibrate?.(50);
      const c = this.ctx;
      if (!this.on || !c || c.state !== 'running') return;
      const o = c.createOscillator(), g = c.createGain(), t = c.currentTime;
      o.type = 'square';
      o.frequency.value = 2000;
      g.gain.setValueAtTime(0.0001, t);
      g.gain.linearRampToValueAtTime(0.15, t + 0.005);
      g.gain.exponentialRampToValueAtTime(0.0001, t + 0.08);
      o.connect(g).connect(c.destination);
      o.start(t);
      o.stop(t + 0.09);
    } catch { /* ignore */ }
  }

  close(): void {
    void this.ctx?.close();
    this.ctx = null;
  }
}
