import sys,struct,glob
D=__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')+'/'; sys.path.insert(0,D)
import re
exec(open(D+'lv.py').read().split('d=un(')[0])
d=un(open('../game-newer/files/Stage/08-24.arc.LZ','rb').read()); root=struct.unpack_from('>I',d,4)[0]; n=struct.unpack_from('>I',d,root+8)[0]; names=root+12*n
for i in range(n):
    t,o,s=struct.unpack_from('>III',d,root+12*i); nm=d[names+(t&0xffffff):].split(b'\0')[0].decode()
    if nm not in('course3.bin','course4.bin','course2.bin') : continue
    c=d[o:o+s]; so,ss=struct.unpack_from('>II',c,48)
    print(nm); [print('  entrance x%d y%d id%d destarea%d dest%d type%d zone%d'%(*struct.unpack_from('>HH',c,j),c[j+8],c[j+9],c[j+10],c[j+11],c[j+13])) for j in range(so,so+ss-19,20)]
    so,ss=struct.unpack_from('>II',c,56); print('  cars',[(struct.unpack_from('>HHH',c,j),c[j+6:j+14].hex()) for j in range(so,so+ss-15,16) if struct.unpack_from('>H',c,j)[0]==13])
