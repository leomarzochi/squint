// Thin SIMD128 wrapper.
//
// Write kernels ONCE with the standard wasm_simd128.h intrinsics (wasm_u8x16_*, wasm_i16x8_*, v128_t ...).
//  - WASM (-msimd128):  maps to <wasm_simd128.h>                         -> SE_SIMD == 1
//  - Native + SIMDe:    maps to third_party/simde (SSE/NEON underneath)  -> SE_SIMD == 1
//  - scalar-st / no SIMDe: SE_SIMD == 0, only the scalar reference paths are compiled.
//
// Every SIMD kernel must have a scalar reference and a bit-exact parity test (see parity.h).
#pragma once
#include <cstdint>
#include <cstring>

#if defined(__wasm_simd128__)
#include <wasm_simd128.h>
#define SE_SIMD 1
#define SE_SIMD_BACKEND "wasm-simd128"
#elif defined(SE_USE_SIMDE)
#define SIMDE_ENABLE_NATIVE_ALIASES
#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wunused-parameter"
#pragma clang diagnostic ignored "-Wsign-compare"
#endif
#include "simde/wasm/simd128.h"
#if defined(__clang__)
#pragma clang diagnostic pop
#endif
#define SE_SIMD 1
#define SE_SIMD_BACKEND "simde"
#else
#define SE_SIMD 0
#define SE_SIMD_BACKEND "scalar"
#endif

namespace se::simd {

constexpr bool kEnabled = SE_SIMD != 0;
inline const char* backend() { return SE_SIMD_BACKEND; }

#if SE_SIMD
using v128 = v128_t;

// Unaligned loads/stores (WASM has no alignment requirement; SIMDe handles it natively).
inline v128 load(const void* p) { return wasm_v128_load(p); }
inline void store(void* p, v128 v) { wasm_v128_store(p, v); }
// Load 8 bytes into the low half, zero-extended to u16x8.
inline v128 loadU8x8AsU16(const uint8_t* p) { return wasm_u16x8_load8x8(p); }

inline v128 splatU8(uint8_t v) { return wasm_u8x16_splat(v); }
inline v128 splatU16(uint16_t v) { return wasm_i16x8_splat(static_cast<int16_t>(v)); }
inline v128 splatI32(int32_t v) { return wasm_i32x4_splat(v); }
inline v128 splatF32(float v) { return wasm_f32x4_splat(v); }

// Widen u8x16 -> two u16x8.
inline v128 widenLoU8(v128 v) { return wasm_u16x8_extend_low_u8x16(v); }
inline v128 widenHiU8(v128 v) { return wasm_u16x8_extend_high_u8x16(v); }
// Narrow two u16x8 (values may exceed 255, saturated) -> u8x16.
inline v128 narrowU16(v128 lo, v128 hi) { return wasm_u8x16_narrow_i16x8(lo, hi); }

// Pairwise horizontal add of adjacent u8 lanes -> u16x8 (lane i = v[2i] + v[2i+1]).
inline v128 pairAddU8(v128 v) { return wasm_u16x8_extadd_pairwise_u8x16(v); }

// Deinterleave: even / odd bytes of two vectors.
inline v128 evenBytes(v128 a, v128 b) {
  return wasm_i8x16_shuffle(a, b, 0, 2, 4, 6, 8, 10, 12, 14, 16, 18, 20, 22, 24, 26, 28, 30);
}
inline v128 oddBytes(v128 a, v128 b) {
  return wasm_i8x16_shuffle(a, b, 1, 3, 5, 7, 9, 11, 13, 15, 17, 19, 21, 23, 25, 27, 29, 31);
}
#endif

}  // namespace se::simd
