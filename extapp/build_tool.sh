#!/bin/sh
# build_tool.sh - compile the in-guest CatOS toolchain (tool/*.c) into
# bin/tool.ce (host build, same pipeline as build_ce.sh but multi-file).
# The shell exposes it as nasm / gcc / ld built-ins; the .ce is also
# packaged three times under those names for direct `run` access.
set -e

CEBASE=$(cd "$(dirname "$0")" && { pwd -W 2>/dev/null || pwd; })
. "$CEBASE/toolchain.sh"
BIN=$(resolve_toolchain) || { echo "ERROR: no working i386 PE toolchain found" >&2; exit 1; }
GCC="$BIN/gcc"
LD="$BIN/ld"
OBJCOPY="$BIN/objcopy"
OBJDUMP="$BIN/objdump"
NM="$BIN/nm"
PY=/f/Tools/Python312/python.exe
[ -x "$PY" ] || PY=python

ROOT=$(cd "$CEBASE/.." && { pwd -W 2>/dev/null || pwd; })
mkdir -p "$CEBASE/build" "$CEBASE/bin"

echo "== building tool.ce =="
rm -f "$CEBASE"/build/tool_*.o
for f in "$CEBASE"/tool/*.c; do
    n=$(basename "$f" .c)
    case "$n" in
        host_*|measure) continue ;;   # host harness / size probe, not part of tool.ce
    esac
    "$GCC" -m32 -ffreestanding -fno-pic -fno-stack-protector -fno-stack-check -mno-stack-arg-probe -mno-red-zone \
        -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 \
        -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -O1 -fno-omit-frame-pointer -std=c99 -I"$CEBASE" -c "$f" -o "$CEBASE/build/tool_$n.o"
done

"$LD" -m i386pe -T "$CEBASE/ce.ld" -e _ce_main \
    "$CEBASE"/build/tool_*.o -o "$CEBASE/build/tool.exe"

MAIN=$("$NM" "$CEBASE/build/tool.exe" | awk '/[TD] _*ce_main$/{print $1; exit}')
if [ -z "$MAIN" ] || [ "$MAIN" != "02000000" ] && [ "$MAIN" != "2000000" ]; then
    echo "ERROR: ce_main not at image offset 0 (found '$MAIN')"; exit 1
fi

"$OBJCOPY" -O binary "$CEBASE/build/tool.exe" "$CEBASE/build/tool.bin"

BSS=$("$OBJDUMP" -h "$CEBASE/build/tool.exe" | awk '/\.bss/{print $3; exit}')
API=$("$NM" "$CEBASE/build/tool.exe" | awk '/[DR] _*ce_api$/{print $1; exit}')
if [ -z "$BSS" ]; then BSS=0; fi
if [ -z "$API" ]; then echo "ERROR: no __ce_api symbol"; exit 1; fi
API_HEX=$(printf '%x' $((16#$API - 16#2000000)))

"$PY" "$ROOT/build/mkce.py" "$CEBASE/build/tool.bin" \
    "$CEBASE/bin/tool.ce" "$BSS" "$API_HEX"
cp "$CEBASE/bin/tool.ce" "$CEBASE/bin/nasm.ce"
cp "$CEBASE/bin/tool.ce" "$CEBASE/bin/gcc.ce"
cp "$CEBASE/bin/tool.ce" "$CEBASE/bin/ld.ce"
echo "OK -> extapp/bin/tool.ce (+ nasm.ce/gcc.ce/ld.ce)"
