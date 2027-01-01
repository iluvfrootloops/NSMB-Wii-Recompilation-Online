import re,sys
for f in sys.argv[1:]:
    print('==',f[-14:]); last=None; t0=None
    for l in open(f,errors='replace'):
        m=re.search(r'online: bridge (\d+) t(\d+) (.*)',l)
        if m:
            parts=[p for p in m[3].strip().split(' | ')]
            lifts=[p for p in parts if p[0]=='L']
            r=[re.sub(r'hp-99','',re.sub(r'(ev )0+',r'\1',p)) for p in parts if p[0]!='L']
            k=' | '.join(r)
            if k!=last: print('%5s %8.2f %s  lifts %d'%(m[1],int(m[2])%10**6/1000,k,len(lifts))); last=k
        elif re.search(r'down \(|Bowser 3|director|test: press|as in player',l): print('            >>',l.split('online: ')[1].strip()[:150])
