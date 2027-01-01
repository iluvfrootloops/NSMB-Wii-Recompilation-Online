import struct,json,re,glob,collections,sys
S=__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')+'/'
d=open(S+'mem1.bin','rb').read()
W=lambda a:struct.unpack_from('>I',d,a-0x80000000)[0] if 0x80000000<=a<0x817FFFF0 else 0
Z=lambda p:d[p-0x80000000:p-0x80000000+60].split(b'\0')[0].decode('latin1') if 0x80000000<=p<0x81800000 else ''
prof=lambda s:struct.unpack_from('>H',d,0x30a040+40*s)[0]
name=lambda p:Z(W(0x80320840+4*p))
if __name__=='__main__':
    t=json.load(open(S+'w8.json.types'))
    for k in sorted(t,key=int): print(k,prof(int(k)),name(prof(int(k))),' '.join('%s:%d'%tuple(x) for x in t[k])[:90])
