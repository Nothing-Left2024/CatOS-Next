#!/bin/sh
# build_host_stack.sh - 8 KiB dedicated-stack host harness for tool_cc.
set -e
BIN=/f/Tools/MSY32/msys64/mingw32/bin
GCC="$BIN/gcc.exe"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$ROOT/build/host"
"$GCC" -m32 -O0 -g -DHOST_TEST -std=c99 -I"$ROOT/extapp" -I"$ROOT/extapp/tool" \
    "$ROOT/extapp/tool/host_test_stack.c" \
    "$ROOT/extapp/tool/tool.c" \
    "$ROOT/extapp/tool/ggcc.c" \
    "$ROOT/extapp/tool/asm.c" \
    "$ROOT/extapp/tool/ld.c" \
    -lkernel32 \
    -o "$ROOT/build/host/host_test_stack.exe"
echo "OK -> build/host/host_test_stack.exe"
