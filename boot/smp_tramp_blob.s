/* smp_tramp_blob.s - embed the flat AP trampoline image in the kernel.
 * build/smp_tramp.bin is produced by build.sh from boot/smp_tramp.s
 * (linked at 0x8000) and copied to 0x8000 at runtime by smp_init().
 *
 * The i386-pe toolchain prefixes C symbols with an underscore, so both
 * spellings are exported: C code sees smp_tramp_blob as _smp_tramp_blob.
 */
.section .rodata
.global _smp_tramp_blob
.global _smp_tramp_blob_end
.global smp_tramp_blob
.global smp_tramp_blob_end
_smp_tramp_blob:
smp_tramp_blob:
    .incbin "build/smp_tramp.bin"
_smp_tramp_blob_end:
smp_tramp_blob_end:
