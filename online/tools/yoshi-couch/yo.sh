#!/bin/sh
# yo.sh <name> <A script> <B script> [seconds] [B lag] [from s] [to s] [extra]: 1-1, two unhurt scripted players (trace 3), screenshots every
# 250 ms; a side-by-side sheet (A | B) of the frames between <from> and <to> seconds of the run -> scratchpad/<name>.png; the Yoshi lines of both logs
C=<work folder>/NSMBW-0.5.0-windows-x64/online; cd $C; [ -e logs/playthrough/$1 ] && { echo "run name $1 already used"; exit 1; }
powershell -NoProfile -ExecutionPolicy Bypass -Command "\$env:SDL_AUDIO_DRIVER='dummy'; & '<scratch folder>' -From ${6:-30} -Gap ${YOGAP:-250} -Out \"\$PWD\logs\playthrough\\$1\" -Port 52151 -Seconds ${4:-60} -Course 1-1 -A 'autopilot=6;${YOHURT-stomp=100000;}trace=${YOTRACE:-6}${8};script=$2' -B 'autopilot=6;${YOHURT-stomp=100000;}trace=${YOTRACE:-6};lag=${5:-50}${8};script=$3'" | tail -1 | cut -c1-20
python - "$1" "${6:-30}" "${7:-45}" <<'PY'
from PIL import Image
import os,sys
name,a,b=sys.argv[1],float(sys.argv[2]),float(sys.argv[3])
C=r'<work folder>\NSMBW-0.5.0-windows-x64\online\logs\playthrough'+'\\'+name
S=r'<scratch folder>'
fr=sorted(set(f[3:-4] for f in os.listdir(C) if f.startswith('c1_') and f.endswith('.jpg')))
print('frames',len(fr),fr[:1],fr[-1:])
pick=[f for f in fr if a<=float(f)<=b]
step=max(1,len(pick)//18); pick=pick[::step][:20]
tw=400; rows=[]
for f in pick:
    r=[]
    for c in (1,2):
        p=C+'\\c%d_%s.jpg'%(c,f)
        im=Image.open(p).convert('RGB') if os.path.exists(p) else Image.new('RGB',(868,519))
        w,h=im.size; im=im.crop((0,int(h*0.35),w,int(h*0.95))); r.append(im.resize((tw,int(tw*im.height/im.width))))
    rows.append(r)
if rows:
    h=rows[0][0].height; n=len(rows); cols=2
    per=(n+1)//2
    out=Image.new('RGB',(tw*4+12,h*per))
    for i,r in enumerate(rows):
        x0=(i//per)*(tw*2+12); y0=(i%per)*h
        out.paste(r[0],(x0,y0)); out.paste(r[1],(x0+tw,y0))
    out.save(S+'\\'+name+'.png'); print('sheet',out.size,pick[0],pick[-1])
PY
for c in 1 2; do echo "== c$c"; grep -a -i "yoshi\|player act\|licks\|swallow\|spit\|dies\|Access violation\|not translated" logs/playthrough/$1/c$c.log | grep -v "test: at\|we run\|status+8" | cut -c18-200 | awk '{k=$0; sub(/[0-9.,-]+ *$/,"",k)} k!=p{print} {p=k}' | head -${YOLINES:-30}; done
