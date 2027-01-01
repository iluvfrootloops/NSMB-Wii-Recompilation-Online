# en.py <run> <game>: the traced enemies' state / owner / visibility changes, with the Yoshis' mouth changes
import re,sys
run,c=sys.argv[1:3]
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+run+'\\c%s.log'%c
names={}; last={}; t0=None; out=[]
for l in open(C,encoding='latin-1'):
    m=re.search(r'test: state ([0-9A-F]{8}) is (\S+)',l)
    if m: names[m.group(1)]=m.group(2).split('::StateID_')[-1]; continue
    m=re.search(r'ensnap (\d+) (\w+) p(\d+) (\S+) (\S+) v(\S+),(\S+) d(\d) s(\w+) by(\d+) vis(\d+)',l)
    if m:
        t=int(m.group(1)); t0=t0 or t; k=m.group(2); key=(m.group(9),m.group(10),m.group(11))
        if last.get(k)!=key: out.append((t,'%7.2f E%s p%s %7.1f %7.1f %-12s by%s vis%s'%((t-t0)/1000,k[-6:],m.group(3),float(m.group(4)),float(m.group(5)),m.group(9),m.group(10),m.group(11)),m.group(9)))
        last[k]=key; continue
    m=re.search(r'ysnap (\d+) (\w+) (\S+) (\S+) .* s(\w+) e(\w+) r(\d+) in(\d+) a(-?\d+) f\S+ m(\d+)',l)
    if m:
        t=int(m.group(1)); t0=t0 or t; k='Y'+m.group(2); key=(m.group(6),m.group(8),m.group(10))
        if last.get(k)!=key: out.append((t,'%7.2f %s %7.1f %7.1f eat=%s in=%s m%s'%((t-t0)/1000,k[-3:],float(m.group(3)),float(m.group(4)),m.group(6),m.group(8),m.group(10)),m.group(6)))
        last[k]=key; continue
    m=re.search(r'online: (enemy .*|.*Yoshi.*)',l)
    if m and t0 and 'snap' not in l and 'test: state' not in l: out.append((0,'        '+m.group(1)[:150],''))
for t,s,st in out:
    for k,v in names.items(): s=s.replace(k,v)
    print(s)
