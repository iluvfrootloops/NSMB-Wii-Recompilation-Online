# ycmp.py <run> [detail]: compare the Yoshi/player trace (trace=6) of two games. Times are seconds from the first sample.
import re,sys,os,bisect,collections
run=sys.argv[1]; detail=len(sys.argv)>2
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+run
names={}
def load(c):
    ys=collections.defaultdict(list); ps=collections.defaultdict(list)
    for l in open(C+'\\c%d.log'%c,encoding='latin-1'):
        m=re.search(r'test: state ([0-9A-F]{8}) is (\S+)',l)
        if m: names[m.group(1)]=m.group(2).split('::StateID_')[-1]; continue
        m=re.search(r'ysnap (\d+) (\w+) (\S+) (\S+) z(\S+) v(\S+),(\S+) d(\d) ay(\w+) s(\w+) e(\w+) r(\d+) in(\d+) a(-?\d+) f(\S+) m(\d+) fl(\w+) sc(\S+)',l)
        if m:
            g=m.groups()
            ys[g[1]].append(dict(t=int(g[0]),x=float(g[2]),y=float(g[3]),z=float(g[4]),d=int(g[7]),s=g[9],e=g[10],r=int(g[11]),inm=int(g[12]),a=int(g[13]),f=float(g[14]),m=int(g[15]),fl=int(g[16],16),sc=float(g[17])))
            continue
        m=re.search(r'plsnap (\d+) P(\d) (\w+) (\S+) (\S+) z(\S+) d(\d) s(\w+) a(-?\d+) ra(-?\d+) ride(\d) on(\d) v(\d) pw(\d+)',l)
        if m:
            g=m.groups()
            ps[(int(g[1]),g[2])].append(dict(t=int(g[0]),x=float(g[3]),y=float(g[4]),z=float(g[5]),d=int(g[6]),s=g[7],a=int(g[8]),ra=int(g[9]),ride=int(g[10]),on=int(g[11]),v=int(g[12]),pw=int(g[13])))
    return ys,ps
Y1,P1=load(1); Y2,P2=load(2)
t0=min([v[0]['t'] for v in list(Y1.values())+list(P1.values())+list(Y2.values())+list(P2.values())] or [0])
def nm(s): return names.get(s,s)
def near(series,times,t,lo=-80,hi=450):
    i=bisect.bisect_left(times,t+lo); j=bisect.bisect_right(times,t+hi)
    return series[i:j]
def segs(flags,ts,minms=400):
    out=[];st=None
    for f,t in zip(flags,ts):
        if f and st is None: st=t
        if not f and st is not None:
            if t-st>=minms: out.append((st,t))
            st=None
    if st is not None and ts[-1]-st>=minms: out.append((st,ts[-1]))
    return out
def sec(t): return '%.1f'%((t-t0)/1000)
def cmp(label,A,B,fields,tol=20,src='A'):
    if not A or not B: print(label,'only in one game:',len(A),len(B)); return
    tb=[b['t'] for b in B]; ts=[a['t'] for a in A]
    rep=[]
    far=[]; 
    for a in A:
        nb=near(B,tb,a['t'])
        if not nb: far.append((False,0)); continue
        dm=min(max(abs(a['x']-b['x']),abs(a['y']-b['y'])) for b in nb)
        far.append((dm>tol,dm))
    for (s,e) in segs([f[0] for f in far],ts):
        mx=max(f[1] for f,t in zip(far,ts) if s<=t<=e)
        rep.append('  apart %s-%s s (up to %.0f px)'%(sec(s),sec(e),mx))
    for fld in fields:
        bad=[]
        for a in A:
            nb=near(B,tb,a['t'],-150,600)
            bad.append(bool(nb) and all(b[fld]!=a[fld] for b in nb))
        for (s,e) in segs(bad,ts):
            av=collections.Counter(a[fld] for a in A if s<=a['t']<=e).most_common(2)
            bv=collections.Counter(b[fld] for b in B if s<=b['t']<=e+500).most_common(2)
            f=(lambda v: nm(v) if fld in('s','e') else v)
            rep.append('  %s differs %s-%s s: %s has %s, other %s'%(fld,sec(s),sec(e),src,[f(k) for k,_ in av],[f(k) for k,_ in bv]))
    print(label, 'ok' if not rep else '')
    for r in rep[: (200 if detail else 14)]: print(r)
    if len(rep)>14 and not detail: print('  ... %d more'%(len(rep)-14))
print('span %.1f s; states:'%((max([v[-1]['t'] for v in list(Y1.values())+list(Y2.values())] or [t0])-t0)/1000))
for k in sorted(set(Y1)|set(Y2)):
    a,b=Y1.get(k,[]),Y2.get(k,[])
    # the game whose player rides it is the source; else game 1
    for (A,B,src) in ((a,b,'game1'),(b,a,'game2')):
        me=1 if src=='game1' else 2
        Ar=[x for x in A if x['r'] in (me,0)] if A else []
        cmp('Yoshi %s as %s has it (rider P%d or none) vs the other:'%(k[-6:],src,me),[x for x in A if x['r']==me] or [],B,['r','d','a','m','inm','sc'],src=src)
    both=[x for x in a if x['r']==0]
    if both: cmp('Yoshi %s riderless in game1 vs game2:'%k[-6:],both,b,['r','d','a','s','e'],src='game1')
for pl in (1,2):
    own=(P1 if pl==1 else P2).get((pl,'own'),[]); cp=(P2 if pl==1 else P1).get((pl,'copy'),[])
    cmp('Player %d own vs copy in the other game:'%pl,own,cp,['d','a','ra','ride','pw'],src='own')
    vis=[c for c in cp if not c['v']]
    if vis: print('  copy hidden in %d samples'%len(vis))
try:
    js=sorted(f for f in os.listdir(C) if f.startswith('c1_') and f.endswith('.jpg'))
    off=sum(os.path.getmtime(C+'\\'+f)-float(f[3:-4]) for f in js[:20])/min(20,len(js))
    print('pictures: trace second + %.1f = picture name'%(t0/1000-off))
except Exception as e: print(e)
