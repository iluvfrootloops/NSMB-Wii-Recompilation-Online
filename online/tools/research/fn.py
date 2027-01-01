import sys,re
b=open('src/generated/base_translation_sources.bin','rb').read()
names={}
for l in open('src/projects/nsmbw/MAP.txt'):
    p=l.split(None,1)
    if len(p)==2: names[p[0].upper()]=p[1].strip()
starts=[(m.start(),m.group(1).decode()) for m in re.finditer(rb'func_([0-9A-F]{8})\.cpp',b)]
def clean(t):
    t=t[t.find('goto loc_'):]
    t=re.sub(r'\n\s*(MemoryInline::Flat|Memory::)?.*r1 \+ -?\d+\).*','',t) if 0 else t
    t=re.sub(r'func_([0-9A-F]{8})',lambda m:m.group(0)+'/*'+names.get(m.group(1),'')+'*/',t)
    t=re.sub(r'MemoryInline::Flat','',t); t=re.sub(r'\r','',t)
    keep=[]
    for l in t.split('\n'):
        s=l.strip()
        if not s or s in '{}' or re.match(r'(ctx->\w+(\[\d+\])?(\.\w+)? = \w+;|\w+ = ctx->\w+(\[\d+\])?(\.\w+)?;|//|#)',s): continue
        keep.append(s)
    t='\n'.join(keep)
    t=re.sub(r'const uint32_t ppcCarryValue.*?r3 = \(r3_rot_\d+ & 1\);','r3 = STATUSBIT(r3, r4);',t,flags=re.S)
    t=re.sub(r'if \(\(\(cr & 0x20000000u\) == 0\)\) \{\ngoto','if NE goto',t); t=re.sub(r'if \(\(\(cr & 0x20000000u\) != 0\)\) \{\ngoto','if EQ goto',t)
    t=re.sub(r'if \(\(\(cr & 0x40000000u\) == 0\)\) \{\ngoto','if !GT goto',t); t=re.sub(r'if \(\(\(cr & 0x80000000u\) == 0\)\) \{\ngoto','if !LT goto',t)
    t=re.sub(r'SetCR(Float)?Resident\(cr, (?:xer, )?0, (?:static_cast<u?int32_t>\()?(\w+(?:\.d)?)\)?, (?:static_cast<u?int32_t>\()?(\w+(?:\.d)?)\)?\);',r'CMP \2 \3',t)
    t=re.sub(r'InvokeDirectCpu<0x(\w+)u>\(ctx\);',lambda m:'CALL '+m.group(1)+' '+names.get(m.group(1),''),t)
    return re.sub(r'static_cast<\w+>','',t)
if sys.argv[1]=='body':
    for a in sys.argv[2:]:
        for i,(s,n) in enumerate(starts):
            if n==a: print('=====',a,names.get(a)); print(clean(b[s:starts[i+1][0]].decode('ascii','ignore'))); break
else:
    import bisect; ss=[s for s,_ in starts]
    for a in sys.argv[2:]:
        c={}
        for m in re.finditer(rb'InvokeDirectCpu<0x'+a.encode()+rb'u>',b):
            n=starts[bisect.bisect(ss,m.start())-1][1]
            if n!=a: c[n]=names.get(n,'')
        print(a,names.get(a),'<-',c)
