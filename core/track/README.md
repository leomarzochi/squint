# core/track (agent G)
`Tracker`: 8 tracks, constant-velocity Kalman per quad corner coordinate, greedy bbox-IoU association
(kind-compatible), drop after 10 misses; per track: lastDecodedStep/Level (fast path), resumePos (resumable
cascade), 4 registration centers (temporal denoise), one `QrFusionAccumulator` (QR fusion, ~26 KB).
`Confirmer` (docs/04 §8): QR + Code128 strong -> emit on first valid read; per-symbology min length;
per-track dedupe + (symbology, text) cool-down (default 1500 ms, <0 = continuous).
`FrameHistory`: FramePool slot ring of the last 4 processed frames.
Cost: < 0.01 ms/frame. No heap.
