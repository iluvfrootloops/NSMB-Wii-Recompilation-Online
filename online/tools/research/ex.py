import sys; sys.path.insert(0,__import__('os').path.dirname(__import__('os').path.abspath(__file__)).replace('\\','/')); from w8names import *
B=0x8076a748
for p in map(int,sys.argv[1:]):
    e=W(B+4*p); c=W(e); hi={}; v=None
    for a in range(c,c+0x200,4):
        i=W(a)
        if i==0x4E800020: break
        op=i>>26; rt=(i>>21)&31; ra=(i>>16)&31; im=i&0xffff
        if op==15 and ra==0: hi[rt]=im<<16
        elif op==14 and ra in hi:
            x=(hi[ra]+(im-0x10000 if im&0x8000 else im))&0xffffffff
            if all(0x80004000<=W(x+4*k)<0x80EC0000 for k in (2,5,8,11)): v=x
    print(p,name(p),'ctor %08X'%c,'vt %08X create %08X exec %08X'%(v,W(v+8),W(v+0x20)) if v else 'no vt')
