// Tracker (docs/04 §9), confirmation + dedupe (docs/04 §8) and the frame history ring (docs/03:
// the last 4 frames, for temporal denoise). Fixed-size, no heap allocation.
#pragma once
#include <cstdint>

#include "common/types.h"
#include "decode2d/qr_decode.h"

namespace se {

// Axis-aligned bounding-box IoU of two quads (0..1).
float quadIoU(const Quad& a, const Quad& b);
PointF quadCenter(const Quad& q);
// Bounding box of a quad: x0, y0, x1, y1.
void quadBounds(const Quad& q, float* x0, float* y0, float* x1, float* y1);

// Constant-velocity Kalman filter on one coordinate: state (x, v), dt in frames.
struct Kalman1 {
  float x = 0, v = 0;
  float p00 = 0, p01 = 0, p11 = 0;
  void init(float x0, float posVar = 4.f, float velVar = 25.f);
  void predict(float dt, float q);
  void update(float z, float r);
};

constexpr int kTrackHistory = 4;  // registration centers kept per track (temporal denoise)

struct Track {
  int id = -1;
  bool alive = false;
  CandidateKind kind = CandidateKind::Unknown;
  Kalman1 kf[8];                // x0, y0, ... x3, y3 of the quad corners
  Quad quad;                    // current estimate (predicted, then corrected)
  float score = 0;
  float angleRad = 0;
  float moduleEstimatePx = 0;
  bool fromMl = false;          // only ML evidence so far (no classic finder / decode)
  int age = 0, hits = 0, missCount = 0;
  bool hitThisFrame = false;
  // cascade state
  int lastDecodedStep = -1;     // step that decoded last (fast path [A])
  int lastDecodedLevel = -1;    // docs/04 §7 level of that step
  int resumePos = 0;            // resumable cascade: next step position if cut off by the deadline
  uint32_t resumeSeq = 0;       // frame the resume position was stored on
  int c128Partial = 0;          // longest anchored Code 128 partial of the last raw attempt (symbols)
  bool qrFirst = false;         // QR cut off by the deadline last frame: goes first now (every other frame at most)
  // decode memory (dedupe per track)
  Symbology decodedSym = Symbology::None;
  uint32_t decodedHash = 0;
  bool emitted = false;
  // registration history: center per frame sequence number
  PointF histCenter[kTrackHistory];
  uint32_t histSeq[kTrackHistory] = {};
  int histN = 0;
  // multi-frame QR fusion (QR tracks only)
  uint32_t fusedSeq = 0;
  float fusedQuality = 0;  // best grid added from frame fusedSeq
  QrFusionAccumulator fusion;

  PointF center() const { return quadCenter(quad); }
  PointF velocity() const;      // px per frame (mean of the corner velocities)
  bool centerAt(uint32_t seq, PointF* out) const;
};

class Tracker {
 public:
  static constexpr int kMaxTracks = 8;
  static constexpr int kMaxMisses = 10;   // dropped after 10 missed frames

  void reset();
  // Advance all tracks to tsMs (dt in frames of 33.3 ms, clamped to [0.5, 4]).
  void predict(double tsMs);
  // Greedy IoU association of n candidates (in descending score order) with live tracks of a
  // compatible kind. Matched tracks are corrected with the candidate quad; unmatched candidates
  // start new tracks (replacing the weakest undecoded track when full). trackOf[i] = track index
  // or -1. A candidate from the ML localizer only (fromMl[i]) never overrides the geometry of a
  // track that has classic or decode evidence.
  void associate(const Candidate* c, const bool* fromMl, int n, int* trackOf, float minIoU = 0.2f);
  // Measurement from a successful decode (precise quad).
  void correctDecoded(int idx, const Quad& q);
  // Miss counting + drop, and records the registration center for frame `seq`.
  void endFrame(uint32_t seq);

  Track& at(int i) { return tracks_[i]; }
  const Track& at(int i) const { return tracks_[i]; }
  int liveCount() const;
  int liveWithHits() const;  // tracks hit in at least 2 frames (real codes, not one-off FPs)

 private:
  int create(const Candidate& c, bool fromMl);
  void correct(Track& t, const Quad& q, float r);
  Track tracks_[kMaxTracks];
  int nextId_ = 1;
  double lastTs_ = -1;
  float dt_ = 1;
};

// ---- Confirmation + dedupe (docs/04 §8) -------------------------------------------------------
struct ConfirmConfig {
  int minLenQr = 1;
  int minLenCode128 = 1;
  double cooldownMs = 1500;   // (symbology, text) cool-down; < 0 = continuous (no dedupe at all)
  bool perTrackDedupe = true; // a live track emits a given text once
};

class Confirmer {
 public:
  enum class Verdict { Emit, Suppressed, Rejected };
  void reset();
  // Strong symbologies (QR, Code128) are emitted on the first valid read. Rejected = fails the
  // per-symbology minimum length (not a read). Suppressed = valid, but a duplicate (track or cool-down).
  // Updates the track's decode memory and the cool-down table on Emit.
  Verdict check(const DecodeResult& r, double tsMs, const ConfirmConfig& cfg, Track* t);
  static uint32_t hashText(Symbology s, const char* text, int len);

 private:
  struct Recent {
    uint32_t hash = 0;
    double ts = -1e18;
  };
  static constexpr int kRecent = 16;
  Recent recent_[kRecent];
  int next_ = 0;
};

// ---- Frame history ring ----------------------------------------------------------------------
// Holds FramePool slot indices of the last kDepth processed frames (most recent first).
class FrameHistory {
 public:
  static constexpr int kDepth = 4;
  void reset() { n_ = 0; }
  // Pushes a processed frame. Returns the evicted slot (to be reused as the next write buffer),
  // or -1 if the ring was not full yet.
  int push(int slot, uint32_t seq, int w, int h);
  int size() const { return n_; }
  int slot(int i) const { return e_[i].slot; }       // i = 0 most recent
  uint32_t seq(int i) const { return e_[i].seq; }
  bool sameSize(int i, int w, int h) const { return e_[i].w == w && e_[i].h == h; }
  void setDepth(int d) { depth_ = d < 0 ? 0 : (d > kDepth ? kDepth : d); if (n_ > depth_) n_ = depth_; }
  int depth() const { return depth_; }

 private:
  struct E { int slot; uint32_t seq; int w, h; };
  E e_[kDepth] = {};
  int n_ = 0;
  int depth_ = kDepth;
};

}  // namespace se
