# Which game functions contain a pattern: who.py <regex>   (run from online/)
import re,bisect,sys
names={}
for l in open('src/projects/nsmbw/MAP.txt'):
    p=l.split(None,1)
    if len(p)==2: names[p[0].upper()]=p[1].strip()
b=open('src/generated/base_translation_sources.bin','rb').read()
st=[(m.start(),m.group(1).decode()) for m in re.finditer(rb'func_([0-9A-F]{8})\.cpp',b)]; ss=[s for s,_ in st]
import collections; r=collections.defaultdict(list)
for m in re.finditer(rb'[^\n]*(?:'+sys.argv[1].encode()+rb')[^\n]*',b):
    n=st[bisect.bisect(ss,m.start())-1][1]; r[n].append(m.group(0).decode().strip()[:110])
for n,v in r.items(): print(n,names.get(n),v)
