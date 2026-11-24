/* smp_tramp.s - application-processor (AP) startup trampoline.
 *
 * The APs come out of INIT/SIPI in real mode at CS:IP = vector<<12 : 0,
 * so this code is linked at 0x8000 and copied there by smp_init().
 * It switches the AP to 32-bit protected mode, gives it a private stack
 * (slots are handed out atomically so two APs starting at once cannot
 * share one), loads the kernel page directory and calls smp_ap_entry().
 *
 * Layout of the 0x8000 page (all offsets are fixed and patched by smp.c):
 *   0x000  real-mode entry + 32-bit entry
 *   0x0F0  4 dwords of patch data
 *   0x100  GDT (null / code 0x08 / data 0x10)
 *   0x118  GDTR pseudo-descriptor
 */

.set TRAMP_BASE, 0x8000

.section .text
.code16

.global _smp_tramp_start
_smp_tramp_start:
    cli
    xorw %ax, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss

    /* GDTR lives at 0x8118; in 16-bit mode lgdt loads limit:base24.
     * Emitted as raw bytes so the assembler cannot pick a 32-bit form. */
    .byte 0x0F, 0x01, 0x16, 0x18, 0x81      /* lgdt [0x8118] */

    /* CR0.PE = 1 */
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0

    /* far jump 0x08:pm_entry with a 32-bit offset (66 EA off32 sel16) */
    .byte 0x66, 0xEA
    .long pm_entry
    .word 0x08

.code32
pm_entry:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %fs
    movw %ax, %gs
    movw %ax, %ss

    /* atomic slot allocation: ecx = old value of *counter */
    movl 0x80F8, %edx               /* patch: counter address */
    movl $1, %ecx
    lock xaddl %ecx, (%edx)         /* ecx = old, [edx] += 1 */

    /* esp = stack_top - (slot + 1) * 16 KiB */
    movl 0x80FC, %esp               /* patch: AP stack top */
    movl %ecx, %eax
    incl %eax
    shll $14, %eax
    subl %eax, %esp

    /* switch to the kernel address space */
    movl 0x80F4, %eax               /* patch: kernel PD physical */
    movl %eax, %cr3
    movl %cr0, %eax
    orl $0x80000000, %eax
    movl %eax, %cr0

    /* smp_ap_entry(slot) */
    pushl %ecx
    movl 0x80F0, %eax               /* patch: smp_ap_entry address */
    call *%eax

1:  cli
    hlt
    jmp 1b

/* ---- patch area, fixed offsets 0xF0..0xFF ---- */
.org 0xF0
patch_entry:   .long 0      /* 0x80F0: address of smp_ap_entry */
patch_cr3:     .long 0      /* 0x80F4: kernel page directory (physical) */
patch_counter: .long 0      /* 0x80F8: address of the atomic slot counter */
patch_stack:   .long 0      /* 0x80FC: top of the AP stack area */

/* ---- GDT at 0x100 ---- */
.org 0x100
gdt_start:
    .quad 0x0000000000000000            /* 0x00: null */
    .quad 0x00CF9A000000FFFF            /* 0x08: code, base 0, limit 4 GiB */
    .quad 0x00CF92000000FFFF            /* 0x10: data, base 0, limit 4 GiB */
gdt_end:

/* ---- GDTR at 0x110 ---- */
.org 0x118
    .word gdt_end - gdt_start - 1       /* limit */
    .long TRAMP_BASE + 0x100            /* base = 0x8100 */
