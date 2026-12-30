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

| # | Library | File(s) | Change | Reason | Upstream status | Owner |
|---|---|---|---|---|---|---|
| S-1 | zxing-cpp v3.2.0 | `core/src/oned/ODReader.cpp` | The `Reader` constructor builds only `Code128Reader` when `SE_ONLY_CODE128` is defined (root `CMakeLists.txt` defines it for target `ZXing`); the other 1D reader includes and `emplace_back`s sit inside `#ifndef SE_ONLY_CODE128`. | v1 asks zxing for Code 128 only, but `ODReader` references every 1D reader so all get linked (~25 KB gz). Supersedes the old `-Os` workaround for those files. | not submitted | size diet |
| S-2 | zxing-cpp v3.2.0 | `core/src/Content.cpp`, `core/src/Content.h` | With `ZXING_ENABLE_UNICODE=OFF` (WASM build only), `Content::text(Plain)` / `utf8()` return `renderOrRaw()`: the normal text when `render()` works, else `0xFF` + blocks `[eci u16 LE][len u16 LE][bytes]` (blocks zxing can still convert are ECI 26 UTF-8, the rest raw in their ECI). Native builds keep the tables and never take this path. | Dropping libzueci's tables saves ~100 KB gz, but upstream then returns empty text for every non-ASCII/UTF-8/Latin-1 block (even ASCII tagged Shift_JIS). The JS worker decodes the raw blocks with `TextDecoder` (`js/src/backends/raw-text.ts`). | not submitted | size diet |
