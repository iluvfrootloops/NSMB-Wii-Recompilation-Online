# Where in the game's real levels (LevelInfo, .arc.LZ) given sprite types are: real-visits.py <game Stage> <out.json> <type...>
import sys, os, re, json, struct, collections
here = os.path.dirname(os.path.abspath(__file__)); sys.path.insert(0, here); from levelinfo import levels
stage, out, need = sys.argv[1], sys.argv[2], [int(a) for a in sys.argv[3:]]
src = open(here + '/entity-arena.py').read().split('use = collections.defaultdict')[0]
exec(re.sub(r'stage, out = .*', '', src, 1).split('def nodes')[0].split('import')[0]); exec('def nodes' + src.split('def nodes', 1)[1].split('def pack')[0]); exec('def unlz' + src.split('def unlz', 1)[1])
at = collections.defaultdict(lambda: collections.defaultdict(list)); ents = {}
for k, shown in sorted(levels(stage + '/../NewerRes/LevelInfo.bin').items()):
    if shown[:2] == (0, 0) or 36 <= shown[1] <= 42 or shown[1] == 29: continue   # Newer's screens between levels; houses and switch palaces (played alone)
    f = stage + '/%02d-%02d.arc.LZ' % k
    if not os.path.exists(f): continue
    for nm, c in files(unlz(open(f, 'rb').read())).items():
        if not nm.startswith('course') or 'bgdat' in nm: continue
        a = int(nm[6]); o, z = struct.unpack_from('>II', c, 56)
        for j in range(o, o + z - 15, 16):
            t, x, y = struct.unpack_from('>HHH', c, j)
            if t in need and len(at[(*k, a)][t]) < 1: at[(*k, a)][t].append((x + 8, -y - 16))
        eo, es = struct.unpack_from('>II', c, 48)
        e = [(c[i + 8], struct.unpack_from('>H', c, i)[0]) for i in range(eo, eo + es - 19, 20)]; ents[(*k, a)] = e
left = set(need); v = []
while left:
    ok = [q for q in at if ents[q] and set(at[q]) & left]
    if not ok: break
    q = max(sorted(ok), key=lambda q: len(set(at[q]) & left)); ts = sorted(set(at[q]) & left, key=lambda t: at[q][t][0][0]); left -= set(ts)
    e = min(ents[q], key=lambda e: abs(e[1] - at[q][ts[0]][0][0]))[0]
    v.append({'name': '%02d-%02d_%d' % q, 'course': [q[0], q[1]], 'area': q[2], 'entrance': e, 'types': ts, 'spots': '/'.join('%d,%d' % at[q][t][0] for t in ts)})
json.dump(v, open(out, 'w')); print(len(v), 'visits', [(x['name'], x['types']) for x in v], 'nowhere:', sorted(left))
