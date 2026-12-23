/* longmode.s - probe and round-trip through x86-64 long mode.
 *
 * The kernel itself stays 32-bit protected mode.  lm_roundtrip() switches to
 * PAE paging, enables EFER.LME, far-jumps to a 64-bit code segment, executes
 * a short 64-bit stub (verifying 64-bit registers and writing "LM64_OK" to
 * COM1), far-returns to the 32-bit code segment, and tears PAE/LME down,
 * restoring CR0/CR3 exactly.  This is the foundational primitive for loading
 * ELF64 user-space programs later; it never changes the resident kernel mode.
 *
 * Calling convention: int lm_roundtrip(uint32_t pdpt_phys)  (cdecl)
 *   returns 0 on success; the 64-bit stub prints "LM64_OK" to COM1 on success
 *   or "LM64_FAIL" if the 64-bit register check failed.
 */

.section .text
.code32

.global _lm_probe
_lm_probe:
    pushl %ebp
    movl  %esp, %ebp
    pushl %ebx
    movl  $0x80000000, %eax
    cpuid
    cmpl  $0x80000001, %eax
    jb    .Lprobe_no
    movl  $0x80000001, %eax
    cpuid
    andl  $0x20000000, %edx        /* EDX bit 29 = LM */
    jz    .Lprobe_no
    xorl  %eax, %eax
    jmp   .Lprobe_done
.Lprobe_no:
    movl  $-1, %eax
.Lprobe_done:
    popl  %ebx
    popl  %ebp
    ret

/* int lm_roundtrip(uint32_t pdpt_phys) */
.global _lm_roundtrip
_lm_roundtrip:
    pushl %ebp
    movl  %esp, %ebp
    pushl %ebx
    pushl %esi
    pushl %edi

    /* Save the 32-bit CR0 and page directory base; restored on exit. */
    movl  %cr0, %eax
    movl  %eax, _lm_saved_cr0
    movl  %cr3, %eax
    movl  %eax, _lm_saved_cr3

    cli

    /* Enter long mode (Intel SDM 9.8.1), strict order:
     *   1. CR0.PG = 0, CR0.WP = 0
     *   2. CR4.PAE = 1
     *   3. EFER.LME = 1
     *   4. CR3 = PAE PDPT physical address
     *   5. CR0.PG = 1
     *   6. far jump to the 64-bit code segment (0x30)
     * CR0.WP must be cleared while running on the PAE map: the 32-bit kernel
     * enables WP, and under WP a supervisor write that updates a 2-MiB page's
     * accessed/dirty bit (GDT accessed mark, stack push) faults before any
     * 64-bit IDT exists -> triple fault.  _lm_back32 restores the saved CR0.
     * Setting PAE while PG=1 with a 32-bit PDPT would interpret the old page
     * directory as PAE entries and triple-fault immediately. */
    movl  %cr0, %eax
    andl  $0x7FFEFFFF, %eax        /* CR0.PG = 0, CR0.WP = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    orl   $0x20, %eax              /* CR4.PAE */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx        /* IA32_EFER */
    rdmsr
    orl   $0x100, %eax             /* EFER.LME */
    wrmsr
    movl  8(%ebp), %eax            /* pdpt_phys */
    movl  %eax, %cr3
    movl  %cr0, %eax
    orl   $0x80000000, %eax        /* CR0.PG = 1 */
    movl  %eax, %cr0

    /* Far jump to the 64-bit code selector (0x30, L=1).  Encoded as a
     * 32-bit ptr16:32 while the CPU is still in protected mode. */
    ljmp  $0x30, $_lm64_entry

/* ---- 64-bit mode -------------------------------------------------- */
.code64
.global _lm64_entry
_lm64_entry:
    /* In 64-bit mode DS/ES/SS base and limit are ignored; keep the existing
     * 0x10 kernel data selector (reloading a segment here would mark its GDT
     * descriptor accessed, an extra write we do not need). */

    /* Verify 64-bit register width: rax XOR rbx -> 0, else failure. */
    movq  $0x1122334455667788, %rax
    movq  %rax, %rbx
    xorq  %rbx, %rax
    jnz   _lm64_fail

    /* Emit "LM64_OK\n" to COM1 (port 0x3F8, already initialized). */
    leaq  _lm_msg(%rip), %rsi
.Llm_put:
    movb  (%rsi), %al
    testb %al, %al
    jz    .Llm_done
.Llm_wait:
    movw  $0x3FD, %dx
    inb   %dx, %al
    testb $0x20, %al
    jz    .Llm_wait
    movw  $0x3F8, %dx
    movb  (%rsi), %al
    outb  %al, %dx
    incq  %rsi
    jmp   .Llm_put
.Llm_done:
    /* Far return to the 32-bit code segment (0x08) via a synthetic
     * ptr16:64 frame (x86-64 has no direct far jump encoding). */
    pushq $0x08
    leaq  _lm_back32(%rip), %rax
    pushq %rax
    lretq

_lm64_fail:
    leaq  _lm_fail_msg(%rip), %rsi
    jmp   .Llm_put

/* ---- back in 32-bit compatibility mode ---------------------------- */
.code32
.global _lm_back32
_lm_back32:
    /* Leave long mode: clear PG -> PAE -> LME, restore CR3 and the exact
     * saved CR0 (re-enabling PG and WP), then re-enable interrupts. */
    movl  %cr0, %eax
    andl  $0x7FFFFFFF, %eax        /* CR0.PG = 0 */
    movl  %eax, %cr0
    movl  %cr4, %eax
    andl  $~0x20, %eax             /* CR4.PAE = 0 */
    movl  %eax, %cr4
    movl  $0xC0000080, %ecx
    rdmsr
    andl  $~0x100, %eax            /* EFER.LME = 0 */
    wrmsr
    movl  _lm_saved_cr3, %eax
    movl  %eax, %cr3
    movl  _lm_saved_cr0, %eax
    movl  %eax, %cr0

    sti
    xorl  %eax, %eax
    popl  %edi
    popl  %esi
    popl  %ebx
    popl  %ebp
    ret

.section .bss
.global _lm_saved_cr0
_lm_saved_cr0: .long 0
.global _lm_saved_cr3
_lm_saved_cr3: .long 0

.section .rodata
_lm_msg:       .asciz "LM64_OK\n"
_lm_fail_msg:  .asciz "LM64_FAIL\n"
