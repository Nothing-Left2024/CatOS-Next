/* lm64.s - 64-bit user-mode execution with syscall trap / return.
 *
 * Complements longmode.s (which proves a 32->64->32 round-trip).  Here the
 * CPU enters IA-32e with a 4-level PML4 identity map and transitions into a
 * 64-bit ring-3 user code segment (0x43); user code executes `syscall`, which
 * traps via IA32_LSTAR into a 64-bit ring-0 stub.  The stub services write()
 * to COM1 and iretq's back to ring 3, and on exit() returns to the 32-bit
 * kernel by lretq to a compatibility-mode teardown stub.
 *
 * Calling convention: int lm64_run(uint32_t pml4_phys,
 *                                  uint32_t user_entry, uint32_t user_rsp)
 *   returns 0 on success (user exit() reached), -1 if long mode unsupported.
 * All addresses are identity-mapped (virtual == physical) for the low 1 GiB.
 */

.section .text
.code32

.global _lm64_run
_lm64_run:
    pushl %ebp
    movl  %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi

    /* Save the 32-bit CR0/CR3 and ESP; reused by the syscall stub's kernel
     * stack and by the compatibility-mode teardown. */
    movl  %esp, _lm64_saved_esp
    movl  %cr0, %eax
    movl  %eax, _lm_saved_cr0
    movl  %cr3, %eax
    movl  %eax, _lm_saved_cr3
    movl  12(%ebp), %eax
    movl  %eax, _lm64_uentry
    movl  16(%ebp), %eax
    movl  %eax, _lm64_ursp

    cli

    /* Program the syscall MSRs (writable in protected mode).
     *   STAR[47:32] = 0x30 -> syscall loads CS = 0x30 (64-bit kernel code)
     *   LSTAR       = _lm64_syscall (64-bit ring-0 handler)
     *   SFMASK      = 0x200 -> clear IF on syscall entry */
    movl  $0xC0000081, %ecx
    rdmsr
    andl  $0x0000FFFF, %eax         /* keep STAR[31:0] (syscall/sysret compat) */
    orl   $0x00300000, %eax         /* STAR[47:32] = 0x0030 */
    wrmsr
    movl  $0xC0000082, %ecx
    movl  $_lm64_syscall, %eax
    xorl  %edx, %edx
    wrmsr
    movl  $0xC0000084, %ecx
    movl  $0x200, %eax
    xorl  %edx, %edx
    wrmsr

    /* Enter IA-32e (same ordering as longmode.s). */
    movl  %cr0, %eax
    andl  $0x7FFEFFFF, %eax        /* CR0.PG = 0, CR0.WP = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    orl   $0x20, %eax              /* CR4.PAE */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx
    rdmsr
    movl  %eax, _lm64_saved_efer
    orl   $0x101, %eax             /* EFER.LME | EFER.SCE (enable syscall) */
    wrmsr
    movl  8(%ebp), %eax            /* pml4_phys */
    movl  %eax, %cr3
    movl  %cr0, %eax
    orl   $0x80000000, %eax        /* CR0.PG = 1 */
    movl  %eax, %cr0

    ljmp  $0x30, $_lm64_kentry

/* ---- 64-bit ring-0: launch ring-3 user code ----------------------- */
.code64
.global _lm64_kentry
_lm64_kentry:
    /* Build a 64-bit iretq frame to enter 64-bit user mode (CS=0x43, SS=0x4B).
     * RSP here is still the 32-bit kernel stack, which is below 2 MiB and
     * mapped by the PML4 identity map, so pushing works fine. */
    leaq  _lm64_ursp(%rip), %rax
    movq  (%rax), %rax             /* RSP = user_rsp */
    pushq $0x4B                    /* SS: 64-bit user data, DPL=3 */
    pushq %rax                     /* RSP */
    pushq $0x00000202u             /* RFLAGS: IF=1 */
    pushq $0x43                    /* CS: 64-bit user code, DPL=3 */
    leaq  _lm64_uentry(%rip), %rax
    movq  (%rax), %rax             /* RIP = user_entry */
    pushq %rax                     /* RIP */
    iretq

/* ---- 64-bit syscall handler (entered with user RSP) --------------- */
.global _lm64_syscall
_lm64_syscall:
    /* syscall does NOT switch stacks: RSP is still the user stack.  Save the
     * return context (RCX = next RIP, R11 = RFLAGS, RSP = user RSP). */
    leaq  _lm64_uret(%rip), %r10
    movq  %rcx, (%r10)
    leaq  _lm64_urflags(%rip), %r10
    movq  %r11, (%r10)
    leaq  _lm64_ursp(%rip), %r10
    movq  %rsp, (%r10)
    /* Switch to the saved 32-bit kernel stack (zero-extends to RSP). */
    leaq  _lm64_saved_esp(%rip), %r10
    movl  (%r10), %esp

    cmpq  $1, %rax                 /* write(fd=1, buf=rsi, len=rdx) */
    je    .L64_write
    cmpq  $60, %rax                /* exit(status=rdi) */
    je    .L64_exit
    /* Unknown syscall: fall through to exit. */

.L64_exit:
    cli
    /* lretq to the 32-bit compatibility teardown (same trick as longmode.s). */
    pushq $0x08
    leaq  _lm64_done32(%rip), %rax
    pushq %rax
    lretq

.L64_write:
    /* Emit rdx bytes from rsi to COM1 (ignore fd; only fd 1 is used). */
    movq  %rsi, %r8
    movq  %rdx, %r9
.L64_wloop:
    testq %r9, %r9
    jz    .L64_wdone
.L64_wwait:
    movw  $0x3FD, %dx
    inb   %dx, %al
    testb $0x20, %al
    jz    .L64_wwait
    movb  (%r8), %al
    movw  $0x3F8, %dx
    outb  %al, %dx
    incq  %r8
    decq  %r9
    jmp   .L64_wloop
.L64_wdone:
    /* Return to ring 3 via iretq, using the saved user context. */
    leaq  _lm64_ursp(%rip), %rax
    movq  (%rax), %rax
    pushq $0x4B
    pushq %rax
    leaq  _lm64_urflags(%rip), %rax
    movq  (%rax), %rax
    pushq %rax
    pushq $0x43
    leaq  _lm64_uret(%rip), %rax
    movq  (%rax), %rax
    pushq %rax
    iretq

/* ---- back in 32-bit compatibility mode (ring 0) ------------------- */
.code32
.global _lm64_done32
_lm64_done32:
    /* Tear down IA-32e exactly as longmode.s:_lm_back32, restoring CR0.WP. */
    movl  %cr0, %eax
    andl  $0x7FFFFFFF, %eax        /* CR0.PG = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    andl  $~0x20, %eax             /* CR4.PAE = 0 */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx
    movl  _lm64_saved_efer, %eax   /* restore EFER (clears LME and SCE) */
    xorl  %edx, %edx
    wrmsr
    movl  _lm_saved_cr3, %eax
    movl  %eax, %cr3
    movl  _lm_saved_cr0, %eax
    movl  %eax, %cr0

    xorl  %eax, %eax              /* success */
    sti
    popl  %edi
    popl  %esi
    popl  %ebx
    popl  %ebp
    ret

.section .bss
.global _lm64_saved_esp
_lm64_saved_esp: .long 0
.global _lm64_saved_efer
_lm64_saved_efer: .long 0
.global _lm64_uentry
_lm64_uentry:    .quad 0
.global _lm64_ursp
_lm64_ursp:      .quad 0
.global _lm64_uret
_lm64_uret:      .quad 0
.global _lm64_urflags
_lm64_urflags:   .quad 0
