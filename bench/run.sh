#!/usr/bin/env bash
# Build se-bench and run it.  Owner: agent C.
#
#   bench/run.sh --suite quick|full|zxing|<dir> [--engine zxing-vanilla|ours] [--out report.json]
#                [--baseline bench/report/baselines/zxing-vanilla-quick.json] [--threads N] [--repeat N] [extra se-bench args]
#   Latency = fastest of --repeat runs per image (default 3), single thread, to resist load from other processes.
#
# - Build dir: build/C-native (override with SE_BENCH_BUILD=...). SE_MODULES defaults to "common", or to "all"
#   when --engine ours is requested, so se_api is built (override with SE_BENCH_MODULES="common;...;api").
# - Generates the synth suite when it is missing (python3 -m ml.synth --bench <suite>), and the zxing samples via fetch.sh.
# - Writes report.json (default bench/out/<engine>-<suite>.json) plus an HTML report next to it, diffed against --baseline
#   when given (default for the quick suite: the zxing-vanilla baseline).
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
export PATH="$HOME/Library/Python/3.9/bin:$PATH"

SUITE=quick; ENGINE=zxing-vanilla; OUT=""; BASELINE=""; THREADS=1; REPEAT=3; EXTRA=()
while [ $# -gt 0 ]; do
  case "$1" in
    --suite) SUITE="$2"; shift 2 ;;
    --engine) ENGINE="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --baseline) BASELINE="$2"; shift 2 ;;
    --threads) THREADS="$2"; shift 2 ;;
    --repeat) REPEAT="$2"; shift 2 ;;
    -h|--help) sed -n 2,12p "$0"; exit 0 ;;
    *) EXTRA+=("$1"); shift ;;
  esac
done

BUILD="${SE_BENCH_BUILD:-$ROOT/build/C-native}"
if [ -n "${SE_BENCH_MODULES:-}" ]; then MODS="$SE_BENCH_MODULES"
elif [ "$ENGINE" = "ours" ]; then MODS="all"
else MODS="common"; fi

cmake --preset native-release -S "$ROOT" -B "$BUILD" -DSE_MODULES="$MODS" -DSE_BUILD_TESTS=OFF >/dev/null
cmake --build "$BUILD" --target se-bench >/dev/null
BIN="$BUILD/bench/cli/se-bench"

case "$SUITE" in
  quick|full)
    if [ ! -f "$ROOT/bench/datasets/synth-$SUITE/suite.json" ]; then
      echo "generating synth-$SUITE ..."; (cd "$ROOT" && python3 -m ml.synth --bench "$SUITE")
    fi ;;
  zxing)
    [ -f "$ROOT/bench/datasets/zxing-samples/suite.json" ] || "$ROOT/bench/fetch.sh" ;;
esac

mkdir -p "$ROOT/bench/out"
OUT="${OUT:-$ROOT/bench/out/$ENGINE-$(basename "$SUITE").json}"
"$BIN" --suite "$SUITE" --engine "$ENGINE" --threads "$THREADS" --repeat "$REPEAT" --per-stage --out "$OUT" --quiet ${EXTRA[@]+"${EXTRA[@]}"}

if [ -z "$BASELINE" ]; then
  case "$SUITE" in
    quick) BASELINE="$ROOT/bench/report/baselines/zxing-vanilla-quick.json" ;;
    zxing) BASELINE="$ROOT/bench/report/baselines/zxing-vanilla-zxing-samples.json" ;;
  esac
fi
HTML="${OUT%.json}.html"
if [ -n "$BASELINE" ] && [ -f "$BASELINE" ] && [ "$(cd "$(dirname "$BASELINE")" && pwd)/$(basename "$BASELINE")" != "$OUT" ]; then
  python3 "$ROOT/bench/report/report.py" "$OUT" --baseline "$BASELINE" --html "$HTML"
else
  python3 "$ROOT/bench/report/report.py" "$OUT" --html "$HTML"
fi
