#!/usr/bin/env bash
# Local CI (P0.6): native build + ctest, WASM simd-st build + ctest (node), the 3 engine
# variants + node smoke test, and the gzip size report with the docs/06 budget check.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
export PATH="$HOME/Library/Python/3.9/bin:$PATH"
export EMSDK_PYTHON="${EMSDK_PYTHON:-$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12}"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
MODULES="${SE_MODULES:-common;simd;mem;frame;preprocess;api}"
JOBS="${JOBS:-4}"
export JOBS

echo "== native =="
cmake --preset native-release -B build/A-native -DSE_MODULES="$MODULES" -DSE_EXTRA_DIRS="" >/dev/null
cmake --build build/A-native -j "$JOBS"
ctest --test-dir build/A-native --output-on-failure

echo "== wasm simd-st tests (node) =="
cmake --preset wasm-simd-st -B build/A-wasm -DSE_MODULES="$MODULES" -DSE_EXTRA_DIRS=wasm >/dev/null
cmake --build build/A-wasm -j "$JOBS"
ctest --test-dir build/A-wasm --output-on-failure

echo "== engine variants =="
SE_MODULES="$MODULES" wasm/build.sh
for v in simd-st scalar-st; do
  node wasm/smoke_test.mjs "dist/engine/engine-$v.js" core/tests/data/api
done

echo "== size budget (docs/06: simd-st <= 450 KB gz, simd-mt <= 470 KB gz, +5% tolerance) =="
fail=0
check() { local f="dist/engine/$1" lim=$2; local gz; gz=$(gzip -9c "$f" | wc -c); gz=$((gz)); \
  local max=$((lim * 1024 * 105 / 100)); printf "%-22s gz %7d B (budget %d KB)\n" "$1" "$gz" "$lim"; \
  [ "$gz" -le "$max" ] || { echo "  OVER BUDGET"; fail=1; }; }
check engine-simd-st.wasm 450
check engine-simd-mt.wasm 470
exit $fail
