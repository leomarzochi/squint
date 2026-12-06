// Overlay helpers (main thread drawing only).
import type { Point, ScanResult } from './types.js';

/** Map video-pixel coordinates to element CSS pixels for object-fit: cover | contain. */
export function videoToElementTransform(videoW: number, videoH: number, elW: number, elH: number, fit: 'cover' | 'contain' = 'cover') {
  if (!videoW || !videoH) return { scale: 1, dx: 0, dy: 0 };
  const s = fit === 'cover' ? Math.max(elW / videoW, elH / videoH) : Math.min(elW / videoW, elH / videoH);
  return { scale: s, dx: (elW - videoW * s) / 2, dy: (elH - videoH * s) / 2 };
}

export function mapPoint(p: Point, t: { scale: number; dx: number; dy: number }): Point {
  return { x: p.x * t.scale + t.dx, y: p.y * t.scale + t.dy };
}

/** Draw result quads onto a canvas laid over the video (canvas sized to the element, DPR-aware). */
export function drawQuads(
  canvas: HTMLCanvasElement,
  video: HTMLVideoElement,
  results: Pick<ScanResult, 'quad' | 'text' | 'symbology'>[],
  opts: { fit?: 'cover' | 'contain'; color?: string; label?: boolean } = {},
): void {
  const dpr = globalThis.devicePixelRatio || 1;
  const w = canvas.clientWidth, h = canvas.clientHeight;
  if (canvas.width !== Math.round(w * dpr) || canvas.height !== Math.round(h * dpr)) {
    canvas.width = Math.round(w * dpr);
    canvas.height = Math.round(h * dpr);
  }
  const ctx = canvas.getContext('2d');
  if (!ctx) return;
  ctx.setTransform(dpr, 0, 0, dpr, 0, 0);
  ctx.clearRect(0, 0, w, h);
  const t = videoToElementTransform(video.videoWidth, video.videoHeight, w, h, opts.fit ?? 'cover');
  ctx.lineWidth = 3;
  ctx.strokeStyle = opts.color ?? '#00e676';
  ctx.fillStyle = 'rgba(0,230,118,0.15)';
  ctx.font = '14px system-ui, sans-serif';
  for (const r of results) {
    const pts = r.quad.map((p) => mapPoint(p, t));
    ctx.beginPath();
    pts.forEach((p, i) => (i ? ctx.lineTo(p.x, p.y) : ctx.moveTo(p.x, p.y)));
    ctx.closePath();
    ctx.fill();
    ctx.stroke();
    if (opts.label !== false && pts[0]) {
      const label = `${r.symbology}: ${r.text.length > 40 ? r.text.slice(0, 40) + '…' : r.text}`;
      ctx.fillStyle = 'rgba(0,0,0,0.6)';
      ctx.fillRect(pts[0].x, pts[0].y - 20, ctx.measureText(label).width + 8, 18);
      ctx.fillStyle = '#fff';
      ctx.fillText(label, pts[0].x + 4, pts[0].y - 6);
      ctx.fillStyle = 'rgba(0,230,118,0.15)';
    }
  }
}
