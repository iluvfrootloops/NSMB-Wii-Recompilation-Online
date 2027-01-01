#!/bin/sh
# After the project was moved or copied: makes the links to the extracted Newer game (game-newer) in the packages and
# the test copies point to where it is now. Only links are replaced; a real folder of that name is left alone.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
[ -d "$ROOT/game-newer/files" ] || { echo "no game in $ROOT/game-newer"; exit 1; }
for D in "$ROOT/online/fresh" "$ROOT"/online/dist/* "$ROOT"/online/testrun/c[1-8]; do
  [ -d "$D" ] || continue
  L="$D/game-newer"
  if [ -L "$L" ]; then
    [ "$(cd "$L" 2>/dev/null && pwd -P)" = "$(cd "$ROOT/game-newer" && pwd -P)" ] && { echo "ok       $L"; continue; }
    cmd //c rmdir "$(cygpath -w "$L")"   # (a link's rmdir takes the link, never what is behind it)
  elif [ -e "$L" ]; then echo "a folder $L (left as it is)"; continue
  fi
  cmd //c mklink //J "$(cygpath -w "$L")" "$(cygpath -w "$ROOT/game-newer")" >/dev/null && echo "linked   $L" || echo "FAILED   $L"
done
