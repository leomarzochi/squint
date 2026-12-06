// Monotonic millisecond clock (emscripten_get_now in WASM, steady_clock natively).
#pragma once
#if defined(__EMSCRIPTEN__)
#include <emscripten.h>
#else
#include <chrono>
#endif

namespace se {
inline double nowMs() {
#if defined(__EMSCRIPTEN__)
  return emscripten_get_now();
#else
  using namespace std::chrono;
  return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
#endif
}
}  // namespace se
