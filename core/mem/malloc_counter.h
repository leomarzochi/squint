// Debug heap-allocation counter.
//
// Linking `se_malloc_counter` into an executable replaces the global operator new/delete
// with counting versions (C malloc is not intercepted). se_mem links it automatically when
// configured with -DSE_DEBUG_MALLOC_COUNTER=ON (native-debug preset); tests may link it directly.
//
//   se::AllocCounter c;            // snapshot
//   runHotPath();
//   CHECK(c.delta() == 0);         // no operator new calls since the snapshot
#pragma once
#include <cstdint>

namespace se {

// True if the counting operator new is linked into this binary.
bool mallocCounterActive();
// Total operator new calls (all threads) since process start; 0 if not active.
uint64_t mallocCount();
uint64_t mallocBytes();

struct AllocCounter {
  uint64_t start = mallocCount();
  uint64_t delta() const { return mallocCount() - start; }
  void restart() { start = mallocCount(); }
};

}  // namespace se
