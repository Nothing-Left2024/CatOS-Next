/* rmode.s - real-mode BIOS video call helper.
 *
 * Legacy VGA register programming is not enough on every emulator: VMware's
 * SVGA keeps scanning the text console out even after the sequencer / CRTC /
 * GC / AC registers read back as mode 13h.  Letting the video BIOS do the
 * mode set is the authoritative path, so this file drops to real mode, runs
 * INT 10h with AX=0x0013, and returns to protected mode.
 *
 * The 16-bit stub is copied to physical 0x10000 by gfx.c, which also patches
 * the far-jump selector and the trampoline's data selector with the code/
 * stack selectors the kernel actually runs on.
 *
 * Symbols exported to C carry the PE-COFF leading underscore the compiler
 * emits for every external identifier.
 *
 * Debug: single letters are written to COM1 (0x3F8) so a crash inside the
 * switch can be located: A=stub entered, B=INT 10h returned, C=PE set and
 * about to far-jump, D=back in the trampoline, E=CR0 restored.
 */

/* Poll COM1's line-status register, then emit one character. */
	.macro MARK ch
	movw	$0x3FD, %dx
	inb	%dx, %al
	testb	$0x20, %al
	jz	9f
	movw	$0x3F8, %dx
	movb	$\ch, %al
	outb	%al, %dx
9:
	.endm

	.text

/* ---- 16-bit real-mode stub, copied to 0x10000 before use ------------- */
	.code16
	.globl _rm_stub_begin
_rm_stub_begin:
	cli
	MARK	0x41
	xorw	%ax, %ax
	movw	%ax, %ds
	movw	%ax, %es
	movw	%ax, %fs
	movw	%ax, %gs
	movw	$0x7000, %ax
	movw	%ax, %ss		/* stack at 0x7000:0xF000 (physical 0x7F000) */
	movw	$0xF000, %sp
	movw	$0x0013, %ax		/* VGA mode 13h, 320x200x256 */
	int	$0x10
	MARK	0x42
	/* In 16-bit mode MOV CRn needs an explicit 0x66 operand-size prefix;
	 * the assembler does not add it for the control-register forms. */
	.byte	0x66, 0x0F, 0x20, 0xC0	/* mov eax, cr0 */
	.byte	0x66, 0x83, 0xC8, 0x01	/* or  eax, 1   */
	.byte	0x66, 0x0F, 0x22, 0xC0	/* mov cr0, eax */
	MARK	0x43
	.byte	0x66			/* 32-bit far jump to the trampoline */
	.byte	0xEA
	.long	_rm_trampoline
	.globl _rm_stub_sel_patch
_rm_stub_sel_patch:
	.word	0x0008			/* patched with the real code selector */
	.globl _rm_stub_end
_rm_stub_end:

/* ---- 32-bit entry: save state, drop to real mode -------------------- */
	.code32
	.globl _rm_bios_call
_rm_bios_call:
	pushal
	pushfl
	cli
	movl	%esp, rm_saved_esp
	movl	%cr0, %eax
	movl	%eax, rm_saved_cr0
	sidt	rm_saved_idt
	lidt	rm_ivt_desc		/* BIOS wants the real-mode IVT at 0 */
	movl	%cr0, %eax
	andl	$0xFFFFFFFE, %eax
	movl	%eax, %cr0		/* PE = 0 */
	ljmp	$0x1000, $0		/* 0x1000:0000 -> physical 0x10000 */

/* ---- 32-bit trampoline: back from the BIOS ------------------------- */
	.code32
	.globl _rm_trampoline
_rm_trampoline:
	.byte	0x66, 0xB8		/* mov ax, imm16 */
	.globl _rm_tramp_dsel_patch
_rm_tramp_dsel_patch:
	.word	0x0010			/* patched with the real data selector */
	movw	%ax, %ds
	movw	%ax, %es
	movw	%ax, %fs
	movw	%ax, %gs
	movw	%ax, %ss
	MARK	0x44
	movl	rm_saved_esp, %esp
	lidt	rm_saved_idt
	movl	rm_saved_cr0, %eax
	movl	%eax, %cr0		/* PE = 1 */
	MARK	0x45
	popfl
	popal
	ret

	.data
	.align 4
rm_saved_esp:
	.long	0
rm_saved_cr0:
	.long	0
rm_saved_idt:
	.word	0
	.long	0
rm_ivt_desc:
	.word	0x03FF
	.long	0