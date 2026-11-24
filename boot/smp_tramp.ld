/* smp_tramp.ld - keep the AP trampoline a single flat blob based at 0x8000.
 * Everything the CPU does not need at runtime (PE headers, rdata/idata)
 * is dropped so objcopy -O binary yields exactly 0x120 bytes.
 */
SECTIONS {
  . = 0x8000;
  .text : { *(.text) *(.data) }
  /DISCARD/ : { *(.rdata) *(.idata) *(.reloc) *(.bss) *(.comment) }
}
