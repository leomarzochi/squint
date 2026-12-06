# core/mem
- `Arena`: bump allocator. Allocations are 64-byte aligned. It provides `reset()` / `mark()` / `rewind()` / `ArenaScope`, and `allocImage(w,h)` with the stride padded to 16. It returns nullptr on exhaustion and never grows.
- `FramePool`: N preallocated Y8 buffers. Any w x h with `alignStride(w)*h <= bytesPerFrame()` fits, so portrait frames fit a landscape pool.
- `malloc_counter.h`: link `se_malloc_counter` (or configure `-DSE_DEBUG_MALLOC_COUNTER=ON`) to count `operator new` calls. Use `AllocCounter c; ...; CHECK(c.delta()==0)`.
Cost per frame: O(1).
