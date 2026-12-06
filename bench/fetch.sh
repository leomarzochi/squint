#!/usr/bin/env bash
# Fetch / prepare the benchmark datasets into bench/datasets/ (gitignored). Owner: agent C.
#
#   bench/fetch.sh               zxing-cpp blackbox samples (qrcode-*, code128-*, none-*) -> bench/datasets/zxing-samples/
#   bench/fetch.sh --synth       also generate synth-quick (python3 -m ml.synth --bench quick)
#   bench/fetch.sh --synth-full  also generate synth-full
#
# Academic sets are NOT downloaded automatically: none of them combines (a) QR / Code 128 decode ground
# truth and (b) clear redistribution terms that allow commercial use. See bench/datasets/LICENSES.md.
set -euo pipefail
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DS="$ROOT/bench/datasets"
SAMPLES="$ROOT/third_party/zxing-cpp/test/samples"
mkdir -p "$DS"

SYNTH=""
for a in "$@"; do
  case "$a" in
    --synth) SYNTH="quick" ;;
    --synth-full) SYNTH="full" ;;
    -h|--help) sed -n 2,9p "$0"; exit 0 ;;
    *) echo "unknown arg $a" >&2; exit 2 ;;
  esac
done

# ---- zxing-cpp blackbox samples (Apache-2.0, vendored in third_party/zxing-cpp) -------------------
# Images are converted to 8-bit grayscale PNG (webp/jpg -> png) so se-bench only needs stb_image.
# Expected text follows zxing's BlackboxTestRunner rules: <stem>.toml (TextEscaped / TextPlain) or
# <stem>.txt, looking up the stem with trailing "-x", "_x", "!x" parts stripped. Images whose stem ends in
# "!" (or "!f"/"!p") are ones vanilla zxing is *expected to miss*; they are kept and flagged.
python3 - "$SAMPLES" "$DS/zxing-samples" <<'PY'
import json, os, re, shutil, sys
from PIL import Image
src, dst = sys.argv[1], sys.argv[2]
NONG = ["NUL","SOH","STX","ETX","EOT","ENQ","ACK","BEL","BS","HT","LF","VT","FF","CR","SO","SI","DLE","DC1","DC2",
        "DC3","DC4","NAK","SYN","ETB","CAN","EM","SUB","ESC","FS","GS","RS","US"]
def esc(s):
    return "".join("<%s>" % NONG[ord(c)] if ord(c) < 32 else "<DEL>" if ord(c) == 127 else c for c in s)
def toml(path):
    recs, cur = [], {}
    for line in open(path, encoding="utf-8"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("[["):
            if cur: recs.append(cur)
            cur = {}
            continue
        k, _, v = line.partition("=")
        v = v.strip()
        if v.startswith('"') and v.endswith('"'):  # TOML basic string
            v = re.sub(r'\\(u[0-9A-Fa-f]{4}|U[0-9A-Fa-f]{8}|.)', lambda m: {"n": "\n", "t": "\t", "r": "\r", "b": "\b", "f": "\f"}.get(
                m.group(1), chr(int(m.group(1)[1:], 16)) if m.group(1)[0] in "uU" and len(m.group(1)) > 1 else m.group(1)), v[1:-1])
        cur[k.strip()] = v
    if cur: recs.append(cur)
    return recs
def expected(img):
    stem, _ = os.path.splitext(img)
    d = stem
    while True:
        for ext in (".toml", ".txt"):
            if os.path.exists(d + ext):
                return d + ext
        base = os.path.basename(d)
        m = max(base.rfind(c) for c in "-_!")
        if m < 0:
            return None
        d = os.path.join(os.path.dirname(d), base[:m])
if os.path.isdir(dst):
    shutil.rmtree(dst)
os.makedirs(dst)
dirs = sorted(x for x in os.listdir(src) if re.match(r"(qrcode|code128|none)-\d+$", x))
summary = []
for dname in dirs:
    sym = "qr" if dname.startswith("qrcode") else "code128" if dname.startswith("code128") else None
    bucket = "zxing-" + dname
    out = os.path.join(dst, bucket)
    os.makedirs(out)
    items, skipped = [], 0
    for f in sorted(os.listdir(os.path.join(src, dname))):
        if not f.lower().endswith((".png", ".jpg", ".jpeg", ".webp", ".pgm")):
            continue
        p = os.path.join(src, dname, f)
        stem = os.path.splitext(f)[0]
        item = {"file": None, "source": "third_party/zxing-cpp/test/samples/%s/%s" % (dname, f),
                "symbology": sym, "text": None, "text_escaped": None, "quad": None, "module_px": None,
                "zxing_expected_fail": bool(re.search(r"!(f|p)?$", stem))}
        if sym is not None:
            e = expected(p)
            if e is None:
                skipped += 1
                continue
            if e.endswith(".txt"):
                raw = open(e, "rb").read().decode("utf-8", errors="replace")
                item["text"], item["text_escaped"] = raw, esc(raw)
            else:
                recs = toml(e)
                if len(recs) != 1 or "SequenceIndex" in recs[0]:  # multi-symbol / structured append: out of v1 scope
                    skipped += 1
                    continue
                r = recs[0]
                if "TextEscaped" in r:
                    item["text_escaped"] = r["TextEscaped"]
                elif "TextPlain" in r:
                    item["text"] = r["TextPlain"]; item["text_escaped"] = esc(r["TextPlain"])
                else:
                    skipped += 1
                    continue
        name = re.sub(r"[^A-Za-z0-9_.!-]", "_", stem) + ".png"
        Image.open(p).convert("L").save(os.path.join(out, name))
        item["file"] = name
        items.append(item)
    json.dump({"bucket": bucket, "conditions": {"source": "zxing-cpp blackbox samples", "license": "Apache-2.0"},
               "items": items}, open(os.path.join(out, "manifest.json"), "w"), indent=1)
    summary.append(bucket)
    print("  %-22s %3d images (%d skipped: no single-symbol ground truth)" % (bucket, len(items), skipped))
json.dump({"suite": "zxing", "buckets": summary, "generator": "bench/fetch.sh"}, open(os.path.join(dst, "suite.json"), "w"), indent=1)
PY
echo "zxing samples -> $DS/zxing-samples"

if [ -n "$SYNTH" ]; then
  (cd "$ROOT" && python3 -m ml.synth --bench "$SYNTH")
fi
