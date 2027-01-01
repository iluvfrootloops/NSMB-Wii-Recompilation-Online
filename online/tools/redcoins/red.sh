#!/bin/sh
# red.sh <name> <A tail> <B tail> [seconds] [lag]: both players hop to the 1-1 red ring area, then the given steps; the red lines with times
S="${SCRATCH:-/tmp}"
H="1:200:to1400_-400/1:420:to2400_-400/1:640:to3400_-400/1:860:to4400_-300"
YOGAP=250 YOTRACE=6 YOLINES=1 sh $S/yo.sh $1 "$H$2" "$H$3" ${4:-84} ${5:-50} 50 66 >/dev/null
cd <work folder>/NSMBW-0.5.0-windows-x64/online
for c in 1 2; do echo "== game $c"; awk '/plsnap/{t=$4} /ensnap.* p4(09|95) /{k=$5; st=$11; if(last[k]!=st){printf "%.2f %s %s %s %s\n",(t%1000000)/1000,$5,$7,$8,$11; last[k]=st}} /online: (red |player . (took|went))|reward|Runtime error|Access violation|dies/{printf "%.2f %s\n",(t%1000000)/1000,substr($0,10,140)}' logs/playthrough/$1/c$c.log | sed 's/s80B1A750/RingWait/;s/s80B1A7D0/RingGone/;s/s80B1A810/CoinHidden/;s/s80B1A850/CoinOut/;s/s80B1A890/CoinTaken/' | head -${RL:-45}; done
