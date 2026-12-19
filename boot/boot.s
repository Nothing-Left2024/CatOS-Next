/* boot.s - Multiboot header + kernel entry point
 * We are loaded by GRUB in 32-bit protected mode, paging disabled.
 * FLAGS bit 16 (AOUT) is required: the flat binary has no ELF headers,
 * so the loader needs the explicit load/entry addresses below.
 */
.set MAGIC,    0x1BADB002
.set FLAGS,    0x00000003 | 0x00010000  /* ALIGN=1 | MEMINFO=2 | AOUT=0x10000 */
.set CHECKSUM, -(MAGIC + FLAGS)

.section .multiboot
.align 4
.long MAGIC
.long FLAGS
.long CHECKSUM
.long 0x1000000      /* header_addr (== load_addr; header sits at file start) */
.long 0x1000000      /* load_addr (16 MiB, clear of GRUB module area) */
.long _load_end      /* load_end_addr */
.long _bss_end       /* bss_end_addr */
.long _start         /* entry_addr */

/* Stack: 64 KiB.  The old 16 KiB was too tight once recursive filesystem
 * walks (rm -r) and deep CE system-call paths shared the same stack. */
.section .bss
.align 16
stack_bottom:
    .skip 65536
stack_top:

.section .text
.global _start
_start:
    /* A4: enable SSE/SSE2 (GRUB already set CR0.PE) */
    mov %cr0, %eax
    and $0xFFFFFFF3, %eax   /* clear EM(bit2), TS(bit3) */
    or  $0x2, %eax          /* set MP(bit1) */
    mov %eax, %cr0
    mov %cr4, %eax
    or  $0x600, %eax        /* OSFXSR(9) | OSXMMEXCPT(10) */
    mov %eax, %cr4
    mov $stack_top, %esp


    /* Pass multiboot info pointer (EAX) to kernel_main */
    push %ebx
    push %eax

    call kernel_main

    /* If kernel returns, halt */
    cli
1:  hlt
    jmp 1b
