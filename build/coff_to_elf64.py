#!/usr/bin/env python3
"""coff_to_elf64.py - turn a freestanding pe-x86-64 .o into a static ELF64 ET_EXEC.

Lets us compile real x86-64 C with the host MinGW gcc (which only emits
PE/COFF, never ELF) and feed the resulting code to CatOS's ELF64 loader.
Handles .text/.rdata/.data/.bss sections and IMAGE_REL_AMD64_REL32 (rip-relative
32-bit) relocations, which is all freestanding Linux-ABI syscall code uses.
"""
import os, struct, sys

HERE = os.path.dirname(os.path.abspath(__file__))

# IMAGE_REL_AMD64_*
REL_ADDR32NB = 3
REL_REL32    = 4
REL_ADDR64   = 1


def align(n, a):
    return (n + a - 1) & ~(a - 1)


def convert(obj_path, elf_path, base=0x00400000, pie=False):
    raw = open(obj_path, "rb").read()
    if raw[:2] != b"\x4d\x5a":  # 'MZ' -> PE/COFF object starts with COFF header
        # .o files begin directly with the COFF file header (no MZ)
        pass
    machine, nsec, ts, ptr_sym, nsym, opt_size, chars = struct.unpack_from("<HHIIIHH", raw, 0)
    assert machine == 0x8664, "expected AMD64 COFF (0x8664), got %#x" % machine
    assert opt_size == 0, "expected .obj (no optional header)"
    sec_off = 20
    secs = []
    for i in range(nsec):
        (name, vsize, vaddr, size, rawptr, relptr, lineptr, nrel, nline, flags) = \
            struct.unpack_from("<8sIIIIIIHHI", raw, sec_off + i * 40)
        nm = name.split(b"\0")[0].decode("latin1")
        secs.append(dict(name=nm, vsize=vsize, vaddr=vaddr, size=size,
                         rawptr=rawptr, relptr=relptr, nrel=nrel, flags=flags,
                         data=raw[rawptr:rawptr + size] if rawptr else b""))

    # Symbol table for relocation symbol names / section numbers.
    syms = []
    strtab = raw[ptr_sym + nsym * 18:]
    for i in range(nsym):
        nm, val, secnum, typ, sclass, naux = struct.unpack_from("<8sIhHBB", raw, ptr_sym + i * 18)
        if nm[:4] == b"\0\0\0\0":
            off = struct.unpack_from("<I", nm, 4)[0]
            end = strtab.find(b"\0", off)
            name = strtab[off:end].decode("latin1")
        else:
            name = nm.split(b"\0")[0].decode("latin1")
        syms.append(dict(name=name, val=val, secnum=secnum))

    def sec(name):
        for s in secs:
            if s["name"] == name:
                return s
        return None

    text = sec(".text")
    rdata = sec(".rdata")
    data = sec(".data")
    assert text is not None, "no .text section"

    # Build one contiguous PT_LOAD from base: .text, then .rdata, then .data.
    layout = []
    off = 0
    for s in (text, rdata, data):
        if s is None or s["size"] == 0:
            continue
        layout.append((s, off))
        off += s["size"]
    total = off
    blob = bytearray(total)
    for s, o in layout:
        blob[o:o + s["size"]] = s["data"]
    ehsize, phentsize = 64, 56
    phnum = 2 if pie else 1
    phoff = ehsize
    load_off = align(phoff + phentsize * phnum, 16)
    # For PIE, virtual addresses are relative (load bias added by the kernel).
    vbase = 0 if pie else base

    # ELF entry is the _start symbol, not necessarily .text's first byte
    # (gcc may place helper functions ahead of _start).
    start_sym = next((s for s in syms if s["name"] == "_start" and s["secnum"] > 0), None)
    assert start_sym is not None, "no _start symbol"
    text_off = next(lo for ss, lo in layout if ss is text)
    entry_va = vbase + load_off + text_off + start_sym["val"]

    def section_offset(sym):
        if sym["secnum"] > 0:
            target = secs[sym["secnum"] - 1]
        else:
            target = sec(sym["name"])
            assert target is not None, "external symbol " + sym["name"]
        return next(lo for ss, lo in layout if ss is target) + sym["val"]

    # Apply relocations.  IMAGE_REL_AMD64_REL32 is relative to the byte after
    # the 4-byte field: S + A - (P + 4), with A = current field value (0 here)
    # and is bias-independent.  IMAGE_REL_AMD64_ADDR64 is an absolute pointer:
    # in PIE mode we emit R_X86_64_RELATIVE instead of resolving it statically.
    relas = []
    for s, o in layout:
        for r in range(s["nrel"]):
            vaddr, symidx, rtype = struct.unpack_from("<IIH", raw, s["relptr"] + r * 10)
            sym = syms[symidx]
            tgt_off = section_offset(sym)
            if rtype == REL_REL32:
                S = vbase + load_off + tgt_off
                P = vbase + load_off + o + vaddr
                A = struct.unpack_from("<i", blob, o + vaddr)[0]
                val = (S + A - (P + 4)) & 0xFFFFFFFF
                struct.pack_into("<I", blob, o + vaddr, val)
            elif rtype == REL_ADDR64:
                if pie:
                    relas.append(struct.pack("<QQq", load_off + o + vaddr, 8,
                                             load_off + tgt_off))
                    struct.pack_into("<Q", blob, o + vaddr, 0)
                else:
                    struct.pack_into("<Q", blob, o + vaddr,
                                     (vbase + load_off + tgt_off) & 0xFFFFFFFFFFFFFFFF)
            else:
                raise RuntimeError("unhandled COFF reloc type %d for %s" % (rtype, sym["name"]))

    if pie:
        # Append .rela.dyn and .dynamic inside the single PT_LOAD.
        blob += b"\0" * (align(len(blob), 8) - len(blob))
        rela_off = len(blob)
        for e in relas:
            blob += e
        blob += b"\0" * (align(len(blob), 8) - len(blob))
        dyn_off = len(blob)
        dyn = [(7, load_off + rela_off), (8, len(relas) * 24), (9, 24), (0, 0)]
        for tag, val in dyn:
            blob += struct.pack("<qQ", tag, val)
        total = len(blob)

    pad = b"\0" * (load_off - (ehsize + phentsize * phnum))
    ident = b"\x7fELF" + bytes([2, 1, 1, 0]) + bytes(8)
    eh = struct.pack("<16sHHIQQQIHHHHHH", ident, 3 if pie else 2, 62, 1,
                     entry_va, phoff, 0, 0,
                     ehsize, phentsize, phnum, 0, 0, 0)
    ph = struct.pack("<IIQQQQQQ", 1, 5, load_off,
                     vbase + load_off, vbase + load_off,
                     total, total, 0x1000)
    out = eh + ph
    if pie:
        out += struct.pack("<IIQQQQQQ", 2, 6, load_off + dyn_off,
                           load_off + dyn_off, load_off + dyn_off,
                           len(dyn) * 16, len(dyn) * 16, 8)
    out += pad + bytes(blob)
    open(elf_path, "wb").write(out)
    print("OK -> %s (%d bytes, %s, entry=%#x, %d sections, %d RELATIVE relocs)" %
          (elf_path, len(out), "ET_DYN" if pie else "ET_EXEC",
           entry_va, len(layout), len(relas)))


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print("usage: coff_to_elf64.py [--pie] <in.o> <out.elf>")
        sys.exit(1)
    args = sys.argv[1:]
    pie = "--pie" in args
    args = [a for a in args if a != "--pie"]
    convert(args[0], args[1], pie=pie)
