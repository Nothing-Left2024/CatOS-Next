#!/bin/sh
# toolchain.sh - locate a working i386 PE/COFF toolchain for the CE apps.
#
# Two host problems this solves:
#
# 1. build_ce.sh / build_tool.sh used to hardcode
#      /f/Tools/MSY32/msys64/mingw32/bin
#    After an MSYS2 update that gcc (16.2.0) exits 1 without printing
#    anything and never writes the object file (cc1 crash), which aborted
#    every build right after "== building hello.ce ==".
#    -> probe candidates with a one-line smoke test, first one that really
#       produces an object wins.  Override with TOOLCHAIN_BIN=/path/bin.
#
# 2. Windows gcc needs a writable TMP/TEMP.  When the build scripts are
#    launched from a shell whose TMP/TEMP/TMPDIR are empty, mingw gcc
#    falls back to C:\Windows and dies with
#      "Cannot create temporary file in C:\Windows\: Permission denied"
#    -> point them at a directory inside the project.
#
# Usage:  . "$(dirname "$0")/toolchain.sh"

_catos_tmp="${CEBASE:-.}/build/tmp"
mkdir -p "$_catos_tmp" 2>/dev/null
if [ -d "$_catos_tmp" ] && [ -w "$_catos_tmp" ]; then
    TMPDIR="$_catos_tmp"; TMP="$_catos_tmp"; TEMP="$_catos_tmp"
    export TMPDIR TMP TEMP
fi

_tc_dir_works() {
    _d="$1"
    _g=""
    for _c in gcc gcc.exe; do
        if [ -x "$_d/$_c" ]; then _g="$_d/$_c"; break; fi
    done
    [ -n "$_g" ] || return 1
    _td="$_catos_tmp/tc_$$"
    mkdir -p "$_td" 2>/dev/null || return 1
    printf 'int f(void){return 0;}\n' > "$_td/t.c" 2>/dev/null || { rm -rf "$_td" 2>/dev/null; return 1; }
    if "$_g" -m32 -c "$_td/t.c" -o "$_td/t.o" >/dev/null 2>&1 && [ -s "$_td/t.o" ]; then
        rm -rf "$_td" 2>/dev/null
        return 0
    fi
    rm -rf "$_td" 2>/dev/null
    return 1
}

_catos_tc_cache="$_catos_tmp/toolchain.dir"

resolve_toolchain() {
    if [ -n "$TOOLCHAIN_BIN" ]; then
        if _tc_dir_works "$TOOLCHAIN_BIN"; then echo "$TOOLCHAIN_BIN"; return 0; fi
        echo "toolchain: TOOLCHAIN_BIN=$TOOLCHAIN_BIN cannot compile -m32" >&2
        return 1
    fi
    # the smoke test costs ~1s; build.sh calls this once per CE app, so
    # remember the winner for the rest of the build
    if [ -s "$_catos_tc_cache" ]; then
        read -r _cached < "$_catos_tc_cache"
        if [ -n "$_cached" ] && { [ -x "$_cached/gcc" ] || [ -x "$_cached/gcc.exe" ]; }; then
            echo "$_cached"; return 0
        fi
    fi
    for _d in /f/Tools/MSY32/msys64/mingw32/bin \
              /l/mingw64/mingw64/bin \
              /c/msys64/mingw32/bin \
              /d/msys64/mingw32/bin; do
        if _tc_dir_works "$_d"; then
            echo "$_d" > "$_catos_tc_cache" 2>/dev/null
            echo "$_d"; return 0
        fi
    done
    return 1
}
