#include "mem/arena.h"

#include <cstdlib>

namespace se {

void* alignedAlloc(size_t bytes, size_t align) {
  if (bytes == 0) bytes = align;
  void* p = nullptr;
  if (posix_memalign(&p, align < sizeof(void*) ? sizeof(void*) : align, bytes) != 0) return nullptr;
  return p;
}

void alignedFree(void* p) { std::free(p); }

Arena::~Arena() { release(); }

Status Arena::init(size_t capacity) {
  release();
  capacity = alignUp(capacity, kBufferAlign);
  base_ = static_cast<uint8_t*>(alignedAlloc(capacity, kBufferAlign));
  if (!base_) return Status::OutOfMemory;
  cap_ = capacity;
  owned_ = true;
  used_ = highWater_ = failed_ = 0;
  return Status::Ok;
}

void Arena::initExternal(void* mem, size_t capacity) {
  release();
  base_ = static_cast<uint8_t*>(mem);
  cap_ = capacity;
  owned_ = false;
  used_ = highWater_ = failed_ = 0;
}

void Arena::release() {
  if (owned_ && base_) alignedFree(base_);
  base_ = nullptr;
  cap_ = used_ = 0;
  owned_ = false;
}

void* Arena::alloc(size_t bytes, size_t align) {
  if (!base_ || align == 0 || (align & (align - 1)) != 0) {
    ++failed_;
    return nullptr;
  }
  uintptr_t b = reinterpret_cast<uintptr_t>(base_);
  uintptr_t p = (b + used_ + align - 1) & ~(uintptr_t(align) - 1);
  size_t off = static_cast<size_t>(p - b);
  if (off > cap_ || bytes > cap_ - off) {
    ++failed_;
    return nullptr;
  }
  used_ = off + bytes;
  if (used_ > highWater_) highWater_ = used_;
  return base_ + off;
}

ImageView Arena::allocImage(int w, int h) {
  ImageView v;
  if (w <= 0 || h <= 0) return v;
  int stride = alignStride(w);
  auto* p = static_cast<uint8_t*>(alloc(static_cast<size_t>(stride) * h, kBufferAlign));
  if (!p) return v;
  v.data = p;
  v.w = w;
  v.h = h;
  v.stride = stride;
  return v;
}

FramePool::~FramePool() { release(); }

Status FramePool::init(int count, int maxW, int maxH) {
  release();
  if (count <= 0 || count > kMaxFrames || maxW <= 0 || maxH <= 0) return Status::InvalidArgument;
  bytes_ = alignUp(static_cast<size_t>(alignStride(maxW)) * maxH, kBufferAlign);
  for (int i = 0; i < count; ++i) {
    buf_[i] = static_cast<uint8_t*>(alignedAlloc(bytes_, kBufferAlign));
    if (!buf_[i]) {
      release();
      return Status::OutOfMemory;
    }
    used_[i] = false;
  }
  count_ = count;
  maxW_ = maxW;
  maxH_ = maxH;
  return Status::Ok;
}

void FramePool::release() {
  for (int i = 0; i < kMaxFrames; ++i) {
    if (buf_[i]) alignedFree(buf_[i]);
    buf_[i] = nullptr;
    used_[i] = false;
  }
  count_ = maxW_ = maxH_ = 0;
  bytes_ = 0;
}

bool FramePool::fits(int w, int h) const {
  return w > 0 && h > 0 && static_cast<size_t>(alignStride(w)) * h <= bytes_;
}

ImageView FramePool::view(int index, int w, int h) const {
  ImageView v;
  if (index < 0 || index >= count_ || !fits(w, h)) return v;
  v.data = buf_[index];
  v.w = w;
  v.h = h;
  v.stride = alignStride(w);
  return v;
}

ImageView FramePool::acquire(int w, int h, int* index) {
  if (index) *index = -1;
  if (!fits(w, h)) return {};
  for (int i = 0; i < count_; ++i) {
    if (!used_[i]) {
      used_[i] = true;
      if (index) *index = i;
      return view(i, w, h);
    }
  }
  return {};
}

void FramePool::releaseFrame(int index) {
  if (index >= 0 && index < count_) used_[index] = false;
}

int FramePool::inUse() const {
  int n = 0;
  for (int i = 0; i < count_; ++i) n += used_[i] ? 1 : 0;
  return n;
}

}  // namespace se
