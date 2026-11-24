ENTRY(ce_main)
SECTIONS
{
    . = 0x2000000;   /* CE_LOAD_BASE: absolute references inside the
                        image must match the load address, otherwise
                        string/API-table accesses hit wrong memory */
    .text : ALIGN(4) { *(.text.ce_entry) *(.text*) }
    .rodata : ALIGN(4) { *(.rodata*) }
    .data : ALIGN(4) { *(.data*) }
    .ce_api : ALIGN(4) { *(.ce_api) }
    .bss : ALIGN(4) { *(.bss*) }
    /* PE emits a .reloc section; it must NOT be copied into the flat
     * image.  Keeping it would place the bss VMA inside the image while
     * the loader zeroes a separate region after the image, leaving the
     * two layouts mismatched.  Discarding it makes image_size end exactly
     * where .bss starts, matching memz(CE_LOAD_BASE + img, bss). */
    /DISCARD/ : { *(.reloc*) }
}
