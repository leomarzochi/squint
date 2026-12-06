// Weak fallbacks used when se_malloc_counter (the counting operator new) is not linked.
// The strong definitions in malloc_counter.cpp win whenever that object is linked.
#include "mem/malloc_counter.h"

namespace se {
__attribute__((weak)) bool mallocCounterActive() { return false; }
__attribute__((weak)) uint64_t mallocCount() { return 0; }
__attribute__((weak)) uint64_t mallocBytes() { return 0; }
}  // namespace se
