#!/bin/sh
# Prints the translated C of a guest function, compacted: fn.sh 8007A6C0 [maxlines]
A=$(echo "$1" | tr a-f A-F)
D=$(dirname "$0")/../src/generated/build_shards/base_common
F=$(grep -l "^#line 1 \"func_${A}.cpp\"" $D/*.cpp | head -1)
[ -z "$F" ] && { echo "not found"; exit 1; }
awk -v pat="^#line 1 \"func_${A}.cpp\"" 'found==1 && /^#line 1 "/ {exit} found==0 && $0 ~ pat {found=1} found' "$F" \
 | grep -v '^\s*uint32_t r[0-9]*_\|^\s*uint32_t cr[0-9]_\|^\s*double f[0-9]*_\|^\s*$\|^#include\|^{$\|^}$\|ctx->gpr\[[0-9]*\] = r\|^\s*r[0-9]* = ctx->gpr\|ctx->cr = cr\|cr = ctx->cr\|SetCRResident\|WriteResolvedFloat64\|guest_range' | sed -n '/^loc_/,$p' | head -${2:-400}
