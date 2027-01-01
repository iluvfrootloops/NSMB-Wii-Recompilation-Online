#!/bin/sh
# Builds the dedicated server with the project's llvm-mingw (Windows) or the system c++ (Linux).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
SRC=$HERE/../src/runtime/src
OUT=$HERE/bin
mkdir -p "$OUT"
if [ -x "$HERE/../toolchain/llvm-mingw/bin/x86_64-w64-mingw32-clang++.exe" ]; then
  CXX="$HERE/../toolchain/llvm-mingw/bin/x86_64-w64-mingw32-clang++.exe"
  "$CXX" -std=c++20 -O2 -static -I"$HERE/shim" -I"$SRC" "$HERE/server.cpp" "$SRC/netplay/net_socket.cpp" \
    -lws2_32 -liphlpapi -o "$OUT/nsmbw-server.exe"
  echo "built $OUT/nsmbw-server.exe"
else
  ${CXX:-c++} -std=c++20 -O2 -I"$HERE/shim" -I"$SRC" "$HERE/server.cpp" "$SRC/netplay/net_socket.cpp" -lpthread -o "$OUT/nsmbw-server"
  echo "built $OUT/nsmbw-server"
fi
