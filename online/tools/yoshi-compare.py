# Compares trace=5 snapshots (ysnap/psnap) of two clients' latest logs: Yoshis and players as each game shows them.
#   python tools/yoshi-compare.py [c1 c2] [-v]
import sys, glob, os, re
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
args = [a for a in sys.argv[1:] if not a.startswith('-')]
verbose = '-v' in sys.argv
names = args[:2] if len(args) >= 2 else ['c1', 'c2']
def latest(c):
    ds = sorted(glob.glob(os.path.join(root, 'testrun', c, 'UserData', 'NewerWiiSaveData', 'Logs', '*')), key=os.path.getmtime)
    return os.path.join(ds[-1], 'console.log')
def load(c):
    snaps = {}  # t -> {'Y':{key:(x,y,d,a,r,m)}, 'P':{slot:(x,y,d,a,v)}}
    for line in open(latest(c), encoding='latin1'):
        m = re.search(r'online: ysnap (\d+) (\w+) (\S+) (\S+) d(\d+) a(-?\d+) r(\d+) m(\d+)', line)
        if m:
            t = int(m.group(1)); snaps.setdefault(t, {'Y': {}, 'P': {}})['Y'][m.group(2)] = (float(m.group(3)), float(m.group(4)), int(m.group(5)), int(m.group(6)), int(m.group(7)), int(m.group(8)))
            continue
        m = re.search(r'online: psnap (\d+) P(\d+) (\S+) (\S+) d(\d+) a(-?\d+) v(\d+)', line)
        if m:
            t = int(m.group(1)); snaps.setdefault(t, {'Y': {}, 'P': {}})['P'][int(m.group(2))] = (float(m.group(3)), float(m.group(4)), int(m.group(5)), int(m.group(6)), int(m.group(7)))
    return snaps
A, B = load(names[0]), load(names[1])
tb = sorted(B)
issues = {}
def note(kind, t, msg):
    issues.setdefault(kind, []).append((t, msg))
import bisect
t0 = min(A) if A else 0
for t in sorted(A):
    i = bisect.bisect_left(tb, t)
    cands = [tb[j] for j in (i - 1, i) if 0 <= j < len(tb)]
    if not cands: continue
    u = min(cands, key=lambda v: abs(v - t))
    if abs(u - t) > 300: continue
    a, b = A[t], B[u]
    ts = '%6.1fs' % ((t - t0) / 1000)
    for k in sorted(set(a['Y']) | set(b['Y'])):
        if k not in a['Y'] or k not in b['Y']:
            note('yoshi missing in one game', ts, '%s only in %s' % (k, names[0] if k in a['Y'] else names[1])); continue
        ya, yb = a['Y'][k], b['Y'][k]
        dx, dy = abs(ya[0] - yb[0]), abs(ya[1] - yb[1])
        if dx > 32 or dy > 32: note('yoshi position', ts, '%s %s %.0f,%.0f vs %s %.0f,%.0f' % (k, names[0], ya[0], ya[1], names[1], yb[0], yb[1]))
        if ya[4] != yb[4]: note('yoshi rider', ts, '%s rider %s:%d %s:%d' % (k, names[0], ya[4], names[1], yb[4]))
        if ya[2] != yb[2] and dx < 32: note('yoshi facing', ts, '%s d%d vs d%d' % (k, ya[2], yb[2]))
        if ya[3] != yb[3]: note('yoshi animation', ts, '%s a%d vs a%d' % (k, ya[3], yb[3]))
        if ya[5] != yb[5]: note('yoshi mouth', ts, '%s m%d vs m%d' % (k, ya[5], yb[5]))
    for s in sorted(set(a['P']) & set(b['P'])):
        pa, pb = a['P'][s], b['P'][s]
        if pa[4] == 0 or pb[4] == 0: continue
        if abs(pa[0] - pb[0]) > 32 or abs(pa[1] - pb[1]) > 32: note('player position', ts, 'P%d %.0f,%.0f vs %.0f,%.0f' % (s, pa[0], pa[1], pb[0], pb[1]))
        if pa[3] != pb[3]: note('player animation', ts, 'P%d a%d vs a%d' % (s, pa[3], pb[3]))
print('compared %d snapshots (%s vs %s)' % (len(A), names[0], names[1]))
for kind, rows in issues.items():
    print('%-26s %4d  e.g. %s' % (kind, len(rows), '; '.join('%s %s' % r for r in rows[:3])))
    if verbose:
        for r in rows: print('    %s %s' % r)
if not issues: print('no differences')
