# Patches to vendored third-party code

Every change to `third_party/` outside of a clean upstream import is listed here
(AGENTS.md no-go list). Upstream status: `not submitted` / `submitted <link>` / `merged <version>`.

| # | Library | File(s) | Change | Reason | Upstream status | Owner |
|---|---|---|---|---|---|---|
| E-1 | zxing-cpp v3.2.0 | `core/src/qrcode/QRDecoder.h`, `core/src/qrcode/QRDecoder.cpp` | Adds `QRCode::DecodeBitStreamModel2(dataBytes, version, ecLevel, mirrored)` (thin public wrapper over the file-static `DecodeBitStream`) and `QRCode::DecodeWithErasures(BitMatrix, erasureFlags, n, &ecUsed)` (Decode() with per-raw-codeword erasure flags mapped to RS blocks; a block with > numECC-2 erasures fails). Both inside `#ifndef ZXING_SE_NO_PATCHES` and `[web-scan-engine patch E-1]` markers; ~85 added lines, no existing line changed except one `#include <cmath>`. | decode2d does its own sampling, codeword extraction and per-block RS-with-erasures retries, then needs zxing's bit-stream decoder (modes, ECI, FNC1, structured append), which is not exported. `DecodeWithErasures` is the BitMatrix + erasure entry point asked for by ADR-2. RS with known erasures needed **no patch**: v3.2.0's librscpp `decode()` already implements the erasure locator + Forney (`2e + E <= n-k`); decode2d calls the public `ReedSolomonDecode(..., erasures)` and the tests in `core/decode2d/tests/test_rs.cpp` exercise it at the capacity boundary. | not submitted | E |

Notes
- zxing-cpp v3.2.0 carries patch E-1 only (see table). Build-level settings (formats compiled out,
  exception-handling flags for WASM) live in the root `CMakeLists.txt`, not in zxing's tree.
- Expected next entry: **RS decoding with an erasure list** (Forney with known erasure positions)
  plus bit-matrix-with-confidence entry points (docs/01 ADR-2, roadmap P4.3), added by agent E.
- SIMDe v0.8.2 (`third_party/simde`) is an unmodified amalgamated header.
