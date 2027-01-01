# Compares two games' "snap" lines (trace=4): for each course object, how far apart the two games have it
# at about the same wall-clock time. Prints the worst ones.
#   python tools/snapdiff.py c1/console.log c2/console.log
import re, sys, bisect, collections
pat = re.compile(r"snap (\d+) ([0-9A-F]+) p(\d+) k(\d+) (-?[\d.]+) (-?[\d.]+) s([0-9A-F]+) o(\d+)")
def load(path):
    d = collections.defaultdict(list)
    for line in open(path, encoding="utf-8", errors="replace"):
        m = pat.search(line)
        if m:
            t, key, prof, kind, x, y, st, own = m.groups()
            d[key].append((int(t), int(prof), int(kind), float(x), float(y), st, int(own)))
    return d
a, b = load(sys.argv[1]), load(sys.argv[2])
rows = []
for key in set(a) & set(b):
    tb = [r[0] for r in b[key]]
    worst = None
    n = 0
    for r in a[key]:
        i = bisect.bisect_left(tb, r[0])
        best = None
        for j in (i - 1, i):
            if 0 <= j < len(tb) and abs(tb[j] - r[0]) <= 120:
                if best is None or abs(tb[j] - r[0]) < abs(best[0] - r[0]): best = b[key][j]
        if best is None: continue
        n += 1
        dist = abs(best[3] - r[3]) + abs(best[4] - r[4])
        stdiff = best[5] != r[5]
        if worst is None or dist > worst[0]: worst = (dist, r, best, stdiff)
    if worst: rows.append((worst[0], key, worst, n))
rows.sort(reverse=True)
print("only in game 1:", len(set(a) - set(b)), " only in game 2:", len(set(b) - set(a)), " both:", len(rows))
for dist, key, w, n in rows[:25]:
    _, r, o, sd = w
    print(f"{key} p{r[1]:<4} k{r[2]} worst {dist:7.1f}px over {n:3} samples  g1 {r[3]:.0f},{r[4]:.0f} s{r[5]} o{r[6]}  g2 {o[3]:.0f},{o[4]:.0f} s{o[5]} o{o[6]}")
