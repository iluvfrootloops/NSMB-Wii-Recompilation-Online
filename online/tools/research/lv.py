import sys,struct
def un(s):
    if s[:4]==b'\x55\xaa\x38\x2d': return s
    assert s[0]==0x11,hex(s[0]); n=s[1]|s[2]<<8|s[3]<<16; p=4
    if n==0: n=struct.unpack_from('<I',s,4)[0]; p=8
    o=bytearray()
    while len(o)<n:
        f=s[p]; p+=1
        for b in range(8):
            if len(o)>=n: break
            if f&(0x80>>b):
                t=s[p]>>4
                if t==0: l=((s[p]&15)<<4|s[p+1]>>4)+0x11; dd=(s[p+1]&15)<<8|s[p+2]; p+=3
                elif t==1: l=((s[p]&15)<<12|s[p+1]<<4|s[p+2]>>4)+0x111; dd=(s[p+2]&15)<<8|s[p+3]; p+=4
                else: l=t+1; dd=(s[p]&15)<<8|s[p+1]; p+=2
                for _ in range(l): o.append(o[-dd-1])
            else: o.append(s[p]); p+=1
    return bytes(o)
d=un(open(sys.argv[1],'rb').read()); root=struct.unpack_from('>I',d,4)[0]; n=struct.unpack_from('>I',d,root+8)[0]; names=root+12*n
for i in range(n):
    t,o,s=struct.unpack_from('>III',d,root+12*i); nm=d[names+(t&0xffffff):].split(b'\0')[0].decode()
    if t>>24 or not nm.startswith('course'): continue
    c=d[o:o+s]
    if 'bgdat' in nm:
        for k in range((len(c)-2)//10):
            q=struct.unpack_from('>HHHHH',c,10*k)
            for bx,by in ((1504,336),(2080,384),(2112,384),(2128,384),(3424,288),(3440,288),(3456,288),(3472,288),(1488,336),(1520,336)):
                if q[1]*16<=bx<(q[1]+q[3])*16 and q[2]*16<=by<(q[2]+q[4])*16: print(nm,(bx,by),'object %d of tileset %d, %dx%d'%(q[0]&4095,q[0]>>12,q[3],q[4]))
        continue
    print('==',nm)
    off,ln=struct.unpack_from('>II',c,6*8); print('entrances',[(struct.unpack_from('>HH',c,off+20*k),c[off+20*k+8:off+20*k+20].hex()) for k in range(ln//20)])
    off,ln=struct.unpack_from('>II',c,9*8); print('zones',[struct.unpack_from('>HHHH',c,off+24*k) for k in range(ln//24)])
    off,ln=struct.unpack_from('>II',c,7*8)
    print('sprites',' '.join('%d@%d,%d'%struct.unpack_from('>HHH',c,off+16*k)+(':'+c[off+16*k+6:off+16*k+12].hex() if struct.unpack_from('>H',c,off+16*k)[0] in (188,155,156,207,149,268,166,289,352,362,64,48,139,254) else '') for k in range(ln//16)))
