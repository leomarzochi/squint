#include "track/tracker.h"

#include <cstring>

#include "doctest.h"

using namespace se;

namespace {
Candidate box(float x, float y, float w, float h, CandidateKind k = CandidateKind::Linear1D, float score = 0.8f) {
  Candidate c;
  c.quad.p[0] = {x, y};
  c.quad.p[1] = {x + w, y};
  c.quad.p[2] = {x + w, y + h};
  c.quad.p[3] = {x, y + h};
  c.kind = k;
  c.score = score;
  return c;
}
DecodeResult result(Symbology s, const char* text) {
  DecodeResult r;
  r.status = Status::Ok;
  r.symbology = s;
  r.textLen = static_cast<int>(std::strlen(text));
  std::memcpy(r.text, text, static_cast<size_t>(r.textLen));
  return r;
}
}  // namespace

TEST_CASE("quad IoU") {
  CHECK(quadIoU(box(0, 0, 10, 10).quad, box(0, 0, 10, 10).quad) == doctest::Approx(1));
  CHECK(quadIoU(box(0, 0, 10, 10).quad, box(5, 0, 10, 10).quad) == doctest::Approx(1.0 / 3));
  CHECK(quadIoU(box(0, 0, 10, 10).quad, box(20, 0, 10, 10).quad) == 0);
}

TEST_CASE("tracker: constant-velocity prediction follows a moving box") {
  static Tracker tr;
  tr.reset();
  int of[1];
  double ts = 0;
  for (int f = 0; f < 12; ++f) {
    tr.predict(ts);
    Candidate c = box(100.f + 6.f * f, 200.f, 120, 40);
    tr.associate(&c, nullptr, 1, of);
    CHECK(of[0] == 0);  // always the same track
    tr.endFrame(static_cast<uint32_t>(f + 1));
    ts += 33.333;
  }
  CHECK(tr.liveCount() == 1);
  const Track& t = tr.at(0);
  CHECK(t.velocity().x == doctest::Approx(6.f).epsilon(0.15));
  // predict one frame ahead without a measurement: the box keeps moving
  tr.predict(ts);
  CHECK(tr.at(0).quad.p[0].x == doctest::Approx(100.f + 6.f * 12).epsilon(0.03));
  PointF c0;
  CHECK(t.centerAt(12, &c0));
  CHECK(!t.centerAt(1, &c0));  // only kTrackHistory frames kept
}

TEST_CASE("tracker: kinds do not associate, drop after 10 misses, capacity replacement") {
  static Tracker tr;
  tr.reset();
  Candidate cs[2] = {box(0, 0, 100, 40, CandidateKind::Linear1D), box(0, 0, 100, 40, CandidateKind::Matrix2D)};
  int of[2];
  tr.predict(0);
  tr.associate(cs, nullptr, 2, of);
  CHECK(of[0] >= 0);
  CHECK(of[1] >= 0);
  CHECK(of[0] != of[1]);
  tr.endFrame(1);
  for (int f = 0; f < Tracker::kMaxMisses; ++f) {
    tr.predict(33.3 * (f + 1));
    tr.endFrame(static_cast<uint32_t>(f + 2));
  }
  CHECK(tr.liveCount() == 2);  // 10 misses: still alive
  tr.predict(400);
  tr.endFrame(20);
  CHECK(tr.liveCount() == 0);  // 11th miss drops
  // capacity: more candidates than slots -> weakest replaced, never more than kMaxTracks
  Candidate many[Tracker::kMaxTracks + 3];
  int ofm[Tracker::kMaxTracks + 3];
  for (int i = 0; i < Tracker::kMaxTracks + 3; ++i) many[i] = box(200.f * i, 0, 100, 40);
  tr.predict(500);
  tr.associate(many, nullptr, Tracker::kMaxTracks, ofm);
  tr.endFrame(21);
  tr.predict(533);
  tr.associate(many + Tracker::kMaxTracks, nullptr, 3, ofm);
  CHECK(tr.liveCount() == Tracker::kMaxTracks);
}

TEST_CASE("tracker: ML-only boxes do not override classic geometry") {
  static Tracker tr;
  tr.reset();
  int of[1];
  tr.predict(0);
  Candidate c = box(100, 100, 200, 60);
  tr.associate(&c, nullptr, 1, of);
  tr.endFrame(1);
  tr.predict(33);
  Candidate ml = box(90, 90, 230, 90);
  const bool isMl = true;
  tr.associate(&ml, &isMl, 1, of);
  REQUIRE(of[0] == 0);
  CHECK(tr.at(0).quad.p[0].x == doctest::Approx(100).epsilon(0.02));
  CHECK(tr.at(0).hitThisFrame);
}

TEST_CASE("confirmer: min length, strong symbologies emit at once, per-track dedupe and cool-down") {
  static Confirmer cf;
  static Tracker tr;
  cf.reset();
  tr.reset();
  ConfirmConfig cfg;
  cfg.minLenQr = 4;
  cfg.cooldownMs = 1500;
  int of[2];
  Candidate cs[2] = {box(0, 0, 100, 100, CandidateKind::Matrix2D), box(400, 0, 100, 40)};
  tr.predict(0);
  tr.associate(cs, nullptr, 2, of);
  Track* a = &tr.at(of[0]);
  Track* b = &tr.at(of[1]);
  CHECK(cf.check(result(Symbology::QR, "abc"), 0, cfg, a) == Confirmer::Verdict::Rejected);
  CHECK(cf.check(result(Symbology::QR, "abcd"), 0, cfg, a) == Confirmer::Verdict::Emit);
  CHECK(cf.check(result(Symbology::QR, "abcd"), 40, cfg, a) == Confirmer::Verdict::Suppressed);   // same track
  CHECK(cf.check(result(Symbology::QR, "abcd"), 100, cfg, b) == Confirmer::Verdict::Suppressed);  // cool-down
  CHECK(cf.check(result(Symbology::Code128, "abcd"), 100, cfg, b) == Confirmer::Verdict::Emit);   // other symbology
  CHECK(cf.check(result(Symbology::QR, "abcd"), 5000, cfg, nullptr) == Confirmer::Verdict::Emit); // cool-down over
  // continuous mode
  cfg.cooldownMs = -1;
  CHECK(cf.check(result(Symbology::QR, "abcd"), 5001, cfg, a) == Confirmer::Verdict::Emit);
  CHECK(cf.check(result(Symbology::QR, "abcd"), 5002, cfg, a) == Confirmer::Verdict::Emit);
  // Code128 min length default 1
  cfg.cooldownMs = 0;
  CHECK(cf.check(result(Symbology::Code128, "7"), 6000, cfg, nullptr) == Confirmer::Verdict::Emit);
}

TEST_CASE("frame history ring returns the evicted slot") {
  FrameHistory h;
  h.reset();
  CHECK(h.push(0, 1, 640, 360) == -1);
  CHECK(h.push(1, 2, 640, 360) == -1);
  CHECK(h.push(2, 3, 640, 360) == -1);
  CHECK(h.push(3, 4, 640, 360) == -1);
  CHECK(h.size() == 4);
  CHECK(h.push(4, 5, 640, 360) == 0);
  CHECK(h.slot(0) == 4);
  CHECK(h.seq(3) == 2);
  h.setDepth(0);
  CHECK(h.size() == 0);
  CHECK(h.push(7, 6, 640, 360) == 7);
}
