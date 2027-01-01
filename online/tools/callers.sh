#!/bin/sh
# Lists the guest functions that call a function: callers.sh 8007A6C0
A=$(echo "$1" | tr a-f A-F)
D=$(dirname "$0")/../src/generated/build_shards/base_common
for f in $(grep -l "0x${A}u\|func_${A}(" $D/*.cpp); do
  awk -v a="$A" '/^#line 1 "func_/ {cur=$3} index($0, "0x" a "u") || index($0, "func_" a "(") {if (cur != "\"func_" a ".cpp\"") print cur}' "$f"
done | sort -u
