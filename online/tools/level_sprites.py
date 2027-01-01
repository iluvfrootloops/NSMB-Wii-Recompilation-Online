# Lists a course's sprites (type, x, y in course units) from its U8 .arc: python level_sprites.py 01-01.arc [type...]
import struct, sys
d = open(sys.argv[1], 'rb').read()
want = {int(t) for t in sys.argv[2:]}
assert d[:4] == b'\x55\xAA\x38\x2D', 'not U8'
root, hsize, doff = struct.unpack('>III', d[4:16])
n = struct.unpack('>I', d[root + 8:root + 12])[0]
strs = root + n * 12
for i in range(n):
    t, nameoff, off, size = struct.unpack('>BxHII', d[root + i * 12:root + i * 12 + 12]) if False else (d[root+i*12], struct.unpack('>I', b'\0' + d[root+i*12+1:root+i*12+4])[0], *struct.unpack('>II', d[root+i*12+4:root+i*12+12]))
    name = d[strs + nameoff:d.index(b'\0', strs + nameoff)].decode()
    if t != 0 or not name.startswith('course') or not name.endswith('.bin') or '_bgdat' in name: continue
    f = d[off:off + size]
    boff, bsize = struct.unpack('>II', f[7 * 8:7 * 8 + 8])
    for j in range(0, bsize - 2, 16):
        typ, x, y = struct.unpack('>HHH', f[boff + j:boff + j + 6])
        if typ == 0xFFFF: break
        if not want or typ in want: print(name, typ, x, y)
