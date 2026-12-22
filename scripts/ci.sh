#!/usr/bin/env bash
# Local CI (P0.6): native build + ctest, WASM simd-st build + ctest (node), the 3 engine
# variants + node smoke test, the JS wrapper build, and the gzip size budget check.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"
export PATH="$HOME/Library/Python/3.9/bin:$PATH"
export EMSDK_PYTHON="${EMSDK_PYTHON:-$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12}"
source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
MODULES="${SE_MODULES:-common;simd;mem;frame;preprocess;localize;decode1d;decode2d;ml;track;sched;api}"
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

echo "== JS wrapper =="
npm --prefix js run build >/dev/null

echo "== size budget (hard caps: each engine wasm <= 470 KB gz, JS wrapper <= 35 KB gz) =="
fail=0
gzsize() { gzip -9c <"$1" | wc -c | tr -d ' '; }
for f in dist/engine/engine-*.wasm; do
  gz=$(gzsize "$f")
  printf "%-24s gz %7d B (budget 470 KB)\n" "$(basename "$f")" "$gz"
  [ "$gz" -le $((470 * 1024)) ] || { echo "  OVER BUDGET"; fail=1; }
done
# wrapper = every js/dist .js except the engine-* glue (same set as js/scripts/size-check.mjs)
wrap=0
while IFS= read -r f; do wrap=$((wrap + $(gzsize "$f"))); done < <(find js/dist -name '*.js' ! -name 'engine-*')
printf "%-24s gz %7d B (budget 35 KB)\n" "JS wrapper" "$wrap"
[ "$wrap" -le $((35 * 1024)) ] || { echo "  OVER BUDGET"; fail=1; }
exit $fail
