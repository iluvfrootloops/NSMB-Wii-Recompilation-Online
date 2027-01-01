# What tools/entity-test.ps1's two games made of each sprite type:
#   python entity-report.py <overlay>/index.json <run folder> [...]
# For every type: was it there in both games, how far apart was it (at the same moment), did its state differ for long,
# how often did it change hands or get put into another state, was it gone in only one of them.
import re, sys, json, bisect, collections, glob, os
idx = json.load(open(sys.argv[1])); levels = {tuple(l['course']): l['types'] for l in idx['levels']}
snap = re.compile(r'snap (\d+) ([0-9A-F]{12}) p(\d+) k(\d+) (-?[\d.]+) (-?[\d.]+) s([0-9A-F]+) o(\d+)')
def load(path):
    lv = {}; cur = None
    for line in open(path, encoding='utf-8', errors='replace'):
        m = re.search(r'arena: level (\d+)-(\d+) in \(t=(\d+)\)', line)
        if m: cur = (int(m[1]), int(m[2])); lv[cur] = {'s': collections.defaultdict(list), 'ev': [], 'end': None}; continue
        if cur is None: continue
        m = re.search(r'arena: level \d+-\d+ done \(t=(\d+)\)', line)
        if m: lv[cur]['end'] = int(m[1]); continue
        m = snap.search(line)
        if m:
            if lv[cur]['end'] is None: lv[cur]['s'][m[2]].append((int(m[1]), int(m[3]), float(m[5]), float(m[6]), m[7], int(m[8])))
        elif 'online:' in line and lv[cur]['end'] is None: lv[cur]['ev'].append(line.split('online:', 1)[1].strip())
    return lv
rows = []
for run in sys.argv[2:]:
    for f in sorted(glob.glob(run + '/*_c1.log')):
        a, b = load(f), load(f.replace('_c1', '_c2'))
        for c in a:
            if c not in b or c not in levels: continue
            A, B = a[c], b[c]; ends = [max(v[-1][0] for v in s['s'].values()) for s in (A, B) if s['s']]
            if len(ends) < 2: continue
            lo = max(min(x[0][0] for x in s['s'].values()) for s in (A, B)); hi = min(ends)   # the time both games were in it
            for s in (A, B):
                for k in list(s['s']):
                    s['s'][k] = [x for x in s['s'][k] if lo - 200 <= x[0] <= hi + 200]
                    if not s['s'][k]: del s['s'][k]
            for t in levels[c]:
                ka = [k for k in A['s'] if int(k[:4], 16) == t]; kb = [k for k in B['s'] if int(k[:4], 16) == t]
                if not ka and not kb: rows.append((0, t, c, 'no object of its own', {})); continue
                key = (ka or kb)[0]; pa, pb = A['s'].get(key, []), B['s'].get(key, [])
                if not pa or not pb: rows.append((900, t, c, 'only in game %d (profile %d)' % (1 if pa else 2, (pa or pb)[0][1]), {})); continue
                tb = [r[0] for r in pb]; ds = []; sd = run_ = worstrun = 0
                for r in pa:
                    j = bisect.bisect_left(tb, r[0]); q = [x for x in (j - 1, j) if 0 <= x < len(tb) and abs(tb[x] - r[0]) <= 160]
                    if not q: run_ = 0; continue
                    o = pb[min(q, key=lambda x: abs(tb[x] - r[0]))]; d = abs(o[2] - r[2]) + abs(o[3] - r[3]); ds.append(d)
                    if o[4] != r[4]: sd += 1
                    run_ = run_ + 1 if d > 24 else 0; worstrun = max(worstrun, run_)
                gone = (pa[-1][0] - pb[-1][0]) / 1000; ds.sort()
                ev = [e for e in A['ev'] + B['ev'] if key in e]
                hands = sum('ours now' in e for e in ev); put = sum(' as in player' in e for e in ev)
                med, p90 = (ds[len(ds) // 2], ds[int(len(ds) * .9)]) if ds else (0, 0)
                note = 'p%d n%d apart med %.0f p90 %.0f max %.0f, far for %.1fs, other state %d%%, gone %.1fs apart, hands %d, put %d' % (pa[0][1], len(ds), med, p90, ds[-1] if ds else 0, worstrun / 4, 100 * sd / max(1, len(ds)), gone, hands, put)
                score = worstrun * 2 + med + (abs(gone) > 2) * 60 + max(0, hands - 2) * (5 if max(z[2] for z in pa) - min(z[2] for z in pa) > 8 else 0.5) + put * 3 + (sd / max(1, len(ds)) > .3) * 30
                rows.append((score, t, c, note, {}))
rows.sort(reverse=True)
print(len({r[1] for r in rows}), 'types tested,', len({r[1] for r in rows if r[3].startswith('no object')}), 'without an object of their own')
for s, t, c, n, _ in rows:
    if s >= 15: print('%4d sprite %3d (%s, real: %s) %s' % (s, t, '%d-%d' % c, ' '.join(idx['where'][str(t)][:3]), n))
print('fine:', *sorted(r[1] for r in rows if 0 < r[0] < 15 or (r[0] == 0 and not r[3].startswith('no'))))
print('no object:', *sorted(r[1] for r in rows if r[3].startswith('no')))
