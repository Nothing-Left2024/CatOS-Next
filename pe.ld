/* pe.ld - PE/COFF linker script for CatOS on MinGW (Windows)
 * Places everything at physical address 0x200000, then objcopy
 * converts to a flat binary that GRUB loads via the multiboot
 * header (which must be at byte 0 of the flat image).
 *
 * NOTE: mingw gcc emits .rdata/.eh_frame sections that ld would
 * otherwise place BEFORE .text (they would then land at the start
 * of the flat binary and push the multiboot header away).  They are
 * folded into .text here so the multiboot header stays at 0x200000.
 */

ENTRY(_start)

/* PE/COFF prepends underscore to C symbols; alias them for asm */
kernel_main = _kernel_main;

SECTIONS
{
    . = 0x1000000;

    .text : {
        *(.multiboot)
        *(.text)
        *(.rodata*)
        *(.rdata*)
        *(.eh_frame*)
    }

    .data : {
        *(.data*)
    }

    .bss : {
        *(COMMON)
        *(.bss*)
    }

    .reloc : {
        *(.reloc*)
    }

    /* objcopy -O binary emits every loaded section in VMA order and
     * zero-fills the .bss, so the flat file ends right after .reloc.
     * GRUB's multiboot a.out loader allocates the WHOLE file size
     * against [load_addr, load_end_addr), so _load_end must cover the
     * real end of the flat image (else "address is out of range").
     * _bss_end is set equal so bss_end >= load_end holds. */
    _load_end = .;
    _bss_end = _load_end;
}
