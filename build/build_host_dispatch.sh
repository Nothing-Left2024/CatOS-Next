#!/bin/sh
# build_host_dispatch.sh - host harness calling ce_main through the real dispatch.
set -e
BIN=/f/Tools/MSY32/msys64/mingw32/bin
GCC="$BIN/gcc.exe"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$ROOT/build/host"
"$GCC" -m32 -O0 -g -DHOST_TEST -std=c99 -I"$ROOT/extapp" -I"$ROOT/extapp/tool" \
    "$ROOT/extapp/tool/host_dispatch.c" \
    "$ROOT/extapp/tool/tool.c" \
    "$ROOT/extapp/tool/ggcc.c" \
    "$ROOT/extapp/tool/asm.c" \
    "$ROOT/extapp/tool/ld.c" \
    -o "$ROOT/build/host/host_dispatch.exe"
echo "OK -> build/host/host_dispatch.exe"
