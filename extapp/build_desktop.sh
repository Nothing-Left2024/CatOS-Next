#!/bin/sh
# build_desktop.sh - build the desktop shell from its modules.
#
#   sh build_desktop.sh
#
# The shell used to be a single desktop.c.  It is now six translation units
# that share desktop.h:
#
#   dui.c    strings, paths, listing buffers, popup-menu wrapper
#   dfm.c    My Computer: file manager, rename dialog, context menu
#   dterm.c  Terminal (cmd + real shell) and program windows
#   dedit.c  Editor and Save As
#   dset.c   Settings + ~/.cdeconf
#   dmain.c  ce_main(): shell, icons, Start menu, event loop, launching
#
# Each one is compiled exactly like build_ce.sh compiles a single-file app,
# then all objects are linked together: ce.ld puts .text.ce_entry (ce_main)
# at image offset 0 and the __ce_api slot is resolved by nm after the link.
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

NAME=desktop
MODULES="dui dfm dterm dedit dset dmain"
ROOT=$(cd "$CEBASE/.." && { pwd -W 2>/dev/null || pwd; })
mkdir -p "$CEBASE/build" "$CEBASE/bin"

echo "== building $NAME.ce from $MODULES =="
OBJS=""
for m in $MODULES; do
    echo "   $m.c"
    "$GCC" -m32 -ffreestanding -fno-pic -fno-stack-protector -mno-red-zone \
        -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 \
        -fno-asynchronous-unwind-tables -fno-unwind-tables \
        -O2 -fno-omit-frame-pointer -std=c99 -I"$CEBASE" \
        -c "$CEBASE/$m.c" -o "$CEBASE/build/dt_$m.o"
    OBJS="$OBJS $CEBASE/build/dt_$m.o"
done

# ce_main must sit at image offset 0: ce.ld puts .text.ce_entry first and
# ce_main itself lives in that section (MinGW prefixes C symbols with _).
"$LD" -m i386pe -T "$CEBASE/ce.ld" -e _ce_main \
    $OBJS -o "$CEBASE/build/$NAME.exe"

MAIN=$("$NM" "$CEBASE/build/$NAME.exe" | awk '/[TD] _*ce_main$/{print $1; exit}')
if [ -z "$MAIN" ] || { [ "$MAIN" != "02000000" ] && [ "$MAIN" != "2000000" ]; }; then
    echo "ERROR: ce_main not at image offset 0 (found '$MAIN')"; exit 1
fi

"$OBJCOPY" -O binary "$CEBASE/build/$NAME.exe" "$CEBASE/build/$NAME.bin"

BSS=$("$OBJDUMP" -h "$CEBASE/build/$NAME.exe" | awk '/\.bss/{print $3; exit}')
API=$("$NM" "$CEBASE/build/$NAME.exe" | awk '/[DR] _*ce_api$/{print $1; exit}')
if [ -z "$BSS" ]; then BSS=0; fi
if [ -z "$API" ]; then echo "ERROR: no __ce_api symbol"; exit 1; fi
API_HEX=$(printf '%x' $((16#$API - 16#2000000)))

# kind = 1: the desktop drives CDE itself, so a file manager must never try
# to run it inside a terminal window
"$PY" "$ROOT/build/mkce.py" "$CEBASE/build/$NAME.bin" \
    "$CEBASE/bin/$NAME.ce" "$BSS" "$API_HEX" 1
echo "OK -> extapp/bin/$NAME.ce"
