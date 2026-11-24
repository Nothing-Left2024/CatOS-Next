#!/bin/sh
# build_host_test.sh - compile host-side harness for the in-guest toolchain.
# Uses the real system libc behind the CE API substitutes in host_test.c.
set -e
BIN=/f/Tools/MSY32/msys64/mingw32/bin
GCC="$BIN/gcc.exe"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$ROOT/build/host"
"$GCC" -m32 -O0 -g -DHOST_TEST -Wl,--stack,8192 -std=c99 -I"$ROOT/extapp" -I"$ROOT/extapp/tool" \
    "$ROOT/extapp/tool/host_test.c" \
    "$ROOT/extapp/tool/tool.c" \
    "$ROOT/extapp/tool/ggcc.c" \
    "$ROOT/extapp/tool/asm.c" \
    "$ROOT/extapp/tool/ld.c" \
    -o "$ROOT/build/host/host_test.exe"
echo "OK -> build/host/host_test.exe"
