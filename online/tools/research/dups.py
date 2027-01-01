# sprites of one kind in one place, in the levels the game has: they share a key
import struct,glob,os,re,sys,collections
D=__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')+'/'; sys.path.insert(0,D); import w8names as W
exec(open(D+'lv.py').read().split('d=un(')[0])
R=__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')+'/../../../game-newer/files/'
b=open(R+'NewerRes/LevelInfo.bin','rb').read(); lv=set()
for i in range(struct.unpack_from('>I',b,4)[0]):
    o=struct.unpack_from('>I',b,8+4*i)[0]
    for k in range(struct.unpack_from('>I',b,o)[0]): lv.add((b[o+4+12*k]+1,b[o+5+12*k]+1))
tot=collections.Counter(); odd=0
for f in sorted(glob.glob(R+'Stage/*.arc.LZ')):
    w,l=map(int,os.path.basename(f)[:5].split('-'))
    if (w,l) not in lv: continue
    d=un(open(f,'rb').read()); root=struct.unpack_from('>I',d,4)[0]; n=struct.unpack_from('>I',d,root+8)[0]; names=root+12*n
    for i in range(n):
        t,o,s=struct.unpack_from('>III',d,root+12*i); nm=d[names+(t&0xffffff):].split(b'\0')[0].decode()
        if t>>24 or not re.fullmatch(r'course\d\.bin',nm): continue
        c=d[o:o+s]; so,ss=struct.unpack_from('>II',c,56); q=collections.defaultdict(list)
        for j in range(so,so+ss-15,16):
            k=struct.unpack_from('>HHH',c,j); q[k].append(c[j+6:j+14].hex()); odd+=((k[1]|k[2])&7)!=0
        for k,v in q.items():
            if len(v)>1: tot[W.name(W.prof(k[0])) if k[0]<483 else k[0]]+=1; print('%d-%d %s'%(w,l,nm[:7]),k,W.name(W.prof(k[0])) if k[0]<483 else '',v)
print(tot); print('not in eights:',odd)
