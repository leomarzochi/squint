#!/usr/bin/env python3
"""Real-clip benchmark: live replay (clip_replay) + still mode (se-bench) on sampled frames.

  python3 bench/real/run_real.py [--build build/T-native] [--clips bench/web/clips/real]
                                 [--truth bench/web/clips/real/truth.json] [--still 5] [--engines ours,zxing-vanilla]
                                 [--budget 30] [--tier 2] [--out bench/out/real.json] [--only substr]

Per clip: live read yes/no, frames-to-first-read (f2fr, 1-based processed index in clip order), wrong reads,
ms/frame (median, p95); still mode: frames read / sampled, ms median, per engine.

Truth (truth.json next to the clips, private like them): keyed by clip file stem.
  "expected": reads that count as correct. "others": other real codes in the scene (a read of one is
  reported as "other", not as a false read). Without "expected", any read counts as a read ("?").
The .seclip clips themselves are gitignored (bench/web/clips/); the header's own `expected` is ignored
in favour of truth.json.
"""
import argparse
import json
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def read_header(path):
    with open(path, 'rb') as f:
        if f.read(8) != b'SECLIP01':
            raise ValueError('not a seclip: ' + path)
        n = struct.unpack('<I', f.read(4))[0]
        h = json.loads(f.read(n))
        size = os.fstat(f.fileno()).st_size
    w, hh = h['width'], h['height']
    h['_frames'] = (size - 12 - n) // (w * hh)
    h['_offset'] = 12 + n
    return h


def write_pgm(path, w, h, data):
    with open(path, 'wb') as f:
        f.write(b'P5\n%d %d\n255\n' % (w, h))
        f.write(data)


def stem(path):
    return os.path.splitext(os.path.basename(path))[0]


def run_live(binary, clip, truth, budget, tier):
    args = [binary, '--reads', '--budget', str(budget), '--tier', str(tier)]
    for e in truth.get('expected', []):
        args += ['--expect', e['text']]
    for e in truth.get('others', []):  # "others" pass as correct to clip_replay; split below
        args += ['--expect', e['text']]
    out = subprocess.run(args + [clip], capture_output=True, text=True).stdout
    exp = {e['text'] for e in truth.get('expected', [])}
    res = {'reads': [], 'wrong': []}
    for line in out.splitlines():
        m = re.match(r'\s+(READ|WRONG) f(\d+) sym (\d+) level (-?\d+) source (-?\d+) conf [\d.]+: (.*)$', line)
        if m:
            rec = {'frame': int(m.group(2)), 'sym': int(m.group(3)), 'level': int(m.group(4)),
                   'source': int(m.group(5)), 'text': m.group(6)}
            res['reads' if m.group(1) == 'READ' else 'wrong'].append(rec)
            continue
        parts = line.split()
        if len(parts) >= 8 and parts[0].endswith('.seclip'):
            res.update(proc=int(parts[1]), drop=int(parts[2]), ms_med=float(parts[3]), ms_p95=float(parts[4]),
                       ms_max=float(parts[5]))
    good = [r for r in res['reads'] if not exp or r['text'] in exp]
    res['others'] = [r for r in res['reads'] if exp and r['text'] not in exp]
    res['read'] = bool(good)
    res['f2fr'] = good[0]['frame'] if good else -1
    return res


def run_still(bench_bin, clip, hdr, truth, k, engines, tmp):
    n = hdr['_frames']
    w, h = hdr['width'], hdr['height']
    idx = sorted({int(round((i + 0.5) * n / k)) for i in range(k)} if k < n else range(n))
    idx = [i for i in idx if i < n]
    d = os.path.join(tmp, stem(clip))
    os.makedirs(d, exist_ok=True)
    exp = truth.get('expected', [])
    items = []
    with open(clip, 'rb') as f:
        for i in idx:
            f.seek(hdr['_offset'] + i * w * h)
            name = 'f%03d.pgm' % i
            write_pgm(os.path.join(d, name), w, h, f.read(w * h))
            it = {'file': name, 'symbology': exp[0]['symbology'] if exp else None}
            if exp:
                it['text'] = exp[0]['text']
            items.append(it)
    with open(os.path.join(d, 'manifest.json'), 'w') as f:
        json.dump({'bucket': stem(clip), 'items': items}, f)
    allowed = {e['text'] for e in exp + truth.get('others', [])}
    out = {}
    for eng in engines:
        rep = os.path.join(tmp, '%s-%s.json' % (stem(clip), eng))
        subprocess.run([bench_bin, '--suite', d, '--engine', eng, '--threads', '1', '--repeat', '1', '--out', rep,
                        '--quiet'], capture_output=True, text=True)
        with open(rep) as f:
            r = json.load(f)
        ok, false, other, ms, texts = 0, 0, 0, [], []
        for im in r['images']:
            ms.append(im[2])
            ok += im[1]
            wrong = im[4] if len(im) > 4 else ''
            got = [x.strip() for x in wrong.split(' | ') if x.strip()]
            if not exp and got:
                ok += 1
            for t in got:
                txt = t.split(':', 1)[1] if ':' in t else t
                if not exp:
                    texts.append(t)
                elif txt in allowed:
                    other += 1
                else:
                    false += 1
                    texts.append(t)
        ms.sort()
        out[eng] = {'n': len(idx), 'read': ok, 'other': other, 'false': false,
                    'ms_med': ms[len(ms) // 2] if ms else 0, 'texts': sorted(set(texts))[:4]}
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--build', default=os.path.join(ROOT, 'build/T-native'))
    ap.add_argument('--clips', default=os.path.join(ROOT, 'bench/web/clips/real'))
    ap.add_argument('--truth', default=os.path.join(ROOT, 'bench/web/clips/real/truth.json'))
    ap.add_argument('--still', type=int, default=5, help='frames sampled per clip for still mode (0 = skip)')
    ap.add_argument('--engines', default='ours,zxing-vanilla')
    ap.add_argument('--budget', type=float, default=30)
    ap.add_argument('--tier', type=int, default=2)
    ap.add_argument('--only', default='')
    ap.add_argument('--out', default='')
    a = ap.parse_args()
    replay = os.path.join(a.build, 'core/sched/clip_replay')
    bench_bin = os.path.join(a.build, 'bench/cli/se-bench')
    with open(a.truth) as f:
        truth = json.load(f)['clips']
    clips = sorted(os.path.join(a.clips, c) for c in os.listdir(a.clips) if c.endswith('.seclip') and a.only in c)
    engines = [e for e in a.engines.split(',') if e]
    tmp = tempfile.mkdtemp(prefix='real-bench-')
    report = {'build': a.build, 'budget': a.budget, 'tier': a.tier, 'clips': {}}
    hdr_line = '%-34s %-9s %4s %5s %5s %6s %6s' % ('clip', 'w x h', 'live', 'f2fr', 'wrong', 'ms_med', 'ms_p95')
    for e in engines:
        hdr_line += ' | %-14s' % ('still ' + e[:7])
    print(hdr_line)
    try:
        for clip in clips:
            hdr = read_header(clip)
            t = truth.get(stem(clip), {})
            live = run_live(replay, clip, t, a.budget, a.tier)
            still = run_still(bench_bin, clip, hdr, t, a.still, engines, tmp) if a.still > 0 else {}
            report['clips'][stem(clip)] = {'live': live, 'still': still, 'frames': hdr['_frames'],
                                           'size': [hdr['width'], hdr['height']], 'has_truth': bool(t.get('expected'))}
            mark = ('yes' if live['read'] else 'NO') + ('' if t.get('expected') else '?')
            line = '%-34s %-9s %4s %5d %5d %6.1f %6.1f' % (stem(clip)[:34], '%dx%d' % (hdr['width'], hdr['height']), mark,
                                                       live['f2fr'], len(live['wrong']), live.get('ms_med', 0),
                                                       live.get('ms_p95', 0))
            for e in engines:
                s = still.get(e)
                line += ' | %-14s' % ('%d/%d f%d %4.0fms' % (s['read'], s['n'], s['false'], s['ms_med']) if s else '-')
            print(line, flush=True)
            for r in live['wrong']:
                print('    live WRONG f%d: %s' % (r['frame'], r['text']))
            if not t.get('expected') and live['reads']:
                print('    live read (no truth): %s' % live['reads'][0]['text'])
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
    n = len(report['clips'])
    nr = sum(1 for c in report['clips'].values() if c['live']['read'])
    nw = sum(len(c['live']['wrong']) for c in report['clips'].values())
    print('live: %d/%d clips read, %d wrong reads' % (nr, n, nw))
    if a.out:
        os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
        with open(a.out, 'w') as f:
            json.dump(report, f, indent=1)


if __name__ == '__main__':
    sys.exit(main())
