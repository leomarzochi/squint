#!/usr/bin/env bash
# False-read soak in chunks (agent J). Each chunk = one se-bench --soak run with its own seed and a hard
# wall-clock limit, so a long total (1M frames) never runs as one >1 h process. Writes one JSON per chunk
# and a summary line per engine.
#
#   bench/soak/run_chunks.sh --bin build/J-native/bench/cli/se-bench --engine ours-live \
#       --total 1000000 --chunk 100000 --seed 20261201 --threads 4 [--limit-min 40] [--out-dir bench/out/soak-J]
#   bench/soak/run_chunks.sh --summary bench/out/soak-J            (aggregate the chunk JSONs)
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/../.." && pwd)"
BIN="$ROOT/build/J-native/bench/cli/se-bench"; ENGINE=ours-live; TOTAL=1000000; CHUNK=100000; SEED=20261201
THREADS=4; LIMIT_MIN=40; OUT_DIR="$ROOT/bench/out/soak-J"; SUMMARY=""; EXTRA=()
while [ $# -gt 0 ]; do
  case "$1" in
    --bin) BIN="$2"; shift 2 ;;
    --engine) ENGINE="$2"; shift 2 ;;
    --total) TOTAL="$2"; shift 2 ;;
    --chunk) CHUNK="$2"; shift 2 ;;
    --seed) SEED="$2"; shift 2 ;;
    --threads) THREADS="$2"; shift 2 ;;
    --limit-min) LIMIT_MIN="$2"; shift 2 ;;
    --out-dir) OUT_DIR="$2"; shift 2 ;;
    --summary) SUMMARY="$2"; shift 2 ;;
    -h|--help) sed -n 2,9p "$0"; exit 0 ;;
    *) EXTRA+=("$1"); shift ;;
  esac
done

summarize() {
  python3 - "$1" <<'EOF'
import glob, json, os, sys
rows = {}
for p in sorted(glob.glob(os.path.join(sys.argv[1], "*.json"))):
    j = json.load(open(p))
    r = rows.setdefault(j["engine"], {"frames": 0, "results": 0, "false_frames": 0, "chunks": 0, "wall": 0.0, "falses": []})
    r["frames"] += j["frames"]; r["results"] += j["results"]; r["false_frames"] += j["false_frames"]
    r["chunks"] += 1; r["wall"] += j["wall_s"]
    r["falses"] += [f"seed {j['seed']} clip {f['clip']} f{f['frame']} {f['kind']} [{f['variant']}] {f['symbology']}: {f['text']}" for f in j["false_reads"]]
for e, r in rows.items():
    per = r["results"] / max(1, r["frames"])
    ub = 3.0 / max(1, r["frames"])
    print(f"{e}: frames {r['frames']} chunks {r['chunks']} wrong results {r['results']} false frames {r['false_frames']} "
          f"per frame {per:.3g} (0-hit 95% bound {ub:.3g}) wall {r['wall']:.0f} s")
    for f in r["falses"][:20]:
        print("   ", f)
EOF
}

if [ -n "$SUMMARY" ]; then summarize "$SUMMARY"; exit 0; fi
mkdir -p "$OUT_DIR"
n=$(( (TOTAL + CHUNK - 1) / CHUNK ))
for ((i = 0; i < n; ++i)); do
  s=$((SEED + i))
  out="$OUT_DIR/$ENGINE-s$s.json"
  if [ -f "$out" ]; then echo "chunk $i seed $s: done already"; continue; fi
  echo "chunk $i/$n seed $s $(date +%H:%M:%S) load $(sysctl -n vm.loadavg)"
  # hard limit per chunk (no coreutils timeout on macOS; perl alarm+exec did not fire): watchdog kill
  "$BIN" --soak "$CHUNK" --engine "$ENGINE" --soak-seed "$s" --threads "$THREADS" --out "$out" \
    --soak-dump "$OUT_DIR/fails-s$s" ${EXTRA[@]+"${EXTRA[@]}"} > "$OUT_DIR/$ENGINE-s$s.log" 2>&1 &
  pid=$!
  ( sleep $((LIMIT_MIN * 60)); kill "$pid" 2>/dev/null ) &
  wd=$!
  rc=0; wait "$pid" || rc=$?
  kill "$wd" 2>/dev/null || true
  if [ "$rc" -ne 0 ]; then
    echo "chunk $i seed $s FAILED or hit the ${LIMIT_MIN} min limit (see $OUT_DIR/$ENGINE-s$s.log)"
    rm -f "$out"
  fi
  grep -E "TOTAL|per frame|wall" "$OUT_DIR/$ENGINE-s$s.log" || true
done
summarize "$OUT_DIR"
