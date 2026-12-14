#!/usr/bin/env python3
"""Dump every frame of the real clips with truth as PNG, in the suite layout run-stills.mjs reads.
  python3 bench/real/make_stills_suite.py [out_dir=bench/out/real-stills]
One bucket per clip (stem shortened). Clips without "expected" are skipped (a read there cannot be scored)."""
import json, os, sys
import numpy as np
from PIL import Image
sys.path.insert(0, os.path.dirname(__file__))
import run_real as r

out = sys.argv[1] if len(sys.argv) > 1 else os.path.join(r.ROOT, 'bench/out/real-stills')
clips = os.path.join(r.ROOT, 'bench/web/clips/real')
truth = json.load(open(os.path.join(r.ROOT, 'bench/real/truth.json')))['clips']
buckets = []
for fn in sorted(os.listdir(clips)):
    if not fn.endswith('.seclip'): continue
    s = r.stem(fn); exp = truth.get(s, {}).get('expected')
    if not exp: continue
    h = r.read_header(os.path.join(clips, fn)); w, hh = h['width'], h['height']
    b = s.split('-2026')[0] + '-' + s[-9:-5]
    os.makedirs(os.path.join(out, b), exist_ok=True)
    items = []
    with open(os.path.join(clips, fn), 'rb') as f:
        f.seek(h['_offset'])
        for i in range(h['_frames']):
            a = np.frombuffer(f.read(w * hh), np.uint8).reshape(hh, w)
            Image.fromarray(a).save(os.path.join(out, b, 'f%03d.png' % i))
            items.append({'file': 'f%03d.png' % i, 'symbology': exp[0]['symbology'], 'text': exp[0]['text']})
    json.dump({'bucket': b, 'items': items}, open(os.path.join(out, b, 'manifest.json'), 'w'))
    buckets.append(b)
json.dump({'buckets': buckets}, open(os.path.join(out, 'suite.json'), 'w'))
print(len(buckets), 'buckets', out)
