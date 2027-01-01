# Test levels made from 1-4 with every sprite type the game's own levels use, ten to a level, each in a box of its
# own on flat ground, with the settings most of the real ones have. Written as an overlay folder (never into the game's
# files): python entity-arena.py <stage folder> <overlay folder> [type ...]  (types given: one level each)
import struct, sys, glob, os, collections, json
stage, out = sys.argv[1], sys.argv[2]; only = [int(a) for a in sys.argv[3:] if '=' not in a]; per = int(next((a[4:] for a in sys.argv if a.startswith('per=')), 1))
PER, W, X0, GROUND = 10, 22, 40, 44   # boxes a level, tiles a box, first box's middle, ground's row
def nodes(d):
    root = struct.unpack_from('>I', d, 4)[0]; n = struct.unpack_from('>I', d, root + 8)[0]; st = root + n * 12; r = []
    for i in range(n):
        a, o, s = struct.unpack_from('>III', d, root + 12 * i); no = a & 0xffffff
        r.append([a >> 24, d[st + no:d.index(b'\0', st + no)].decode('latin1'), o, s])
    return r
def files(d): return {n[1]: d[n[2]:n[2] + n[3]] for n in nodes(d) if n[0] == 0}
def pack(tree):   # [(isdir, name, data or (parent, end))]
    names = b''; rows = []; data = b''; base = 0x20 + 12 * len(tree)
    offs = []
    for _, n, _ in tree: offs.append(len(names)); names += n.encode() + b'\0'
    start = (base + len(names) + 31) & ~31
    for (isdir, n, v), no in zip(tree, offs):
        if isdir: rows.append(struct.pack('>III', 1 << 24 | no, v[0], v[1])); continue
        while len(data) % 32: data += b'\0'
        rows.append(struct.pack('>III', no, start + len(data), len(v))); data += v
    head = struct.pack('>IIII', 0x55AA382D, 0x20, 12 * len(tree) + len(names), start) + b'\0' * 16
    return (head + b''.join(rows) + names).ljust(start, b'\0') + data
def lz(d):   # stored, as LZ77 type 0x11 without any matches
    o = bytearray(b'\x11' + len(d).to_bytes(3, 'little'))
    for i in range(0, len(d), 8): o += b'\0' + d[i:i + 8]
    return bytes(o)
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__))); import re, levelinfo
real = levelinfo.levels(stage + '/../NewerRes/LevelInfo.bin')
def unlz(d):   # LZ77 type 0x11: Newer's own levels (.arc.LZ; the plain .arc files are the original game's)
    n = int.from_bytes(d[1:4], 'little'); i = 4; o = bytearray()
    if n == 0: n = int.from_bytes(d[4:8], 'little'); i = 8
    while len(o) < n:
        fl = d[i]; i += 1
        for b in range(8):
            if len(o) >= n: break
            if not fl & (0x80 >> b): o.append(d[i]); i += 1; continue
            k = d[i] >> 4
            if k == 0: c = ((d[i] & 15) << 4 | d[i + 1] >> 4) + 0x11; i += 1
            elif k == 1: c = ((d[i] & 15) << 12 | d[i + 1] << 4 | d[i + 2] >> 4) + 0x111; i += 2
            else: c = k + 1
            back = ((d[i] & 15) << 8 | d[i + 1]) + 1; i += 2
            for _ in range(c): o.append(o[-back])
    return bytes(o)
use = collections.defaultdict(collections.Counter); where = collections.defaultdict(set)
for f in sorted(glob.glob(stage + '/*.arc.LZ')):
    q = re.match(r'(\d\d)-(\d\d)', os.path.basename(f))
    if not q or (int(q[1]), int(q[2])) not in real: continue   # (files left from the original game, in no menu nor map)
    d = unlz(open(f, 'rb').read())
    if d[:4] != b'\x55\xAA\x38\x2D': continue
    for nm, c in files(d).items():
        if not nm.startswith('course') or 'bgdat' in nm: continue
        o, s = struct.unpack_from('>II', c, 56)
        for j in range(o, o + s - 15, 16):
            t = struct.unpack_from('>H', c, j)[0]
            if t == 0xffff: break
            use[t][c[j + 6:j + 16]] += 1; where[t].add(os.path.basename(f)[:5])
src = open(stage + '/01-04.arc', 'rb').read(); base = files(src)['course1.bin']; tree = nodes(src)
blk = [base[o:o + s] for o, s in (struct.unpack_from('>II', base, 8 * i) for i in range(14))]
types = only or sorted(use); batches = [only[i:i + per] for i in range(0, len(only), per)] if only else [types[i:i + PER] for i in range(0, len(types), PER)]
slots = [(w, l) for w, n in enumerate((6, 6, 5, 5, 5, 6, 6, 7), 1) for l in range(1, n + 1)]
os.makedirs(out + '/Stage', exist_ok=True); index = []
for (w, l), batch in zip(slots, batches):
    b = list(blk); width = (X0 + W * PER + 20)
    b[6] = struct.pack('>HH', 24 * 16, (GROUND - 2) * 16) + blk[6][4:20]
    sp = b''.join(struct.pack('>HHH', t, (X0 + W * i) * 16, (GROUND - 4) * 16) + (lambda r: r[:6] + b'\0' + r[7:])(use[t].most_common(1)[0][0]) for i, t in enumerate(batch))
    b[7] = sp + b'\xff\xff\xff\xff'
    b[8] = b''.join(struct.pack('>HH', t, 0) for t in sorted(set(batch)))
    b[9] = struct.pack('>HHHH', 16 * 16, 26 * 16, (width - 16) * 16, 22 * 16) + blk[9][8:14] + b'\0\0' + blk[9][16:24]   # (a camera that scrolls)
    head = b''; body = b''
    for x in b: head += struct.pack('>II', 112 + len(body), len(x)); body += x.ljust((len(x) + 3) & ~3, b'\0')
    objs = [(0x1000, 16, GROUND, width - 16, 1), (0x1001, 16, GROUND + 1, width - 16, 6)]
    objs += [(0x1001, X0 - W // 2 + W * i, GROUND - 3, 1, 3) for i in range(PER + 1)]
    bg = b''.join(struct.pack('>5H', *o) for o in objs) + b'\xff\xff'
    t2 = []
    for kind, n, o, s in tree:
        t2.append((kind == 1, n, (o, s)) if kind else (False, n, {'course1.bin': head + body, 'course1_bgdatL1.bin': bg}.get(n) or src[o:o + s]))
    d = pack(t2)
    open(f'{out}/Stage/{w:02d}-{l:02d}.arc', 'wb').write(d); open(f'{out}/Stage/{w:02d}-{l:02d}.arc.LZ', 'wb').write(lz(d))
    index.append({'course': [w, l], 'types': batch})
json.dump({'levels': index, 'where': {t: sorted(where[t]) for t in types}}, open(out + '/index.json', 'w'))
print(len(types), 'types in', len(index), 'levels')
