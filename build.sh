#!/bin/sh
# build.sh - build CatOS on Windows MinGW (no make required)
#
#   sh build.sh          -> build/kernel.bin + catos.iso
#   sh build.sh kernel   -> build/kernel.bin only
#   sh build.sh iso      -> kernel.bin + catos.iso
#
# ISO: if grub-mkrescue + xorriso are available they are used (standard
# GRUB ISO); otherwise a built-in Python generator makes a minimal
# ISO9660 image with the El Torito no-emulation boot sector from
# boot/bootsec.s (no external tools needed).
#
# Run the result with:
#   qemu-system-i386 -kernel build/kernel.bin -m 256
#   qemu-system-i386 -cdrom catos.iso -m 256
set -e

# Windows gcc needs a writable TMP/TEMP for its intermediate files.  Some
# parent shells start us with TMP/TEMP/TMPDIR empty, which makes mingw gcc
# fall back to C:\Windows and die with
#   "Cannot create temporary file in C:\Windows\: Permission denied".
# Keep the temp files inside the project so the build never depends on the
# caller's environment.
BUILD_TMP="$( (pwd -W 2>/dev/null || pwd) )/build/tmp"
mkdir -p "$BUILD_TMP"
TMPDIR="$BUILD_TMP"; TMP="$BUILD_TMP"; TEMP="$BUILD_TMP"
export TMPDIR TMP TEMP

# Resolve the host i386 PE toolchain the same way the CE-app builds do.
# Hardcoding `gcc/ld/objcopy` off PATH was fragile: a shell whose PATH does
# not include the MinGW bin dir, or whose first `gcc` is a broken -m32 build
# (the F: MSYS2 gcc 16.2.0 cc1 crash documented in GCC_CRASH_FIX_NOTES.md),
# made the whole build fail with a bare "gcc: command not found" or a silent
# empty .o.  resolve_toolchain() smoke-tests -m32, honours TOOLCHAIN_BIN,
# and caches the winner, so build.sh works regardless of the caller's PATH.
CEBASE="$( (pwd -W 2>/dev/null || pwd) )"
. "$CEBASE/extapp/toolchain.sh"
TC_BIN="$(resolve_toolchain || true)"
if [ -n "$TC_BIN" ]; then
    CC="$TC_BIN/gcc"
    LD="$TC_BIN/ld"
    OBJCOPY="$TC_BIN/objcopy"
    # Helper scripts (gen_ksym.py -> nm, and any objdump/nm use) still call
    # the tools by bare name.  Put the resolved bin dir first on PATH so a
    # stripped caller PATH cannot leave those subprocesses broken (which
    # silently produced an empty ksym table and an unusable kernel.bin).
    PATH="$TC_BIN:$PATH"
    export PATH
else
    echo "ERROR: no working i386 PE toolchain found (set TOOLCHAIN_BIN=/path/bin)" >&2
    exit 1
fi
CFLAGS="-m32 -ffreestanding -fno-pic -fno-stack-protector -mno-red-zone -mno-sse -mno-sse2 -mno-mmx -mno-3dnow -mno-80387 -Wall -O2 -std=c99 -Iinclude"

# find a working python (needed for the built-in ISO generator and for
# embedding the CE apps into the kernel image)
PY=""
if [ -n "$PYTHON" ] && command -v "$PYTHON" >/dev/null 2>&1; then
    PY="$PYTHON"
fi
if [ -z "$PY" ] && [ -x /f/Tools/Python312/python.exe ]; then
    PY=/f/Tools/Python312/python.exe
fi
if [ -z "$PY" ]; then
    for c in python3 py python; do
        if command -v "$c" >/dev/null 2>&1; then PY="$c"; break; fi
    done
fi

mkdir -p build

echo "== building CE apps (extapp) =="
# Only rebuild an app when its source, ce_abi.h or cde.h changed.  Each
# build_ce.sh run costs ~0.5s (gcc + ld + objcopy + the Python header
# wrapper), so unconditionally rebuilding 27 apps dominated the whole build.
apps_built=0
for app in hello calc sysinfo demo curl netinfo add execdemo middle nestdemo bigwrite stacktest cde_demo gfxdemo snake crashtest spin exitcode win_demo iptest_ce stackguard forktest cdeclose cmosdrv threadtest sensordrv sh; do
    src="extapp/$app.c"; ce="extapp/bin/$app.ce"
    if [ -f "$ce" ] && [ ! "$src" -nt "$ce" ] &&        [ ! extapp/ce_abi.h -nt "$ce" ] && [ ! include/cde.h -nt "$ce" ]; then
        continue
    fi
    sh extapp/build_ce.sh "$app.c" && apps_built=$((apps_built+1))
done
echo "   ($apps_built rebuilt, rest up to date)"
# the desktop shell is six modules sharing desktop.h, not one file
sh extapp/build_desktop.sh
echo "== building in-guest toolchain (nasm/gcc/ld) =="
# tool/*.c changes rarely.  SKIP_TOOL=1 reuses the existing bin/tool.ce
# (and its nasm/gcc/ld copies) when only the kernel sources changed, which
# saves a full rebuild of the in-guest toolchain.
if [ -n "$SKIP_TOOL" ] && [ -f extapp/bin/tool.ce ]; then
    echo "   skipped (SKIP_TOOL=1, extapp/bin/tool.ce kept)"
else
    sh extapp/build_tool.sh
fi

echo "== generating built-in app blobs =="
# Only regenerate when an app or a bundled doc is newer than the blob
# source: regenerating rewrites a multi-megabyte C file, which forces a
# full recompile of builtin_apps.c on every build (that alone cost ~10s).
need_gen=0
if [ ! -f src/builtin_apps.c ]; then
    need_gen=1
else
    newest_app=$(ls -t extapp/bin/*.ce extapp/docs/* 2>/dev/null | head -1)
    if [ -z "$newest_app" ] || [ ! -f build/.appgen ] || [ "$newest_app" -nt build/.appgen ]; then
        need_gen=1
    fi
fi
if [ "$need_gen" = 1 ]; then
    if [ -n "$PY" ]; then
        "$PY" build/gen_builtin.py && touch -r src/builtin_apps.inc build/.appgen
    else
        echo "ERROR: no python found for gen_builtin.py" >&2
        exit 1
    fi
else
    echo "   (app blobs up to date)"
fi

# The fault-backtrace table is regenerated from the linked kernel; a stub
# keeps the very first build (before any kernel.pe exists) compilable.
if [ ! -f src/ksym_tab.inc ]; then
    printf '/* placeholder - build.sh regenerates this */\nstatic const ksym_ent_t ksym_tab[] = { { 0x00000000u, "" }, };\nstatic const int ksym_count = 1;\n' > src/ksym_tab.inc
fi

echo "== compiling boot.s =="
$CC -m32 -c boot/boot.s -o build/boot.o

echo "== compiling idt.s (interrupt stubs) =="
$CC -m32 -c src/idt.s -o build/idt_stub.o

echo "== compiling gdt.s / syscall.s (ring-3 helpers) =="
$CC -m32 -c src/gdt.s -o build/gdt_stub.o
$CC -m32 -c src/syscall.s -o build/syscall_stub.o

echo "== compiling bootsec.s (El Torito boot sector) =="
$CC -m32 -c boot/bootsec.s -o build/bootsec.o
$OBJCOPY -O binary -j .text build/bootsec.o build/bootsec.bin

# Hard-disk boot chain (used by the installer and build/inject_hddboot.py):
#   stage1.s -> 512-byte MBR, reads stage2 from LBA 1
#   stage2.s -> ATA PIO loader, pulls kernel.bin to 0x01000000 in protected
#               mode and jumps to the multiboot entry_addr
echo "== building hard-disk boot chain (stage1 + stage2) =="
$CC -m32 -c boot/stage1.s -o build/stage1.o
$OBJCOPY -O binary -j .text build/stage1.o build/stage1.bin
$CC -m32 -c boot/stage2.s -o build/stage2.o
$OBJCOPY -O binary -j .text build/stage2.o build/stage2.bin
# Embed both stages into the kernel so `install` can write a bootable disk.
echo "== embedding boot chain (src/bootblob.inc) =="
python build/gen_bootblob.py build/stage1.bin build/stage2.bin src/bootblob.inc

# AP trampoline: assembled, linked flat at 0x8000, then embedded in the
# kernel image so smp_init() can copy it to 0x8000 (see src/smp.c).
echo "== building AP trampoline (0x8000) =="
$CC -m32 -c boot/smp_tramp.s -o build/smp_tramp.o
$LD -m i386pe -T boot/smp_tramp.ld -o build/smp_tramp.pe build/smp_tramp.o 2>/dev/null
$OBJCOPY -O binary build/smp_tramp.pe build/smp_tramp.bin
$CC -m32 -c boot/smp_tramp_blob.s -o build/smp_tramp_blob.o

# Incremental + parallel compile (plan step L1.3 / milestone A1).
#   default : recompile only files whose .c or any include/*.h is newer
#   FULL=1  : rebuild everything
# Objects are independent, so they all compile at once; each writes its own
# log and the first failing one is reported at the end.
SRCS="src/kernel.c src/vga.c src/keyboard.c src/rtc.c src/shell.c src/fs.c src/devfs.c src/ata.c src/atapi.c src/fat.c src/iso.c src/vfs.c src/ce.c src/net.c src/builtin_apps.c src/idt.c src/bsod.c src/gdt.c src/paging.c src/proc.c src/job.c src/sync.c src/ipc.c src/auth.c src/klog.c src/fsck.c src/recovery.c src/sysmode.c src/journal.c src/bootsplash.c src/bootselect.c src/bootmode.c src/ttf.c src/hpet.c src/driver.c src/perm.c src/syscall.c src/gfx_font.c src/mouse.c src/cde.c src/mm.c src/ksym.c src/pci.c src/ahci.c src/block.c src/part.c src/hwinfo.c src/smp.c src/usb.c src/vol.c src/install.c src/gfx.c"

needs_build() {
    src="$1"; obj="$2"
    [ "$FULL" = "1" ] && return 0
    [ ! -f "$obj" ] && return 0
    [ "$src" -nt "$obj" ] && return 0
    for h in include/*.h; do
        [ "$h" -nt "$obj" ] && return 0
    done
    # generated data files only affect the one source that includes them;
    # a blanket src/*.inc check rebuilt all 51 objects on every app change
    case "$src" in
        src/builtin_apps.c) [ src/builtin_apps.inc -nt "$obj" ] && return 0 ;;
        src/ksym.c)         [ src/ksym_tab.inc   -nt "$obj" ] && return 0 ;;
    esac
    return 1
}

if [ -z "$LINK_ONLY" ]; then
    FULL=${FULL:-0}
    mkdir -p build/logs
    todo=""
    skipped=0
    for src in $SRCS; do
        obj="build/$(basename $src .c).o"
        if needs_build "$src" "$obj"; then todo="$todo $src"; else skipped=$((skipped+1)); fi
    done

    if [ -n "$todo" ]; then
        n=$(echo $todo | wc -w)
        echo "== compiling $n file(s) in parallel ($skipped up to date) =="
        pids=""
        for src in $todo; do
            obj="build/$(basename $src .c).o"
            log="build/logs/$(basename $src .c).log"
            # gfx.c keeps -O0: its per-pixel loops miscompile at -O2.
            if [ "$src" = "src/gfx.c" ]; then
                ( $CC ${CFLAGS/-O2/-O0} -c $src -o $obj > "$log" 2>&1 ) &
            else
                ( $CC $CFLAGS -c $src -o $obj > "$log" 2>&1 ) &
            fi
            pids="$pids $!"
        done
        fail=0
        for pid in $pids; do wait $pid || fail=1; done
        if [ $fail -ne 0 ]; then
            echo "!! compile failed:"
            for f in build/logs/*.log; do
                if grep -q "error:" "$f" 2>/dev/null; then
                    echo "--- $f"; grep "error:" "$f" | head -3
                fi
            done
            exit 1
        fi
    else
        echo "== all object files up to date =="
    fi
else
    echo "== LINK_ONLY=1: reusing existing object files =="
fi

echo "== linking (PE/COFF) =="
# NOTE: ld warns "section below image base" because our segments sit at
# 0x100000 (the i386 kernel load address) while PE's default image base
# is 0x400000.  Harmless: we only objcopy the flat image below.
# Do NOT add --image-base 0x100000: it makes objcopy emit a 1 MB zero
# gap at the start of kernel.bin, which breaks the multiboot image.
LINK_OBJS="build/boot.o build/idt_stub.o build/gdt_stub.o build/syscall_stub.o build/idt.o build/bsod.o build/gdt.o build/kernel.o build/vga.o build/keyboard.o build/rtc.o build/shell.o build/fs.o build/devfs.o build/ata.o build/atapi.o build/fat.o build/iso.o build/vfs.o build/ce.o build/net.o build/builtin_apps.o build/gfx.o build/gfx_font.o build/mouse.o build/cde.o build/mm.o build/ksym.o build/paging.o build/proc.o build/job.o build/sync.o build/ipc.o build/auth.o build/klog.o build/fsck.o build/recovery.o build/sysmode.o build/journal.o build/bootsplash.o build/bootselect.o build/bootmode.o build/ttf.o build/hpet.o build/driver.o build/perm.o build/syscall.o build/pci.o build/ahci.o build/block.o build/part.o build/hwinfo.o build/smp.o build/usb.o build/vol.o build/install.o build/smp_tramp_blob.o"
$LD -m i386pe -T pe.ld -o build/kernel.pe $LINK_OBJS

# Regenerate the fault-backtrace symbol table from the linked image and
# relink once so the table matches this exact kernel.
if [ -n "$PY" ]; then
    cp -f src/ksym_tab.inc build/ksym_prev.inc 2>/dev/null || true
    "$PY" build/gen_ksym.py build/kernel.pe src/ksym_tab.inc
    if ! cmp -s src/ksym_tab.inc build/ksym_prev.inc; then
        echo "== recompiling ksym.c with the fresh table =="
        $CC $CFLAGS -c src/ksym.c -o build/ksym.o
        $LD -m i386pe -T pe.ld -o build/kernel.pe $LINK_OBJS
    else
        echo "   (symbol table unchanged, skipping relink)"
    fi
fi

echo "== extracting flat binary =="
$OBJCOPY -O binary build/kernel.pe build/kernel.bin
echo "OK -> build/kernel.bin"

build_iso() {
    echo "== building catos.iso =="
    # patch_work_iso.py appends kernel.bin to the proven bootable GRUB
    # template build/catos_work.iso.  make_iso.py (sgd_eltorito.img)
    # produces an incomplete GRUB core image -> rescue mode, so it is
    # not used here.
    if [ -n "$PY" ]; then
        echo "using patch_work_iso.py (proven GRUB template)"
        "$PY" build/patch_work_iso.py
    else
        echo "ERROR: no python found. Set PYTHON=/path/to/python.exe or install python." >&2
        exit 1
    fi
    # Phase 18: tell the kernel which boot flow to use, and produce a
    # developer ISO that skips the setup/chooser screens so the regression
    # tests still land straight in a shell.  Both edits are same-length
    # byte substitutions inside grub.cfg (see build/patch_grub_mode.py).
    "$PY" build/patch_grub_mode.py catos.iso release
    cp catos.iso dev.iso
    "$PY" build/patch_grub_mode.py dev.iso dev
    echo "OK -> catos.iso (release) + dev.iso (tests)"
}

case "$1" in
    kernel) : ;;
    iso)     build_iso ;;
    *)       build_iso ;;
esac
