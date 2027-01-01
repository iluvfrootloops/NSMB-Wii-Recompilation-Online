# after.py <run> <game> <player> <state substring> [frames] [occurrence]: that player's x,y each traced frame from entering the state
import re,sys
run,c,pl,st=sys.argv[1:5]; n=int(sys.argv[5]) if len(sys.argv)>5 else 60; occ=int(sys.argv[6]) if len(sys.argv)>6 else 1
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+run+'\\c%s.log'%c
names={};rows=[]
for l in open(C,encoding='latin-1'):
    m=re.search(r'test: state ([0-9A-F]{8}) is (\S+)',l)
    if m: names[m.group(1)]=m.group(2).split('StateID_')[-1]
    m=re.search(r'plsnap (\d+) P%s own (\S+) (\S+) z\S+ d(\d) s(\w+) a(-?\d+)'%pl,l)
    if m: rows.append((float(m.group(2)),float(m.group(3)),m.group(5),m.group(6)))
k=0;prev=''
for i,r in enumerate(rows):
    nm=names.get(r[2],r[2])
    if nm==st and prev!=st:
        k+=1
        if k==occ:
            x0=r[0]; out=[]; last=None
            for q in rows[i:i+n]:
                nm2=names.get(q[2],q[2])
                out.append(('[%s] '%nm2 if nm2!=last else '')+'%.0f,%.1f'%(q[0]-x0,q[1])); last=nm2
            print(' '.join(out)); break
    prev=nm
