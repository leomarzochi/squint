#!/usr/bin/env bash
# Build the 3 WASM engine variants and copy them to dist/engine/ (loaded by js/ from there).
# usage: wasm/build.sh [variant ...]   (default: simd-st simd-mt scalar-st)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PATH="$HOME/Library/Python/3.9/bin:$PATH"
_SE_PY="$HOME/.local/share/uv/python/cpython-3.12-macos-x86_64-none/bin/python3.12"   # local mac toolchain
[ -z "${EMSDK_PYTHON:-}" ] && [ -x "$_SE_PY" ] && export EMSDK_PYTHON="$_SE_PY"
command -v emcc >/dev/null 2>&1 || source "$HOME/emsdk/emsdk_env.sh" >/dev/null 2>&1
VARIANTS=("$@")
[ ${#VARIANTS[@]} -eq 0 ] && VARIANTS=(simd-st simd-mt scalar-st)
MODULES="${SE_MODULES:-common;simd;mem;frame;preprocess;localize;decode1d;decode2d;ml;track;sched;api}"
mkdir -p "$ROOT/dist/engine"
echo '{ "type": "module" }' > "$ROOT/dist/engine/package.json"   # node: .js glue is ESM
for v in "${VARIANTS[@]}"; do
  B="$ROOT/build/${SE_WASM_BUILD_PREFIX:-G}-wasm-$v"
  cmake --preset "wasm-$v" -S "$ROOT" -B "$B" -DSE_MODULES="$MODULES" -DSE_EXTRA_DIRS=wasm -DSE_BUILD_TESTS=OFF >/dev/null
  cmake --build "$B" --target engine -j "${JOBS:-4}"
  cp "$B/wasm/engine-$v.js" "$B/wasm/engine-$v.wasm" "$ROOT/dist/engine/"
  [ -f "$B/wasm/engine-$v.worker.js" ] && cp "$B/wasm/engine-$v.worker.js" "$ROOT/dist/engine/" || true
done
echo "== sizes (dist/engine) =="
for f in "$ROOT"/dist/engine/engine-*.wasm "$ROOT"/dist/engine/engine-*.js; do
  printf "%-28s %9d B  gz %8d B\n" "$(basename "$f")" "$(wc -c <"$f")" "$(gzip -9c "$f" | wc -c)"
done
