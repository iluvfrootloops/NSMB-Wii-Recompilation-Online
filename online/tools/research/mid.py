import re
D=__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')+'/'
exec(open(D+'dups.py').read().split("tot=collections")[0])
import collections
for f in sorted(glob.glob(R+'Stage/*.arc.LZ')):
    w,l=map(int,os.path.basename(f)[:5].split('-'))
    if (w,l) not in lv: continue
    d=un(open(f,'rb').read()); root=struct.unpack_from('>I',d,4)[0]; n=struct.unpack_from('>I',d,root+8)[0]; names=root+12*n
    mids=[];auto=[]
    for i in range(n):
        t,o,s=struct.unpack_from('>III',d,root+12*i); nm=d[names+(t&0xffffff):].split(b'\0')[0].decode()
        if t>>24 or not re.fullmatch(r'course\d\.bin',nm): continue
        c=d[o:o+s]; so,ss=struct.unpack_from('>II',c,56)
        for j in range(so,so+ss-15,16):
            k=struct.unpack_from('>HHH',c,j)
            if k[0]==188: mids.append((nm[6],k[1],k[2],c[j+6:j+14].hex()))
            if k[0] in(30,): auto.append((nm[6],k[1],k[2],c[j+6:j+14].hex()))
    if mids and auto: print('%d-%d'%(w,l),'midway',mids,'scroll',auto[:3])
