#!/usr/bin/env python3
"""gen_builtin.py - embed the CE apps and developer docs into the kernel.

Reads extapp/bin/*.ce and extapp/docs/*.txt and emits
src/builtin_apps.inc: C arrays + a builtin_files[] table.  The kernel
compiles this in and ce_install_builtins() copies the files onto the
FAT32 volume (/bin, /appdevelop) after format or at boot.
"""
import os
import subprocess
import sys

ROOT = r"I:\Files\CatOS-grub"
OUT = os.path.join(ROOT, "src", "builtin_apps.inc")

FILES = [
    ("/bin/hello.ce",    os.path.join(ROOT, "extapp", "bin", "hello.ce")),
    ("/bin/calc.ce",     os.path.join(ROOT, "extapp", "bin", "calc.ce")),
    ("/bin/sysinfo.ce",  os.path.join(ROOT, "extapp", "bin", "sysinfo.ce")),
    ("/bin/syscall_probe.ce", os.path.join(ROOT, "extapp", "bin", "syscall_probe.ce")),
    ("/bin/lxhello.elf", os.path.join(ROOT, "build", "hello_linux.elf")),
    ("/bin/lxtest_file.elf", os.path.join(ROOT, "build", "lxtest_file.elf")),
    ("/bin/lxhello64.elf", os.path.join(ROOT, "build", "lxhello64.elf")),
    ("/bin/lxgcc64.elf", os.path.join(ROOT, "build", "lxgcc64.elf")),
    ("/bin/lxpie64.elf", os.path.join(ROOT, "build", "lxpie64.elf")),
    ("/bin/lxgccpie64.elf", os.path.join(ROOT, "build", "lxgccpie64.elf")),
    ("/bin/lxfile64.elf", os.path.join(ROOT, "build", "lxfile64.elf")),
    ("/bin/demo.ce",     os.path.join(ROOT, "extapp", "bin", "demo.ce")),
    ("/bin/curl.ce",     os.path.join(ROOT, "extapp", "bin", "curl.ce")),
    ("/bin/netinfo.ce",  os.path.join(ROOT, "extapp", "bin", "netinfo.ce")),
    ("/bin/add.ce",      os.path.join(ROOT, "extapp", "bin", "add.ce")),
    ("/bin/execdemo.ce", os.path.join(ROOT, "extapp", "bin", "execdemo.ce")),
    ("/bin/middle.ce",   os.path.join(ROOT, "extapp", "bin", "middle.ce")),
    ("/bin/nestdemo.ce", os.path.join(ROOT, "extapp", "bin", "nestdemo.ce")),
    ("/bin/bigwrite.ce", os.path.join(ROOT, "extapp", "bin", "bigwrite.ce")),
    ("/bin/stacktest.ce",os.path.join(ROOT, "extapp", "bin", "stacktest.ce")),
    ("/bin/cde_demo.ce", os.path.join(ROOT, "extapp", "bin", "cde_demo.ce")),
    ("/bin/gfxdemo.ce",  os.path.join(ROOT, "extapp", "bin", "gfxdemo.ce")),
    ("/bin/snake.ce",    os.path.join(ROOT, "extapp", "bin", "snake.ce")),
    ("/bin/crashtest.ce",os.path.join(ROOT, "extapp", "bin", "crashtest.ce")),
    ("/bin/spin.ce",     os.path.join(ROOT, "extapp", "bin", "spin.ce")),
    ("/bin/exitcode.ce", os.path.join(ROOT, "extapp", "bin", "exitcode.ce")),
    ("/bin/win_demo.ce", os.path.join(ROOT, "extapp", "bin", "win_demo.ce")),
    ("/bin/fontset.ce",  os.path.join(ROOT, "extapp", "bin", "fontset.ce")),
    ("/bin/desktop.ce",  os.path.join(ROOT, "extapp", "bin", "desktop.ce")),
    ("/bin/iptest_ce.ce",os.path.join(ROOT, "extapp", "bin", "iptest_ce.ce")),
    ("/bin/stackguard.ce",os.path.join(ROOT, "extapp", "bin", "stackguard.ce")),
    ("/bin/forktest.ce", os.path.join(ROOT, "extapp", "bin", "forktest.ce")),
    ("/bin/cdeclose.ce", os.path.join(ROOT, "extapp", "bin", "cdeclose.ce")),
    ("/bin/cmosdrv.ce", os.path.join(ROOT, "extapp", "bin", "cmosdrv.ce")),
    # Self-contained audio player: brings its own Intel HDA and ES1371
    # drivers plus a WAV/MP3 decoder, so the kernel needs no sound support.
    # Sources live in extapp/playdrv and are built on demand (see
    # ensure_play_ce below) because *.ce is gitignored.
    ("/bin/play.ce",    os.path.join(ROOT, "extapp", "bin", "play.ce")),
    ("/bin/threadtest.ce", os.path.join(ROOT, "extapp", "bin", "threadtest.ce")),
    ("/bin/sensordrv.ce", os.path.join(ROOT, "extapp", "bin", "sensordrv.ce")),
    ("/bin/sh.ce",       os.path.join(ROOT, "extapp", "bin", "sh.ce")),
    ("/bin/mmtest.ce",   os.path.join(ROOT, "extapp", "bin", "mmtest.ce")),
    ("/bin/nasm.ce",     os.path.join(ROOT, "extapp", "bin", "nasm.ce")),
    ("/bin/gcc.ce",      os.path.join(ROOT, "extapp", "bin", "gcc.ce")),
    ("/bin/ld.ce",       os.path.join(ROOT, "extapp", "bin", "ld.ce")),
    ("/appdevelop/API.TXT",      os.path.join(ROOT, "extapp", "docs", "API.txt")),
    ("/appdevelop/CEFORMAT.TXT", os.path.join(ROOT, "extapp", "docs", "CEFORMAT.txt")),
    ("/appdevelop/README.TXT",   os.path.join(ROOT, "extapp", "docs", "README.TXT")),
    ("/appdevelop/HELLO.C",      os.path.join(ROOT, "extapp", "docs", "HELLO.C")),
    ("/appdevelop/TEMPLATE.C",   os.path.join(ROOT, "extapp", "docs", "TEMPLATE.C")),
]

def c_ident(path):
    ident = "blt"
    for ch in path:
        if ch.isalnum():
            ident += ch
        else:
            ident += "_"
    return ident

def fnv1a(data):
    """32-bit FNV-1a: cheap content fingerprint for the version file."""
    h = 0x811C9DC5
    for b in data:
        h = ((h ^ b) * 0x01000193) & 0xFFFFFFFF
    return h

def ensure_play_ce():
    """play.ce is a build product (*.ce is gitignored), so a fresh clone has
    no extapp/bin/play.ce.  Compile it from extapp/playdrv instead of failing
    the whole ISO build."""
    out = os.path.join(ROOT, "extapp", "bin", "play.ce")
    if os.path.exists(out):
        return
    script = os.path.join(ROOT, "extapp", "playdrv", "build.sh")
    if not os.path.exists(script):
        return
    print("gen_builtin: building extapp/bin/play.ce ...")
    rc = subprocess.call(["sh", script])
    if rc != 0 or not os.path.exists(out):
        print("ERROR: could not build extapp/bin/play.ce", file=sys.stderr)
        sys.exit(1)


def ensure_lxelf():
    """Generate the static i386 Linux-ABI ELF test fixtures if absent."""
    for script, out in (
        ("build/gen_lxhello.py", "build/hello_linux.elf"),
        ("build/gen_lxfs.py", "build/lxtest_file.elf"),
        ("build/gen_lxhello64.py", "build/lxhello64.elf"),
        ("build/gen_lxgcc64.py", "build/lxgcc64.elf"),
        ("build/gen_lxpie64.py", "build/lxpie64.elf"),
        ("build/gen_lxgccpie64.py", "build/lxgccpie64.elf"),
        ("build/gen_lxfile64.py", "build/lxfile64.elf"),
    ):
        if os.path.exists(os.path.join(ROOT, out)):
            continue
        rc = subprocess.call([sys.executable, os.path.join(ROOT, script)])
        if rc != 0 or not os.path.exists(os.path.join(ROOT, out)):
            print("ERROR: could not generate " + out, file=sys.stderr)
            sys.exit(1)


def main():
    ensure_play_ce()
    ensure_lxelf()
    blobs = []
    for path, src in FILES:
        if not os.path.exists(src):
            print("ERROR: missing " + src, file=sys.stderr)
            sys.exit(1)
        with open(src, "rb") as fh:
            data = fh.read()
        blobs.append((path, data))

    lines = []
    lines.append("/* auto-generated by build/gen_builtin.py - do not edit */")
    lines.append("#include <stdint.h>")
    for path, data in blobs:
        ident = c_ident(path)
        lines.append("static const unsigned char %s[] = {" % ident)
        for i in range(0, len(data), 16):
            chunk = data[i:i + 16]
            lines.append("    " + ",".join("0x%02x" % b for b in chunk) + ",")
        lines.append("};")
    lines.append("")
    lines.append("typedef struct { const char *path; const unsigned char *data;")
    lines.append("                 unsigned int len; uint32_t hash; } builtin_file_t;")
    lines.append("static const builtin_file_t builtin_files[] = {")
    for path, data in blobs:
        ident = c_ident(path)
        lines.append('    {"%s", %s, %d, 0x%08xu},' % (path, ident, len(data), fnv1a(data)))
    lines.append("};")
    lines.append("")
    # The version file ce_install_builtins() keeps on the FAT volume.  Its
    # contents are byte-identical to what the kernel ships, so the boot path
    # can compare the whole string and skip every write when nothing changed.
    lines.append("static const char builtin_manifest[] =")
    for path, data in blobs:
        lines.append('    "%s %d %08x\\n"' % (path, len(data), fnv1a(data)))
    lines.append("    ;")
    with open(OUT, "w") as fh:
        fh.write("\n".join(lines) + "\n")
    print("OK -> src/builtin_apps.inc (%d files, manifest %d bytes)"
          % (len(blobs), len("".join("%s %d %08x\n" % (p, len(d), fnv1a(d))
                                     for p, d in blobs))))

if __name__ == "__main__":
    main()
