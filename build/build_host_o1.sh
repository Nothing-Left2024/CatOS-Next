#!/bin/sh
# build_host_o1.sh - host dispatch harness compiled at the SAME -O1 and
# frame/stack flags as the real tool.ce (build_tool.sh), to remove the
# optimizer-level distortion between host tests and the guest.
set -e
BIN=/f/Tools/MSY32/msys64/mingw32/bin
GCC="$BIN/gcc.exe"
ROOT=$(cd "$(dirname "$0")/.." && pwd)
mkdir -p "$ROOT/build/host"
"$GCC" -m32 -O1 -g -DHOST_TEST -std=c99 \
    -fno-stack-protector -fno-stack-check -mno-red-zone \
    -fno-omit-frame-pointer \
    -I"$ROOT/extapp" -I"$ROOT/extapp/tool" \
    "$ROOT/extapp/tool/host_dispatch.c" \
    "$ROOT/extapp/tool/tool.c" \
    "$ROOT/extapp/tool/ggcc.c" \
    "$ROOT/extapp/tool/asm.c" \
    "$ROOT/extapp/tool/ld.c" \
    -o "$ROOT/build/host/host_dispatch_o1.exe"
echo "OK -> build/host/host_dispatch_o1.exe"
