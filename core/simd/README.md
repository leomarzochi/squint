# core/simd
`simd.h`: write kernels once with `wasm_simd128.h` intrinsics. WASM `-msimd128` uses them directly, native maps them through SIMDe (`third_party/simde`, `SE_USE_SIMDE=ON`), and `scalar-st` compiles only the scalar paths (`SE_SIMD == 0`). `parity.h` (tests only) has a deterministic RNG and bit-exact image/array compare (`se::parity::compare`, `describe`).
Inputs/outputs: none (header-only). Cost: none.
