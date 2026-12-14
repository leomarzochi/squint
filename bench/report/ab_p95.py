#!/usr/bin/env python3
"""A/B p95 per bucket over repeated runs: ab_p95.py A1.json A2.json ... -- B1.json B2.json ...
Prints min-over-runs and median-over-runs p95 per bucket for A and B, and flags |B/A-1| > 5%. Also read-rate diffs."""
import json, sys, statistics as st
i = sys.argv.index('--'); A = [json.load(open(p)) for p in sys.argv[1:i]]; B = [json.load(open(p)) for p in sys.argv[i+1:]]
print('%-18s %8s %8s %6s | %8s %8s %6s | %s' % ('bucket', 'A_min', 'B_min', 'd%', 'A_med', 'B_med', 'd%', 'read A/B'))
for b in A[0]['bucket_order'] + ['overall']:
    g = lambda r: (r['overall'] if b == 'overall' else r['buckets'][b])
    a = [g(r)['ms_p95'] for r in A]; c = [g(r)['ms_p95'] for r in B]
    d1 = c and min(c) / min(a) - 1; d2 = st.median(c) / st.median(a) - 1
    fl = ' <<' if abs(d1) > .05 and abs(d2) > .05 else ''
    print('%-18s %8.2f %8.2f %+5.1f%% | %8.2f %8.2f %+5.1f%% | %d/%d%s  runs A %s B %s' % (b, min(a), min(c), d1*100, st.median(a), st.median(c), d2*100,
          g(A[0])['read'], g(B[0])['read'], fl, ' '.join('%.1f' % x for x in a), ' '.join('%.1f' % x for x in c)))
