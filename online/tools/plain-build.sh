#!/bin/sh
# Builds the PLAIN game's exe (src/native-build) without disturbing Newer's build. The two share src/generated and
# src/build; this keeps a set for each (keep-newer-generated/, keep-plain-generated/) and swaps them by renaming,
# which keeps the files' times, so Newer's ninja still says "no work to do" afterwards.
#   sh tools/plain-build.sh full    translate the plain game again (after hooks were added or removed), then build
#   sh tools/plain-build.sh         runtime-only change: just ninja
C=$(cd "$(dirname "$0")/.." && pwd); cd "$C" || exit 1
[ -e keep-newer-generated ] && { echo "keep-newer-generated exists: a swap was left half done, look first"; exit 1; }
mkdir keep-newer-generated && mv src/generated src/build keep-newer-generated/ || exit 1
back() { mkdir -p keep-plain-generated; rm -rf keep-plain-generated/generated keep-plain-generated/build; mv src/generated src/build keep-plain-generated/ 2>/dev/null
         mv keep-newer-generated/generated keep-newer-generated/build src/ && rmdir keep-newer-generated; }
trap back EXIT
if [ "$1" = full ] || [ ! -d keep-plain-generated/generated ]; then
  cp -a keep-newer-generated/generated keep-newer-generated/build src/   # (something to start from)
  powershell -NoProfile -ExecutionPolicy Bypass -Command ". .\tools\quiet.ps1; \$env:PATH='C:\Program Files\Git\usr\bin;'+\$env:PATH; .\src\projects\nsmbw\tools\rebuild-all.ps1 -Threads 12 -Jobs 6 | Select-Object -Last 6"
else
  mv keep-plain-generated/generated keep-plain-generated/build src/
  powershell -NoProfile -ExecutionPolicy Bypass -Command ". .\tools\quiet.ps1; \$env:PATH='$(cygpath -w "$C")\toolchain\llvm-mingw\bin;'+\$env:PATH; .\toolchain\Ninja\ninja.exe -j 4 -C src\native-build" 2>&1 | grep -E "error|FAILED|Linking|no work" | head -20
fi
