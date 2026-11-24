#!/bin/sh
# build_ce.sh <app.c> - compile one CatOS application into bin/<app>.ce
#
#   sh build_ce.sh hello.c
#
# Pipeline: gcc (freestanding i386) -> ld (PE, extapp/ce.ld) ->
# objcopy -O binary -> build/mkce.py wraps the CE01 header.
# The entry point ce_main() must sit at image offset 0 (ce.ld puts
# .text.ce_entry first); bss size and the __ce_api slot offset are read
# from objdump/nm.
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

SRC=$1
if [ -z "$SRC" ]; then echo "usage: sh build_ce.sh app.c"; exit 1; fi
NAME=$(basename "$SRC" .c)

# Program kind, baked into the .ce header (high byte of `entry`):
#   0 = console program  -> a file manager gives it a terminal window
#   1 = GUI program      -> it calls cde_enter(), so it needs a CDE window
# A program that drives the desktop is exactly one that calls cde_enter(),
# so the source itself is the authority -- no per-app table to maintain.
KIND=0
# Only a real call (cde_enter followed by an opening paren) counts.  A mere
# mention in a comment -- e.g. sh.c says "a GUI program that calls cde_enter"
# -- must not mark a console program as GUI (it would then steal the screen).
if grep -Eq '(^|[^A-Za-z0-9_])cde_enter[[:space:]]*\(' "$SRC" 2>/dev/null; then KIND=1; fi

ROOT=$(cd "$CEBASE/.." && { pwd -W 2>/dev/null || pwd; })
mkdir -p "$CEBASE/build" "$CEBASE/bin"

echo "== building $NAME.ce =="
"$GCC" -m32 -ffreestanding -fno-pic -fno-stack-protector -mno-red-zone \
    -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 \
    -fno-asynchronous-unwind-tables -fno-unwind-tables \
    -O2 -fno-omit-frame-pointer -std=c99 -I"$CEBASE" -c "$SRC" -o "$CEBASE/build/$NAME.o"

# ce_main must be at offset 0: force it via the linker script.
# (MinGW mangles C symbols with a leading underscore: _ce_main)
"$LD" -m i386pe -T "$CEBASE/ce.ld" -e _ce_main \
    "$CEBASE/build/$NAME.o" -o "$CEBASE/build/$NAME.exe"

MAIN=$("$NM" "$CEBASE/build/$NAME.exe" | awk '/[TD] _*ce_main$/{print $1; exit}')
# ce_main must sit at image offset 0: with link base 0x2000000 (CE_LOAD_BASE)
# its VMA is 0x02000000, which objcopy maps to file offset 0.
if [ -z "$MAIN" ] || [ "$MAIN" != "02000000" ] && [ "$MAIN" != "2000000" ]; then
    echo "ERROR: ce_main not at image offset 0 (base 0x2000000, found '$MAIN')"; exit 1
fi

"$OBJCOPY" -O binary "$CEBASE/build/$NAME.exe" "$CEBASE/build/$NAME.bin"

BSS=$("$OBJDUMP" -h "$CEBASE/build/$NAME.exe" | awk '/\.bss/{print $3; exit}')
API=$("$NM" "$CEBASE/build/$NAME.exe" | awk '/[DR] _*ce_api$/{print $1; exit}')
if [ -z "$BSS" ]; then BSS=0; fi
if [ -z "$API" ]; then echo "ERROR: no __ce_api symbol"; exit 1; fi
# nm reports the linked VMA (0x02001094 with base 0x2000000); the header
# needs the file offset inside the raw image, so subtract the base.
API_HEX=$(printf '%x' $((16#$API - 16#2000000)))

"$PY" "$ROOT/build/mkce.py" "$CEBASE/build/$NAME.bin" \
    "$CEBASE/bin/$NAME.ce" "$BSS" "$API_HEX" "$KIND"
echo "OK -> extapp/bin/$NAME.ce"
