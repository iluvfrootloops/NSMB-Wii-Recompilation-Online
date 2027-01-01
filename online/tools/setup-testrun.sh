#!/bin/sh
# Makes online/testrun/c1..c8: isolated portable copies of the built Newer exe (hard links), each with
# its own UserData (portable.txt), sharing the extracted Newer game through a junction.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B="$ROOT/online/src/native-build-newer"
for i in 1 2 3 4 5 6 7 8; do
  D="$ROOT/online/testrun/c$i"
  mkdir -p "$D"
  for f in WiiCompiled.exe dsp_coef.bin dxcompiler.dll dxil.dll initial_pipeline_cache.db libc++.dll libpng16.dll libunwind.dll libz.dll SDL3.dll webgpu_dawn.dll d3dcompiler_47.dll; do
    src="$B/$f"; [ -f "$src" ] || src="$ROOT/$f"
    rm -f "$D/$f"; ln "$src" "$D/$f" 2>/dev/null || cp "$src" "$D/$f"
  done
  [ -d "$D/wii_bootstrap" ] || cp -r "$ROOT/wii_bootstrap" "$D/"
  [ -f "$D/portable.txt" ] || echo "online test client $i" > "$D/portable.txt"
  if [ ! -e "$D/game-newer" ]; then
    cmd //c mklink //J "$(cygpath -w "$D/game-newer")" "$(cygpath -w "$ROOT/game-newer")" >/dev/null
  fi
done
echo "testrun ready"
