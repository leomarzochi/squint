// Arena (bump allocator) and FramePool. No heap allocation after init().
#pragma once
#include <cstddef>
#include <cstdint>

#include "common/types.h"

namespace se {

constexpr size_t kBufferAlign = 64;  // all image buffers are 64-byte aligned
constexpr int kStrideAlign = 16;     // strides padded to a multiple of 16

inline int alignStride(int w) { return (w + kStrideAlign - 1) & ~(kStrideAlign - 1); }
inline size_t alignUp(size_t v, size_t a) { return (v + a - 1) & ~(a - 1); }

// One-time aligned heap allocation (init paths only, never per frame).
void* alignedAlloc(size_t bytes, size_t align = kBufferAlign);
void alignedFree(void* p);

// Bump allocator. alloc() returns nullptr when out of capacity (never aborts, never grows).
// Typical use: one per-frame arena reset() at the start of every frame, plus mark()/rewind()
// for scoped scratch inside a stage.
class Arena {
 public:
  Arena() = default;
  ~Arena();
  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;

  // Owns a heap block of `capacity` bytes (allocated once).
  Status init(size_t capacity);
  // Uses caller memory (not freed by the arena). `mem` should be 64-byte aligned.
  void initExternal(void* mem, size_t capacity);
  void release();

  void* alloc(size_t bytes, size_t align = kBufferAlign);
  template <class T>
  T* allocArray(size_t n, size_t align = kBufferAlign) {
    return static_cast<T*>(alloc(n * sizeof(T), align < alignof(T) ? alignof(T) : align));
  }
  // Y8 image with 64-byte aligned base and 16-padded stride. data == nullptr on failure.
  ImageView allocImage(int w, int h);

  struct Marker { size_t offset; };
  Marker mark() const { return {used_}; }
  void rewind(Marker m) { if (m.offset <= used_) used_ = m.offset; }
  void reset() { used_ = 0; }

  size_t used() const { return used_; }
  size_t capacity() const { return cap_; }
  size_t highWater() const { return highWater_; }
  size_t failedAllocs() const { return failed_; }

 private:
  uint8_t* base_ = nullptr;
  size_t cap_ = 0;
  size_t used_ = 0;
  size_t highWater_ = 0;
  size_t failed_ = 0;
  bool owned_ = false;
};

// RAII scratch scope: rewinds the arena on destruction.
class ArenaScope {
 public:
  explicit ArenaScope(Arena& a) : a_(a), m_(a.mark()) {}
  ~ArenaScope() { a_.rewind(m_); }
  ArenaScope(const ArenaScope&) = delete;
  ArenaScope& operator=(const ArenaScope&) = delete;
 private:
  Arena& a_;
  Arena::Marker m_;
};

// N preallocated Y8 buffers of maxW x maxH (stride padded to 16, 64-byte aligned).
class FramePool {
 public:
  static constexpr int kMaxFrames = 8;
  FramePool() = default;
  ~FramePool();
  FramePool(const FramePool&) = delete;
  FramePool& operator=(const FramePool&) = delete;

  Status init(int count, int maxW, int maxH);
  void release();

  // Returns a free buffer viewed as w x h with stride = alignStride(w). Any w x h with
  // alignStride(w) * h <= bytesPerFrame() fits (so 720x1280 fits a 1280x720 pool).
  // index -1 / data == nullptr if none is free or the size exceeds the capacity.
  ImageView acquire(int w, int h, int* index);
  void releaseFrame(int index);
  ImageView view(int index, int w, int h) const;

  int count() const { return count_; }
  int inUse() const;
  int maxW() const { return maxW_; }
  int maxH() const { return maxH_; }
  size_t bytesPerFrame() const { return bytes_; }
  bool fits(int w, int h) const;

 private:
  uint8_t* buf_[kMaxFrames] = {};
  bool used_[kMaxFrames] = {};
  int count_ = 0, maxW_ = 0, maxH_ = 0;
  size_t bytes_ = 0;
};

}  // namespace se
