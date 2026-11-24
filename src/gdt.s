/* gdt.s - GDT / TSS reload helpers.
 *
 * Loading a new GDT does not reload CS: only a far jump does.  Doing it in
 * assembly avoids fighting GCC's syntactic constraints on ljmp.
 */

.section .text

.global _gdt_flush
_gdt_flush:
    movl 4(%esp), %eax          /* &gdtr */
    lgdt (%eax)
    movw $0x10, %ax             /* kernel data selector */
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss
    ljmp $0x08, $1f             /* reload CS from the new code descriptor */
1:  ret

.global _tss_flush
_tss_flush:
    movw $0x28, %ax
    ltr %ax
    ret
