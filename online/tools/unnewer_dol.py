# Try to recover the clean SMNE01 rev1 main.dol from Newer's patched one.
import hashlib, struct, sys
src, dst = sys.argv[1], sys.argv[2]
d = bytearray(open(src,'rb').read())
offs = struct.unpack(">18I", d[0:0x48]); addrs = struct.unpack(">18I", d[0x48:0x90]); sizes = struct.unpack(">18I", d[0x90:0xD8])
secs=[(i,offs[i],addrs[i],sizes[i]) for i in range(18) if sizes[i]]
for s in secs: print("sec %2d off %08X addr %08X size %08X end %08X"%(s[0],s[1],s[2],s[3],s[2]+s[3]))
print("bss", hex(struct.unpack(">I",d[0xD8:0xDC])[0]), hex(struct.unpack(">I",d[0xDC:0xE0])[0]), "entry", hex(struct.unpack(">I",d[0xE0:0xE4])[0]))
def loc(a):
    for i,o,ad,sz in secs:
        if ad<=a<ad+sz: return o+a-ad
off=loc(0x80328130); print("phase slot", hex(struct.unpack(">I",d[off:off+4])[0]))
lo=loc(0x803482C0)
# find extent of nonzero loader bytes
e=lo
while True:
    if d[e:e+64]==bytes(64): break
    e+=4
print("loader bytes %X..%X (%d)"%(0x803482C0, 0x803482C0+e-lo, e-lo))
print("before loader:", d[lo-32:lo].hex())
struct.pack_into(">I", d, off, 0x8015BB20)
d[lo:e]=bytes(e-lo)
h=hashlib.sha256(d).hexdigest(); print(h, len(d))
open(dst,'wb').write(d)
