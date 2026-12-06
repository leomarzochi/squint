#include "doctest.h"
#include "mem/arena.h"
#include "mem/malloc_counter.h"

#include <cstdint>
#include <initializer_list>

using namespace se;

TEST_CASE("arena: 64-byte alignment, capacity, reset, rewind") {
  Arena a;
  REQUIRE(a.init(4096) == Status::Ok);
  void* p1 = a.alloc(1);
  void* p2 = a.alloc(10);
  REQUIRE(p1);
  REQUIRE(p2);
  CHECK(reinterpret_cast<uintptr_t>(p1) % 64 == 0);
  CHECK(reinterpret_cast<uintptr_t>(p2) % 64 == 0);
  CHECK(static_cast<uint8_t*>(p2) - static_cast<uint8_t*>(p1) == 64);
  auto* small = a.alloc(3, 4);
  CHECK(reinterpret_cast<uintptr_t>(small) % 4 == 0);

  auto m = a.mark();
  CHECK(a.alloc(100000) == nullptr);
  CHECK(a.failedAllocs() == 1);
  void* p3 = a.alloc(256);
  REQUIRE(p3);
  a.rewind(m);
  CHECK(a.alloc(256) == p3);
  size_t u = a.used();
  {
    ArenaScope s(a);
    CHECK(a.alloc(1024) != nullptr);
  }
  CHECK(a.used() == u);

  size_t hw = a.highWater();
  a.reset();
  CHECK(a.used() == 0);
  CHECK(a.highWater() == hw);
  CHECK(a.alloc(1) == p1);
}

TEST_CASE("arena: allocImage pads stride to 16 and aligns to 64") {
  Arena a;
  REQUIRE(a.init(1 << 20) == Status::Ok);
  for (int w : {1, 15, 16, 17, 33, 1279, 1280}) {
    ImageView v = a.allocImage(w, 3);
    REQUIRE(v.data);
    CHECK(v.w == w);
    CHECK(v.stride % 16 == 0);
    CHECK(v.stride >= w);
    CHECK(v.stride - w < 16);
    CHECK(reinterpret_cast<uintptr_t>(v.data) % 64 == 0);
  }
  CHECK(a.allocImage(0, 5).data == nullptr);
}

TEST_CASE("arena: external memory") {
  alignas(64) static uint8_t buf[1024];
  Arena a;
  a.initExternal(buf, sizeof buf);
  CHECK(a.alloc(512) == buf);
  CHECK(a.alloc(512) == buf + 512);
  CHECK(a.alloc(1) == nullptr);
}

TEST_CASE("frame pool: acquire / release / capacity") {
  FramePool pool;
  REQUIRE(pool.init(3, 1280, 720) == Status::Ok);
  int i0, i1, i2, i3;
  ImageView f0 = pool.acquire(1280, 720, &i0);
  ImageView f1 = pool.acquire(640, 480, &i1);
  ImageView f2 = pool.acquire(720, 1280, &i2);  // portrait fits the same byte budget
  ImageView f3 = pool.acquire(16, 16, &i3);
  REQUIRE(f0.data);
  REQUIRE(f1.data);
  REQUIRE(f2.data);
  CHECK(f3.data == nullptr);
  CHECK(i3 == -1);
  CHECK(pool.inUse() == 3);
  for (auto& f : {f0, f1, f2}) {
    CHECK(reinterpret_cast<uintptr_t>(f.data) % 64 == 0);
    CHECK(f.stride % 16 == 0);
  }
  CHECK(f1.stride == 640);
  CHECK(i0 != i1);
  pool.releaseFrame(i1);
  int i4;
  ImageView f4 = pool.acquire(1280, 720, &i4);
  CHECK(i4 == i1);
  CHECK(f4.data == f1.data);
  CHECK(pool.acquire(1920, 1080, &i4).data == nullptr);
  CHECK(pool.init(0, 10, 10) == Status::InvalidArgument);
}

TEST_CASE("malloc counter counts operator new and stays flat in arena paths") {
  REQUIRE(mallocCounterActive());
  static int* volatile sink = nullptr;  // defeat new/delete elision
  AllocCounter c;
  sink = new int(3);
  delete sink;
  sink = new int[17];
  delete[] sink;
  CHECK(c.delta() == 2);

  Arena a;
  REQUIRE(a.init(1 << 16) == Status::Ok);
  c.restart();
  for (int frame = 0; frame < 100; ++frame) {
    a.reset();
    ImageView v = a.allocImage(64, 64);
    v.data[0] = 1;
    a.allocArray<uint32_t>(256);
  }
  CHECK(c.delta() == 0);
}
