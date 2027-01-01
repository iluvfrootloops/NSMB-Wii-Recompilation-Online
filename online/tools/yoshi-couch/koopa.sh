#!/bin/sh
# koopa.sh <name> [lag] [spit frame]: player 1's Yoshi eats the 1-1 ledge Koopa and spits it; player 2 watches
S="${SCRATCH:-/tmp}"
T=""; t=720; for i in $(seq 1 ${KN:-8}); do T="$T/1:$t:tongue"; t=$((t+20)); done
YOGAP=120 YOTRACE=7 YOLINES=1 sh $S/yo.sh $1 "1:200:put1560_-400/1:330:put1392_-420/1:460:yoshi/1:560:mount/1:640:btnr46$T/1:${3:-1100}:tongue" "1:150:put1300_-500" 62 ${2:-50} 44 54 >/dev/null
cd <work folder>/NSMBW-0.5.0-windows-x64/online
for c in 1 2; do echo "== game $c"; python $S/en.py $1 $c | grep -v "p51\|much nearer\|runs it now (gen 1)\|jumps into\|E6C00260" | awk '!/eat=Eat in=0 m[01]$/ && !/eat=EatNone in=0 m0$/ && !/Turn/ && !/ Walk  *by[12] vis0$/' | head -30; done
grep -a "DBG\|Access violation\|not translated" logs/playthrough/$1/c*.log | head -8 | cut -c1-200
