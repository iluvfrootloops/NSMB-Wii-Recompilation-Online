# What differed between the two games of each visit: real-report.py <run folder>...   (every object both had, at the same moments)
import sys, os, re, glob, bisect, collections, statistics as st
pat = re.compile(r' snap (\d+) ([0-9A-F]+) p(\d+) k(\d+) (-?[\d.]+) (-?[\d.]+) s([0-9A-Fa-f]+) o(-?\d+)')
def load(f):
    d = collections.defaultdict(list)
    for l in open(f, encoding='utf-8', errors='replace'):
        m = pat.search(l)
        if m: d[m[2]].append((int(m[1]), float(m[5]), float(m[6]), m[7], int(m[8]), int(m[3])))
    return d
tot = 0; ok = set()
for run in sys.argv[1:]:
    for v in sorted(glob.glob(run + '/*/')):
        a, b = v + '00_c1.log', v + '00_c2.log'
        if not (os.path.exists(a) and os.path.exists(b)): continue
        A, B = load(a), load(b); rows = []
        for k in A.keys() & B.keys():
            tb = [r[0] for r in B[k]]; ds = []; ss = n = far = 0
            for r in A[k]:
                i = bisect.bisect_left(tb, r[0]); c = [B[k][j] for j in (i - 1, i) if 0 <= j < len(tb)]
                if not c: continue
                q = min(c, key=lambda q: abs(q[0] - r[0]))
                if abs(q[0] - r[0]) > 260: continue
                n += 1; e = max(abs(q[1] - r[1]), abs(q[2] - r[2])); ds.append(e); ss += q[3] != r[3]
            if n < 6: continue
            tot += 1; p = A[k][0][5]; med = st.median(ds); p90 = sorted(ds)[int(.9 * (n - 1))]
            t = (int(k, 16) >> 32) & 0xFFFF
            if med > 20 or p90 > 64 or ss > n * .4: rows.append((med + p90 / 4 + 40 * ss / n, t, p, k, n, med, p90, max(ds), 100 * ss // n))
            else: ok.add(t)
        print('==', os.path.basename(v[:-1]), 'both:', len(A.keys() & B.keys()), 'only 1:', len(A.keys() - B.keys()), 'only 2:', len(B.keys() - A.keys()))
        for r in sorted(rows, reverse=True)[:12]: print('   sprite %d p%d %s n%d apart med %.0f p90 %.0f max %.0f, other state %d%%' % r[1:])
print('objects compared', tot, '| types in step somewhere:', *sorted(ok))
