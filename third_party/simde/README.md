# SIMDe (vendored subset)

- Upstream: https://github.com/simd-everywhere/simde
- Version: v0.8.2, amalgamated release (`simde-amalgamated-0.8.2.tar.xz`)
- Files: `simde/wasm/simd128.h` only (single-file amalgamation, unmodified)
- License: MIT (see `LICENSE` and the header of `simd128.h`)
- Use: native builds map `wasm_simd128.h` intrinsics via `core/simd/simd.h` so SIMD kernels are testable natively.
