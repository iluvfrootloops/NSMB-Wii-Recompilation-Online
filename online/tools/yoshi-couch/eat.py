# eat.py <run> <game> <player>: that player's offset from the Yoshi, every traced frame while eaten and spat
import re,sys
run,c,pl=sys.argv[1:4]
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+run+'\\c%s.log'%c
Y={};P={};names={}
for l in open(C,encoding='latin-1'):
    m=re.search(r'test: state ([0-9A-F]{8}) is (\S+)',l)
    if m: names[m.group(1)]=m.group(2).split('StateID_')[-1]
    m=re.search(r'ysnap (\d+) \w+ (\S+) (\S+) z\S+ v(\S+),(\S+) d(\d)',l)
    if m: Y[int(m.group(1))]=(float(m.group(2)),float(m.group(3)),m.group(6))
    m=re.search(r'plsnap (\d+) P%s own (\S+) (\S+) z(\S+) d(\d) s(\w+) a(-?\d+)'%pl,l)
    if m: P[int(m.group(1))]=(float(m.group(2)),float(m.group(3)),m.group(6))
ts=sorted(t for t in P if t in Y); prev=None; n=0; row=[]
for i,t in enumerate(ts):
    st=names.get(P[t][2],P[t][2])
    if st in('PlayerEat','RollSlip'):
        if st!=prev:
            if row: print(' '.join(row)); row=[]
            row.append('%s(d%s):'%(st,Y[t][2])); n=0
        if n<20: row.append('%.1f,%.1f'%(P[t][0]-Y[t][0],P[t][1]-Y[t][1]))
        n+=1
    prev=st
if row: print(' '.join(row))
