#include "track/tracker.h"

#include <cstring>

namespace se {

namespace {
inline float fmin2(float a, float b) { return a < b ? a : b; }
inline float fmax2(float a, float b) { return a > b ? a : b; }
bool kindsCompatible(CandidateKind a, CandidateKind b) {
  return a == b || a == CandidateKind::Unknown || b == CandidateKind::Unknown;
}
}  // namespace

void quadBounds(const Quad& q, float* x0, float* y0, float* x1, float* y1) {
  float ax = q.p[0].x, ay = q.p[0].y, bx = ax, by = ay;
  for (int i = 1; i < 4; ++i) {
    ax = fmin2(ax, q.p[i].x);
    ay = fmin2(ay, q.p[i].y);
    bx = fmax2(bx, q.p[i].x);
    by = fmax2(by, q.p[i].y);
  }
  *x0 = ax, *y0 = ay, *x1 = bx, *y1 = by;
}

float quadIoU(const Quad& a, const Quad& b) {
  float ax0, ay0, ax1, ay1, bx0, by0, bx1, by1;
  quadBounds(a, &ax0, &ay0, &ax1, &ay1);
  quadBounds(b, &bx0, &by0, &bx1, &by1);
  const float iw = fmin2(ax1, bx1) - fmax2(ax0, bx0), ih = fmin2(ay1, by1) - fmax2(ay0, by0);
  if (iw <= 0 || ih <= 0) return 0;
  const float inter = iw * ih;
  const float uni = (ax1 - ax0) * (ay1 - ay0) + (bx1 - bx0) * (by1 - by0) - inter;
  return uni > 0 ? inter / uni : 0;
}

PointF quadCenter(const Quad& q) {
  PointF c;
  for (int i = 0; i < 4; ++i) c.x += q.p[i].x, c.y += q.p[i].y;
  c.x *= 0.25f;
  c.y *= 0.25f;
  return c;
}

// ---- Kalman1 ---------------------------------------------------------------------------------
void Kalman1::init(float x0, float posVar, float velVar) {
  x = x0;
  v = 0;
  p00 = posVar;
  p01 = 0;
  p11 = velVar;
}

void Kalman1::predict(float dt, float q) {
  x += v * dt;
  // P = F P F^T + Q, F = [1 dt; 0 1], Q = q * [dt^3/3 dt^2/2; dt^2/2 dt]
  const float n00 = p00 + 2 * dt * p01 + dt * dt * p11 + q * dt * dt * dt / 3;
  const float n01 = p01 + dt * p11 + q * dt * dt / 2;
  const float n11 = p11 + q * dt;
  p00 = n00, p01 = n01, p11 = n11;
}

void Kalman1::update(float z, float r) {
  const float s = p00 + r;
  if (s <= 0) return;
  const float k0 = p00 / s, k1 = p01 / s;
  const float y = z - x;
  x += k0 * y;
  v += k1 * y;
  const float n00 = (1 - k0) * p00, n01 = (1 - k0) * p01, n11 = p11 - k1 * p01;
  p00 = n00, p01 = n01, p11 = n11;
}

// ---- Track -----------------------------------------------------------------------------------
PointF Track::velocity() const {
  PointF v;
  for (int i = 0; i < 4; ++i) v.x += kf[2 * i].v, v.y += kf[2 * i + 1].v;
  v.x *= 0.25f;
  v.y *= 0.25f;
  return v;
}

bool Track::centerAt(uint32_t seq, PointF* out) const {
  for (int i = 0; i < histN; ++i)
    if (histSeq[i] == seq) {
      *out = histCenter[i];
      return true;
    }
  return false;
}

// ---- Tracker ---------------------------------------------------------------------------------
void Tracker::reset() {
  for (Track& t : tracks_) t.alive = false;
  lastTs_ = -1;
  dt_ = 1;
}

int Tracker::liveCount() const {
  int n = 0;
  for (const Track& t : tracks_) n += t.alive;
  return n;
}

int Tracker::liveWithHits() const {
  int n = 0;
  for (const Track& t : tracks_) n += t.alive && (t.hits >= 2 || t.lastDecodedStep >= 0);
  return n;
}

void Tracker::predict(double tsMs) {
  float dt = 1;
  if (lastTs_ >= 0 && tsMs > lastTs_) dt = static_cast<float>((tsMs - lastTs_) / 33.333);
  dt = dt < 0.5f ? 0.5f : (dt > 4.f ? 4.f : dt);
  lastTs_ = tsMs;
  dt_ = dt;
  for (Track& t : tracks_) {
    if (!t.alive) continue;
    t.hitThisFrame = false;
    ++t.age;
    for (int k = 0; k < 4; ++k) {
      t.kf[2 * k].predict(dt, 2.f);
      t.kf[2 * k + 1].predict(dt, 2.f);
      t.quad.p[k] = {t.kf[2 * k].x, t.kf[2 * k + 1].x};
    }
  }
}

void Tracker::correct(Track& t, const Quad& q, float r) {
  for (int k = 0; k < 4; ++k) {
    t.kf[2 * k].update(q.p[k].x, r);
    t.kf[2 * k + 1].update(q.p[k].y, r);
    t.quad.p[k] = {t.kf[2 * k].x, t.kf[2 * k + 1].x};
  }
  t.hitThisFrame = true;
}

int Tracker::create(const Candidate& c, bool fromMl) {
  int slot = -1;
  for (int i = 0; i < kMaxTracks && slot < 0; ++i)
    if (!tracks_[i].alive) slot = i;
  if (slot < 0) {  // replace the weakest undecoded track (most misses, then lowest score)
    int best = -1;
    for (int i = 0; i < kMaxTracks; ++i) {
      const Track& t = tracks_[i];
      if (t.lastDecodedStep >= 0 || t.hitThisFrame) continue;
      if (best < 0 || t.missCount > tracks_[best].missCount ||
          (t.missCount == tracks_[best].missCount && t.score < tracks_[best].score))
        best = i;
    }
    if (best < 0 || tracks_[best].score > c.score + 0.2f) return -1;
    slot = best;
  }
  Track& t = tracks_[slot];
  t.id = nextId_++;
  if (nextId_ > 0x3fffffff) nextId_ = 1;
  t.alive = true;
  t.kind = c.kind;
  t.quad = c.quad;
  for (int k = 0; k < 4; ++k) {
    t.kf[2 * k].init(c.quad.p[k].x);
    t.kf[2 * k + 1].init(c.quad.p[k].y);
  }
  t.score = c.score;
  t.angleRad = c.angleRad;
  t.moduleEstimatePx = c.moduleEstimatePx;
  t.fromMl = fromMl;
  t.age = 0;
  t.hits = 1;
  t.missCount = 0;
  t.hitThisFrame = true;
  t.lastDecodedStep = -1;
  t.lastDecodedLevel = -1;
  t.resumePos = 0;
  t.resumeSeq = 0;
  t.c128Partial = 0;
  t.qrFirst = false;
  t.decodedSym = Symbology::None;
  t.decodedHash = 0;
  t.emitted = false;
  t.histN = 0;
  t.fusedSeq = 0;
  if (c.kind != CandidateKind::Linear1D) t.fusion.reset();
  return slot;
}

void Tracker::associate(const Candidate* c, const bool* fromMl, int n, int* trackOf, float minIoU) {
  bool used[kMaxTracks] = {};
  for (int i = 0; i < n; ++i) {
    trackOf[i] = -1;
    int best = -1;
    float bestIoU = minIoU;
    for (int k = 0; k < kMaxTracks; ++k) {
      const Track& t = tracks_[k];
      if (!t.alive || used[k] || !kindsCompatible(t.kind, c[i].kind)) continue;
      const float iou = quadIoU(t.quad, c[i].quad);
      if (iou > bestIoU) bestIoU = iou, best = k;
    }
    const bool ml = fromMl && fromMl[i];
    if (best >= 0) {
      Track& t = tracks_[best];
      used[best] = true;
      trackOf[i] = best;
      ++t.hits;
      t.missCount = 0;
      t.score = c[i].score;
      if (ml && !t.fromMl) {
        // coarse ML box: keep the classic/decode geometry, only count the hit
        t.hitThisFrame = true;
        continue;
      }
      correct(t, c[i].quad, ml ? 64.f : 9.f);
      if (!ml) t.fromMl = false;
      if (t.kind == CandidateKind::Unknown) t.kind = c[i].kind;
      if (c[i].angleRad != 0) t.angleRad = c[i].angleRad;
      if (c[i].moduleEstimatePx > 0) t.moduleEstimatePx = c[i].moduleEstimatePx;
    } else {
      const int s = create(c[i], ml);
      if (s >= 0) used[s] = true;
      trackOf[i] = s;
    }
  }
}

void Tracker::correctDecoded(int idx, const Quad& q) {
  if (idx < 0 || idx >= kMaxTracks || !tracks_[idx].alive) return;
  Track& t = tracks_[idx];
  correct(t, q, 2.f);
  t.missCount = 0;
  t.fromMl = false;
}

void Tracker::endFrame(uint32_t seq) {
  for (Track& t : tracks_) {
    if (!t.alive) continue;
    if (!t.hitThisFrame) {
      if (++t.missCount > kMaxMisses) {
        t.alive = false;
        continue;
      }
    }
    // registration history (most recent first)
    const int n = t.histN < kTrackHistory ? t.histN + 1 : kTrackHistory;
    for (int i = n - 1; i > 0; --i) {
      t.histCenter[i] = t.histCenter[i - 1];
      t.histSeq[i] = t.histSeq[i - 1];
    }
    t.histCenter[0] = t.center();
    t.histSeq[0] = seq;
    t.histN = n;
  }
}

// ---- Confirmer --------------------------------------------------------------------------------
void Confirmer::reset() {
  for (Recent& r : recent_) r = Recent{};
  next_ = 0;
}

uint32_t Confirmer::hashText(Symbology s, const char* text, int len) {
  uint32_t h = 2166136261u ^ static_cast<uint32_t>(s);
  h *= 16777619u;
  for (int i = 0; i < len; ++i) {
    h ^= static_cast<uint8_t>(text[i]);
    h *= 16777619u;
  }
  h ^= static_cast<uint32_t>(len);
  return h * 16777619u;
}

Confirmer::Verdict Confirmer::check(const DecodeResult& r, double tsMs, const ConfirmConfig& cfg, Track* t) {
  if (r.status != Status::Ok || r.textLen < 0) return Verdict::Rejected;
  const int minLen = r.symbology == Symbology::QR ? cfg.minLenQr : cfg.minLenCode128;
  if (r.textLen < (minLen < 1 ? 1 : minLen)) return Verdict::Rejected;
  // QR and Code 128 are strong symbologies (checksum / RS): emit on the first valid read.
  const uint32_t h = hashText(r.symbology, r.text, r.textLen);
  if (cfg.cooldownMs < 0) {  // continuous mode
    if (t) t->decodedSym = r.symbology, t->decodedHash = h, t->emitted = true;
    return Verdict::Emit;
  }
  bool dup = false;
  if (t && cfg.perTrackDedupe && t->emitted && t->decodedHash == h) dup = true;
  int slot = -1;
  for (int i = 0; i < kRecent; ++i)
    if (recent_[i].hash == h && recent_[i].ts > -1e17) {
      slot = i;
      if (tsMs - recent_[i].ts < cfg.cooldownMs) dup = true;
    }
  if (t) t->decodedSym = r.symbology, t->decodedHash = h;
  if (dup) {
    // a held code keeps its cool-down alive (no re-emit while it stays in view)
    if (slot >= 0 && t && t->emitted && t->decodedHash == h) recent_[slot].ts = tsMs;
    return Verdict::Suppressed;
  }
  if (slot < 0) {
    slot = next_;
    next_ = (next_ + 1) % kRecent;
  }
  recent_[slot].hash = h;
  recent_[slot].ts = tsMs;
  if (t) t->emitted = true;
  return Verdict::Emit;
}

// ---- FrameHistory -----------------------------------------------------------------------------
int FrameHistory::push(int slot, uint32_t seq, int w, int h) {
  if (depth_ == 0) return slot;
  int evicted = -1;
  if (n_ == depth_) {
    evicted = e_[n_ - 1].slot;
    --n_;
  }
  for (int i = n_; i > 0; --i) e_[i] = e_[i - 1];
  e_[0] = E{slot, seq, w, h};
  ++n_;
  return evicted;
}

}  // namespace se
