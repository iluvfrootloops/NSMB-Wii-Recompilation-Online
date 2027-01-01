# ct.py <run> [game 1|2] [from s] [to s]: timeline of state/animation changes of every player and Yoshi in one game's trace
import re,sys,os
run=sys.argv[1]; c=int(sys.argv[2]) if len(sys.argv)>2 else 1
lo=float(sys.argv[3]) if len(sys.argv)>3 else 0; hi=float(sys.argv[4]) if len(sys.argv)>4 else 1e9
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+run
names={}; rows=[]; t0=None
for l in open(C+'\\c%d.log'%c,encoding='latin-1'):
    m=re.search(r'test: state ([0-9A-F]{8}) is (\S+)',l)
    if m: names[m.group(1)]=m.group(2).replace('::StateID_','.').replace('daPlBase_c','Pl').replace('dAcPy_c','Py').replace('daYoshi_c','Y'); continue
    m=re.search(r'test: (.*)',l)
    if m and 'test: at' not in l and 'step' not in l: rows.append(('T',None,m.group(1)[:90])); continue
    m=re.search(r'test step: entry \d+ frame (\d+) (\S+)',l)
    if m: rows.append(('T',None,'STEP %s %s'%(m.group(1),m.group(2)))); continue
    m=re.search(r'online: ((?!ysnap|plsnap|snap|at \d).*(stomp|bounce|came down|head|licks|swallow|spit|player act|got on|not getting|dies|Yoshi|hurt|knock|lift).*)',l)
    if m: rows.append(('T',None,m.group(1)[:110])); continue
    m=re.search(r'ysnap (\d+) (\w+) (\S+) (\S+) z(\S+) v(\S+),(\S+) d(\d) ay(\w+) s(\w+) e(\w+) r(\d+) in(\d+) a(-?\d+) f(\S+) m(\d+)',l)
    if m:
        g=m.groups(); t=int(g[0]); t0=t0 or t
        rows.append(('Y'+(g[1][-9:-8] if len(g[1])>12 else '')+g[1][-1:],t,dict(x=float(g[2]),y=float(g[3]),vy=float(g[6]),k='%s eat=%s rider=%s in=%s d%s m%s a%s'%(names.get(g[9],g[9]),names.get(g[10],g[10]).replace('Y.',''),g[11],g[12],g[7],g[15],g[13]))))
        continue
    m=re.search(r'plsnap (\d+) P(\d) (\w+) (\S+) (\S+) z(\S+) d(\d) s(\w+) a(-?\d+) ra(-?\d+) ride(\d) on(\d) v(\d) pw(\d+)',l)
    if m:
        g=m.groups(); t=int(g[0]); t0=t0 or t
        rows.append(('P'+g[1]+('' if g[2]=='own' else 'c'),t,dict(x=float(g[3]),y=float(g[4]),vy=0,k='%s d%s a%s ra%s ride%s pw%s v%s'%(names.get(g[7],'-') if g[2]=='own' else 'copy',g[6],g[8],g[9],g[10],g[13],g[12]))))
last={}; lastt=t0 or 0; peak={}
for who,t,v in rows:
    if who=='T':
        if lo<=(lastt-t0)/1000<=hi: print('%6.2f      %s'%((lastt-t0)/1000,v))
        continue
    lastt=t
    if last.get(who)!=v['k']:
        if lo<=(t-t0)/1000<=hi: print('%6.2f %-4s %7.1f %7.1f  %s'%((t-t0)/1000,who,v['x'],v['y'],v['k']))
        last[who]=v['k']
