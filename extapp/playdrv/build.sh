#!/bin/sh
# Build extapp/bin/play.ce -- a self-contained audio player that brings its
# own Intel HDA / ES1371 drivers, so the kernel needs no sound support at all.
#
# The .ce is a build product (*.ce is gitignored), so build/gen_builtin.py
# calls this script whenever extapp/bin/play.ce is missing.
#
# Requirements: a CatOS kernel with CE API 2.23 (pci_conf/mmio_map/
# virt_to_phys), 2.24 (stream_open/read) and 2.25 (dma_alloc).
set -e

ROOT="$(cd "$(dirname "$0")/../.." && { pwd -W 2>/dev/null || pwd; })"
SRC="$ROOT/extapp/playdrv"
OUT="$ROOT/extapp/bin"
TMP="$ROOT/extapp/build"
mkdir -p "$OUT" "$TMP"
TMPDIR="$TMP"; TMP="$TMP"; TEMP="$TMP"
export TMPDIR TMP TEMP

. "$ROOT/extapp/toolchain.sh"
BIN="$(resolve_toolchain)" || { echo "ERROR: no i386 PE toolchain" >&2; exit 1; }
GCC="$BIN/gcc"; LD="$BIN/ld"; OBJCOPY="$BIN/objcopy"
OBJDUMP="$BIN/objdump"; NM="$BIN/nm"

PY=""
[ -n "$PYTHON" ] && [ -x "$PYTHON" ] && PY="$PYTHON"
if [ -z "$PY" ] && [ -x /f/Tools/Python312/python.exe ]; then PY=/f/Tools/Python312/python.exe; fi
if [ -z "$PY" ]; then
    for c in python3 py python; do
        if command -v "$c" >/dev/null 2>&1; then PY="$c"; break; fi
    done
fi
[ -z "$PY" ] && { echo "ERROR: no python for mkce.py" >&2; exit 1; }

CFLAGS="-m32 -ffreestanding -fno-pic -fno-stack-protector -mno-red-zone \
    -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 \
    -fno-asynchronous-unwind-tables -fno-unwind-tables \
    -O2 -fno-omit-frame-pointer -std=c99 -w"

echo "== building play.ce =="
"$GCC" $CFLAGS -I"$ROOT/extapp" -I"$SRC" \
    -c "$SRC/playdrv_ce.c" -o "$TMP/playdrv_ce.o"
"$GCC" $CFLAGS -I"$ROOT/extapp" -I"$SRC" -I"$SRC/mp3" \
    -c "$SRC/mp3/minimp3.c" -o "$TMP/playdrv_mp3.o"

"$LD" -m i386pe -T "$ROOT/extapp/ce.ld" -e _ce_main \
    "$TMP/playdrv_ce.o" "$TMP/playdrv_mp3.o" -o "$TMP/playdrv.exe"

MAIN=$("$NM" "$TMP/playdrv.exe" | awk '/[TD] _*ce_main$/{print $1; exit}')
if [ -z "$MAIN" ] || { [ "$MAIN" != "02000000" ] && [ "$MAIN" != "2000000" ]; }; then
    echo "ERROR: ce_main not at image offset 0 (found '$MAIN')" >&2
    exit 1
fi

"$OBJCOPY" -O binary "$TMP/playdrv.exe" "$TMP/playdrv.bin"
BSS=$("$OBJDUMP" -h "$TMP/playdrv.exe" | awk '/\.bss/{print $3; exit}')
API=$("$NM" "$TMP/playdrv.exe" | awk '/[DR] _*__ce_api$/{print $1; exit}')
[ -z "$BSS" ] && BSS=0
[ -z "$API" ] && { echo "ERROR: no __ce_api symbol" >&2; exit 1; }
API_HEX=$(printf '%x' $((16#$API - 16#2000000)))
echo "image=$(( $(wc -c < "$TMP/playdrv.bin") )) bss=$BSS api_off=$API_HEX"

"$PY" "$ROOT/build/mkce.py" "$TMP/playdrv.bin" "$OUT/play.ce" "$BSS" "$API_HEX" 0
echo "OK -> $OUT/play.ce"
