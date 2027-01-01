#!/bin/sh
# co.sh <name> <script> [seconds] [from s]: one couch co-op game in 1-1 (trace 6), screenshots; then the timeline of states (ct.py)
C=<work folder>/NSMBW-0.5.0-windows-x64/online; cd $C; [ -e logs/playthrough/$1 ] && { echo "run name $1 already used"; exit 1; }
powershell -NoProfile -ExecutionPolicy Bypass -Command "\$env:SDL_AUDIO_DRIVER='dummy'; & '<scratch folder>' -From ${4:-34} -Gap ${YOGAP:-250} -Out \"\$PWD\logs\playthrough\\$1\" -Seconds ${3:-60} -A 'autopilot=6;${YOHURT-stomp=100000;}trace=${YOTRACE:-6};script=$2'" | tail -1
