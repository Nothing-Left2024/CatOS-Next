/* lm64.s - re-entrant 64-bit user-mode execution with syscall bridge.
 *
 * Architecture (all identity-mapped in the low 1 GiB):
 *   1. _lm64_run() enters IA-32e from 32-bit protected mode and uses iretq
 *      to start a 64-bit ring-3 user program (CS=0x43, SS=0x4B).
 *   2. A user `syscall` traps via IA32_LSTAR into _lm64_syscall (ring-0,
 *      64-bit).  It saves the full syscall frame into the C-visible struct
 *      lm64_regs, switches to the 32-bit kernel stack, and lretq's back to
 *      32-bit compatibility mode (_lm64_sc32).
 *   3. _lm64_sc32 calls the C function lm64_syscall_handle(), which services
 *      the Linux x86-64 syscall using the full kernel API.  Return 0 -> the
 *      CPU re-enters IA-32e and iretq's back to ring-3 to continue; return
 *      nonzero -> teardown returns to the original 32-bit C caller.
 *
 * Every syscall is therefore a 32 -> 64 -> 32 -> 64 round-trip.  This is
 * slower than a pure 64-bit handler but keeps the resident 32-bit kernel and
 * its entire driver/FS/MM stack reusable from C with zero duplication.
 *
 * int lm64_run(uint32_t pml4_phys, uint32_t user_entry, uint32_t user_rsp)
 *   returns 0 when the user program exits, -1 if long mode is unsupported.
 *
 * MinGW pe-i386 .code64 NOTE: cross-section symbol references must use
 * leaq sym(%rip), %reg (DISP32 relocation); never absolute movq $sym.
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

    /* _lm64_saved_esp points at the saved %edi; the syscall bridge switches
     * to this stack and _lm64_done32 unwinds these exact four pushes. */
    movl  %esp, _lm64_saved_esp
    movl  %cr0, %eax
    movl  %eax, _lm_saved_cr0
    movl  %cr3, %eax
    movl  %eax, _lm_saved_cr3
    movl  8(%ebp), %eax
    movl  %eax, _lm64_pml4_phys
    movl  12(%ebp), %eax
    movl  %eax, _lm64_uentry
    movl  16(%ebp), %eax
    movl  %eax, _lm64_ursp

    cli

    /* Program syscall MSRs (writable in protected mode).
     *   STAR[47:32] = 0x30 -> syscall loads CS=0x30 (64-bit kernel code)
     *   LSTAR       = _lm64_syscall
     *   SFMASK      = 0x200 -> clear IF on syscall entry */
    movl  $0xC0000081, %ecx
    rdmsr
    andl  $0x0000FFFF, %eax
    orl   $0x00300000, %eax
    wrmsr
    movl  $0xC0000082, %ecx
    movl  $_lm64_syscall, %eax
    xorl  %edx, %edx
    wrmsr
    movl  $0xC0000084, %ecx
    movl  $0x200, %eax
    xorl  %edx, %edx
    wrmsr

    /* Enter IA-32e (Intel SDM 9.8.1).  CR0.WP must be cleared while on the
     * PAE identity map so supervisor writes that update accessed/dirty bits
     * do not #PF before a 64-bit IDT exists. */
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
    movl  _lm64_pml4_phys, %eax
    movl  %eax, %cr3
    movl  %cr0, %eax
    orl   $0x80000000, %eax        /* CR0.PG = 1 */
    movl  %eax, %cr0

    ljmp  $0x30, $_lm64_kentry

/* ---- 64-bit ring-0: launch ring-3 user code ----------------------- */
.code64
.global _lm64_kentry
_lm64_kentry:
    leaq  _lm64_ursp(%rip), %rax
    movq  (%rax), %rax             /* RSP = user_rsp */
    pushq $0x4B                    /* SS: 64-bit user data, DPL=3 */
    pushq %rax                     /* RSP */
    /* Keep IF=0 for the whole long-mode episode: the resident IDT is 32-bit,
     * so a hardware interrupt while in 64-bit mode would use an invalid gate
     * and #GP.  _lm64_done32 re-enables interrupts on return to 32-bit. */
    pushq $0x00000002u             /* RFLAGS: IF=0 */
    pushq $0x43                    /* CS: 64-bit user code, DPL=3 */
    leaq  _lm64_uentry(%rip), %rax
    movq  (%rax), %rax             /* RIP = user_entry */
    pushq %rax                     /* RIP */
    iretq

/* ---- 64-bit syscall handler (entered with user RSP) --------------- */
.global _lm64_syscall
_lm64_syscall:
    /* Save the complete Linux x86-64 syscall frame into lm64_regs (C struct:
     * rax@0 rdi@8 rsi@16 rdx@24 r10@32 r8@40 r9@48 rcx@56 r11@64 rsp@72).
     * Only rcx and r11 are clobberable by syscall; spill rcx/r11/r10 on the
     * user stack first so r11 can hold &lm64_regs without losing anything. */
    pushq %r10                     /* arg4 */
    pushq %r11                     /* return RFLAGS */
    pushq %rcx                     /* return RIP */
    leaq  _lm64_regs(%rip), %r11   /* r11 = &lm64_regs */
    leaq  24(%rsp), %rcx           /* original user RSP (before 3 pushes) */
    movq  %rcx, 72(%r11)
    movq  %rax, 0(%r11)
    movq  %rdi, 8(%r11)
    movq  %rsi, 16(%r11)
    movq  %rdx, 24(%r11)
    movq  %r8,  40(%r11)
    movq  %r9,  48(%r11)
    popq  %rcx                     /* return RIP */
    movq  %rcx, 56(%r11)
    popq  %rcx                     /* return RFLAGS */
    movq  %rcx, 64(%r11)
    popq  %rcx                     /* arg4 (original r10) */
    movq  %rcx, 32(%r11)

    /* Switch to the saved 32-bit kernel stack (use rcx, now free; r10 is a
     * callee-preserved user GPR that must survive the syscall). */
    leaq  _lm64_saved_esp(%rip), %rcx
    movl  (%rcx), %esp

    /* lretq to the 32-bit compatibility-mode C dispatch trampoline. */
    pushq $0x08
    leaq  _lm64_sc32(%rip), %rax
    pushq %rax
    lretq

/* ---- 32-bit compatibility mode: call C syscall dispatcher --------- */
.code32
.global _lm64_sc32
_lm64_sc32:
    call  _lm64_syscall_handle
    testl %eax, %eax
    jnz   _lm64_done32             /* nonzero => user exited, tear down */

    /* Re-enter IA-32e and resume ring-3 at the saved RIP/RFLAGS/RSP. */
    movl  %cr0, %eax
    andl  $0x7FFEFFFF, %eax        /* CR0.PG = 0, CR0.WP = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    orl   $0x20, %eax              /* CR4.PAE */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx
    rdmsr
    orl   $0x101, %eax             /* EFER.LME | EFER.SCE */
    wrmsr
    movl  _lm64_pml4_phys, %eax
    movl  %eax, %cr3
    movl  %cr0, %eax
    orl   $0x80000000, %eax        /* CR0.PG = 1 */
    movl  %eax, %cr0
    ljmp  $0x30, $_lm64_reentry64

/* ---- 64-bit ring-0: return to ring-3 after C dispatch ------------- */
.code64
.global _lm64_reentry64
_lm64_reentry64:
    /* Only rcx and r11 are clobberable by the syscall ABI; use r11 as the
     * base pointer so every other user GPR (notably r10) is preserved. */
    leaq  _lm64_regs(%rip), %r11
    movq  72(%r11), %rax           /* user RSP */
    pushq $0x4B
    pushq %rax
    movq  64(%r11), %rax           /* user RFLAGS */
    pushq %rax
    pushq $0x43
    movq  56(%r11), %rax           /* user RIP */
    pushq %rax
    movq  0(%r11), %rax            /* syscall return value -> user RAX */
    iretq

/* ---- back in 32-bit compatibility mode (ring 0) ------------------- */
.code32
.global _lm64_done32
_lm64_done32:
    /* Tear down IA-32e, restoring CR0.WP/CR3/EFER exactly. */
    movl  %cr0, %eax
    andl  $0x7FFFFFFF, %eax        /* CR0.PG = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    andl  $~0x20, %eax             /* CR4.PAE = 0 */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx
    movl  _lm64_saved_efer, %eax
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
_lm64_saved_esp:   .quad 0
.global _lm64_saved_efer
_lm64_saved_efer:  .quad 0
.global _lm64_pml4_phys
_lm64_pml4_phys:   .quad 0
.global _lm64_uentry
_lm64_uentry:      .quad 0
.global _lm64_ursp
_lm64_ursp:        .quad 0
