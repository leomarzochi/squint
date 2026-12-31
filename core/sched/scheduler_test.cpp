#include "sched/scheduler.h"
#include "sched/tools/seclip_header.h"

#include "doctest.h"

using namespace se;

TEST_CASE("tier config: N 3/4/6, max level 4/6/6") {
  CHECK(tierConfig(1).nCandidates == 3);
  CHECK(tierConfig(1).maxLevel == 4);
  CHECK(tierConfig(2).nCandidates == 4);
  CHECK(tierConfig(2).maxLevel == 6);
  CHECK(tierConfig(3).nCandidates == 6);
  CHECK(tierConfig(0).tier == 2);  // auto -> mid
}

TEST_CASE("scheduler deadline and timeUp hook") {
  Scheduler s;
  s.begin(0);
  CHECK(!s.hasDeadline());
  CHECK(!s.expired());
  CHECK(!Scheduler::timeUp(&s));
  s.beginAt(schedNowMs() - 10, 5);  // started 10 ms ago with 5 ms budget
  CHECK(s.hasDeadline());
  CHECK(s.expired());
  CHECK(Scheduler::timeUp(&s));
  CHECK(s.timeLeft() < 0);
  s.begin(1000);
  CHECK(s.timeLeft() > 900);
  CHECK(s.canAfford(10));
  CHECK(!s.canAfford(2000));
  CHECK(!Scheduler::timeUp(nullptr));
}

TEST_CASE("work queue: priority order, FIFO on ties, capacity") {
  WorkQueue q;
  q.push({workPriority(1, 2, 0.9f), 0, 0});
  q.push({workPriority(1, 0, 0.2f), 1, 0});
  q.push({workPriority(0, 3, 0.1f), 2, 0});  // fast path first regardless of level
  q.push({workPriority(1, 0, 0.8f), 3, 0});
  q.push({workPriority(1, 0, 0.8f), 4, 0});
  int order[5];
  WorkItem w;
  for (int i = 0; i < 5; ++i) {
    REQUIRE(q.pop(&w));
    order[i] = w.item;
  }
  CHECK(order[0] == 2);
  CHECK(order[1] == 3);
  CHECK(order[2] == 4);
  CHECK(order[3] == 1);
  CHECK(order[4] == 0);
  CHECK(!q.pop(&w));
  for (int i = 0; i < WorkQueue::kCapacity; ++i) CHECK(q.push({1.f, 0, 0}));
  CHECK(!q.push({1.f, 0, 0}));
}

TEST_CASE("cost model attack/decay") {
  CostModel m;
  m.seed(Stage::Ml, 1.0);
  m.update(Stage::Ml, 3.0);
  CHECK(m.estimate(Stage::Ml) == doctest::Approx(2.0));
  for (int i = 0; i < 50; ++i) m.update(Stage::Ml, 1.0);
  CHECK(m.estimate(Stage::Ml) < 1.05);
  m.update(Stage::LocQr, 2.0, 200.0);
  CHECK(m.estimate(Stage::LocQr, 200.0) > 1.0);
}

TEST_CASE("adaptive: engine time above 1/12 s for 2 s degrades, below 1/20 s grows back") {
  Adaptive a;
  a.reset(tierConfig(2));
  double ts = 0;
  for (int i = 0; i < 40; ++i) a.onFrame(ts += 33, 10);  // 30 fps
  CHECK(a.steps() == 0);
  CHECK(a.maxLevel() == 6);
  for (int i = 0; i < 30; ++i) a.onFrame(ts += 125, 125);  // 8 fps for 3.75 s
  CHECK(a.steps() >= 1);
  CHECK(a.maxLevel() <= 5);
  CHECK(a.nCandidates() <= 3);
  const int degraded = a.steps();
  for (int i = 0; i < 400 && a.steps() > 0; ++i) a.onFrame(ts += 33, 10);
  CHECK(a.steps() == 0);
  CHECK(degraded > 0);
  CHECK(a.maxLevel() == 6);
  CHECK(a.nCandidates() == 4);
  // floors
  for (int i = 0; i < 2000; ++i) a.onFrame(ts += 200, 200);
  CHECK(a.maxLevel() >= 1);
  CHECK(a.nCandidates() >= 1);
  // a pause (gap > 2 s) resets the fps measurement
  a.onFrame(ts += 5000, 10);
  CHECK(a.fps() == 0);
}

TEST_CASE("adaptive: a low frame rate alone (JS idles at 8 fps with no code in view) never degrades") {
  Adaptive a;
  a.reset(tierConfig(1));
  double ts = 0;
  for (int i = 0; i < 400; ++i) a.onFrame(ts += 125, 12);  // 50 s of idle
  CHECK(a.steps() == 0);
  CHECK(a.maxLevel() == 4);
  // degraded by real load: recovers at the 20 fps phone cap
  for (int i = 0; i < 40; ++i) a.onFrame(ts += 125, 120);
  CHECK(a.steps() > 0);
  for (int i = 0; i < 400; ++i) a.onFrame(ts += 50, 12);
  CHECK(a.steps() == 0);
}

TEST_CASE("budget shaping: blurry and failing frames are capped, sharp frames keep the budget") {
  Scheduler s;
  // still image: no deadline, never capped
  s.begin(0);
  CHECK_FALSE(s.shapeBudget(0.01f));
  CHECK(s.timeLeft() > 1e8);
  // sharp live frame: full budget
  s.beginAt(1000.0, 33.0);
  CHECK_FALSE(s.shapeBudget(0.8f));
  // fast device: the whole 33 ms fit between two frames at 20 fps, no cap
  s.beginAt(schedNowMs(), 33.0);
  CHECK_FALSE(s.shapeBudget(0.1f));
  // blurry live frame: deadline moves to start + capMs
  s.beginAt(schedNowMs(), 60.0);
  CHECK(s.shapeBudget(0.1f));
  CHECK(s.capped());
  CHECK(s.timeLeft() <= 33.01);
  CHECK(s.timeLeft() > 28.0);
  // slow device: long caller budget, the cap grows with it
  s.beginAt(schedNowMs(), 100.0);
  CHECK(s.shapeBudget(0.1f));
  CHECK(s.timeLeft() <= 40.01);
  CHECK(s.timeLeft() > 35.0);
  // a smaller caller budget is never raised
  s.beginAt(schedNowMs(), 5.0);
  CHECK_FALSE(s.shapeBudget(0.1f));
  CHECK(s.timeLeft() <= 5.01);
  // failure streak caps sharp frames too, a read resets it
  for (int i = 0; i < s.policy().failStreak; ++i) s.endFrame(false, true);
  s.beginAt(schedNowMs(), 60.0);
  CHECK(s.shapeBudget(0.9f));
  s.endFrame(true, false);
  CHECK(s.failStreak() == 0);
  s.beginAt(schedNowMs(), 60.0);
  CHECK_FALSE(s.shapeBudget(0.9f));
  // no deadline hit (e.g. nothing to do) does not grow the streak
  s.endFrame(false, false);
  CHECK(s.failStreak() == 0);
  // fullEvery: every Nth capped frame keeps the full budget
  BudgetPolicy p;
  p.fullEvery = 2;
  s.setPolicy(p);
  s.beginAt(schedNowMs(), 60.0);
  const bool a = s.shapeBudget(0.1f);
  s.beginAt(schedNowMs(), 60.0);
  const bool b = s.shapeBudget(0.1f);
  CHECK(a != b);
  // capBudget never extends
  s.beginAt(1000.0, 10.0);
  s.capBudget(50.0);
  CHECK(s.timeLeft() < 1e8);
}

TEST_CASE("Code 128 level-1 gate") {
  Scheduler s;
  s.begin(0);
  CHECK(s.allowC128Level1(0.f, 5.0));  // still: always
  s.beginAt(schedNowMs(), 33.0);
  CHECK(s.allowC128Level1(0.3f, 5.0));
  CHECK(s.allowC128Level1(0.1f, 5.0));   // 33 ms left >= 2 x 5
  CHECK_FALSE(s.allowC128Level1(0.1f, 20.0));
  s.beginAt(schedNowMs(), 4.0);
  CHECK_FALSE(s.allowC128Level1(0.1f, 5.0));
  CHECK(s.allowC128Level1(0.5f, 5.0));
}

// clip_replay's .seclip header parser: phone recordings put device.cameraSettings (portrait camera
// width/height) before the top-level frame size. Reading the nested one replayed 1920x1080 clips as
// 1080x1920 garbage (no read on any real clip, status/T.md).
TEST_CASE("seclip header: top-level size, escaped expected texts") {
  const std::string h =
      R"({"tags":["x"],"expected":[{"symbology":"qr","text":"{\"id\":\"44\",\"t\":\"lm\"}"},)"
      R"({"symbology":"code128","text":"LVQG42389"}],"device":{"cameraSettings":{"height":1920,"width":1080}},)"
      R"("format":"seclip","width":1920,"height":1080,"timestampsMs":[0,33.5,67],"notes":"width: 5"})";
  se::seclip::SeclipHeader H;
  REQUIRE(se::seclip::parseSeclipHeader(h, &H));
  CHECK(H.width == 1920);
  CHECK(H.height == 1080);
  REQUIRE(H.timestampsMs.size() == 3);
  CHECK(H.timestampsMs[1] == doctest::Approx(33.5));
  REQUIRE(H.expected.size() == 2);
  CHECK(H.expected[0] == R"({"id":"44","t":"lm"})");
  CHECK(H.expected[1] == "LVQG42389");
  se::seclip::SeclipHeader B;
  CHECK_FALSE(se::seclip::parseSeclipHeader(R"({"device":{"width":640,"height":480}})", &B));
}
