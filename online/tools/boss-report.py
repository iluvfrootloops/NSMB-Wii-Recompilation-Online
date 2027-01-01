"""Compares every object of both games in each boss room of a boss-test run: boss-report.py <out folder>"""
import re, sys, os, glob, collections, bisect
for a in sorted(glob.glob(os.path.join(sys.argv[1], '*_c1.log'))):
    S = []; notes = collections.Counter()
    for c in '12':
        d = {}
        path = a[:-5] + c + '.log'
        path = a.replace('_c1.log', f'_c{c}.log')
        if not os.path.exists(path): break
        for l in open(path, errors='replace'):
            m = re.search(r' snap (\d+) (\S+) p(\d+) k\d+ (\S+) (\S+) s(\S+)', l)
            if m: d.setdefault((m[2], m[3]), []).append((int(m[1]), float(m[4]), float(m[5]), m[6]))
            elif re.search(r'beaten|run on|safe|takes (a|its)|invincib|protected|dies|EXCEPTION|crash|desync', l, re.I):
                notes[f'c{c} ' + re.sub(r'\d{4,}', '#', l.strip()[18:110])] += 1
        S.append(d)
    if len(S) < 2: continue
    both = set(S[0]) & set(S[1])
    print('==', os.path.basename(a)[:-7], 'both:', len(both), 'only 1:', len(set(S[0]) - both), 'only 2:', len(set(S[1]) - both))
    for k in sorted(both, key=lambda k: -len(S[0][k])):
        T = [x[0] for x in S[1][k]]; off = []; other = 0; n = 0
        for t, x, y, s in S[0][k]:
            i = bisect.bisect(T, t); c = [S[1][k][j] for j in (i - 1, i) if 0 <= j < len(T) and abs(T[j] - t) < 200]
            if not c: continue
            q = min(c, key=lambda q: abs(q[0] - t)); n += 1; off.append(abs(q[1] - x) + abs(q[2] - y)); other += q[3] != s
        if n < 4: continue
        off.sort(); med = off[n // 2]; p90 = off[n * 9 // 10]
        if med > 20 or other / n > .3 or len(S[0][k]) > 60 and p90 > 60: print(f'   {k[0]} p{k[1]} n{n} med {med:.0f} p90 {p90:.0f} other state {100 * other // n}%')
    for t, n in notes.most_common(10): print('     ', n, t)
