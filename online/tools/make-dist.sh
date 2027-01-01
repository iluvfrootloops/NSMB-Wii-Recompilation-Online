#!/bin/sh
# Packages the online build into online/dist/NewerOnline: the game with online play, the dedicated
# server and its launcher. Not portable: it uses the same saves as the regular Newer install
# (Documents\MarioWiiSaveData), and the extracted Newer game in the project root (game-newer).
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
B="$ROOT/online/src/native-build-newer"
D="${1:-$ROOT/online/dist/NewerOnline}"   # optional: another folder
mkdir -p "$D"
for f in WiiCompiled.exe dsp_coef.bin dxcompiler.dll dxil.dll initial_pipeline_cache.db libc++.dll libpng16.dll libunwind.dll libz.dll SDL3.dll webgpu_dawn.dll d3dcompiler_47.dll; do
  src="$B/$f"; [ -f "$src" ] || src="$ROOT/$f"
  cp -f "$src" "$D/$f"
done
mv -f "$D/WiiCompiled.exe" "$D/NewerSMBW-Online.exe"
# The plain game's exe (New Super Mario Bros. Wii, SMNE01) beside it, when it has been built:
# it uses the same DLLs and asks for the player's own disc on first start.
[ -f "$ROOT/online/src/native-build/WiiCompiled.exe" ] && cp -f "$ROOT/online/src/native-build/WiiCompiled.exe" "$D/NSMBW-Online.exe"
rm -rf "$D/wii_bootstrap"; cp -r "$ROOT/wii_bootstrap" "$D/"
cp -f "$ROOT/online/server/bin/nsmbw-server.exe" "$D/"
rm -f "$D/Play Online.bat"   # earlier packages' launcher: connecting is on the file select now
cp -f "$ROOT/online/dist-files/"*.bat "$ROOT/online/dist-files/"*.txt "$D/"
if [ ! -e "$D/game-newer" ]; then
  cmd //c mklink //J "$(cygpath -w "$D/game-newer")" "$(cygpath -w "$ROOT/game-newer")" >/dev/null
fi
echo "dist ready: $D"
