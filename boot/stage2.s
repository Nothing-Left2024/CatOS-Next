/* stage2.s - CatOS hard-disk bootloader, stage 2 (GNU as).
 *
 * Loaded at 0x7E00 by stage1.  Reads the kernel in 64 KiB chunks into a
 * bounce buffer below 1 MiB with INT 13h AH=42h, then lifts each chunk to
 * 0x01000000 with INT 15h AH=87h (the BIOS block-move service), and does a
 * single one-way jump into protected mode at the very end.
 *
 * Why this shape:
 *   - Reading in protected mode via ATA PIO works but pins us to the legacy
 *     IDE ports (0x1F0/0x170), which a pure-AHCI machine never exposes.
 *   - Reading with INT 13h, switching to PM to copy, then coming back to
 *     real mode to read again triple-faults: SeaBIOS' disk service is itself
 *     a 32-bit thunk and we replaced GDTR/IDTR underneath it.
 *   - Staying in real mode and using INT 15h AH=87h for the lift avoids both
 *     problems.  Its transfer length is in WORDS in CX (nibble for nibble the
 *     classic bug: passing bytes moves twice as much and runs off the end).
 *
 * Params patched by the installer: 0x600 = kernel LBA, 0x604 = sector count.
 */
.set STAGE2BASE,  0x7E00
.set BOUNCE_SEG,  0x1000          /* 0x1000:0000 = linear 0x10000 */
.set KERNEL_DEST, 0x1000000
.set MBI_ADDR,    0x9000
.set CHUNK_SECS,  120             /* <=127: INT13h AH=42h caps one transfer at
                                   * 127 sectors, 128 walks off the end */
.set STACK16,     0x7000
.set PARAM_LBA,   (STAGE2BASE + 0x600)
.set PARAM_SECS,  (STAGE2BASE + 0x604)

/* Absolute addresses: code runs at 0x7E00 with DS=0, so a bare label would
 * resolve to its section offset instead of its real address. */
.set A_DAP,       STAGE2BASE + (dap - stage2_start)
.set A_CHUNK,     STAGE2BASE + (chunk - stage2_start)
.set A_LBA,       STAGE2BASE + (cur_lba - stage2_start)
.set A_REMAIN,    STAGE2BASE + (remain - stage2_start)
.set A_DEST,      STAGE2BASE + (cur_dest - stage2_start)
.set A_DRIVE,     STAGE2BASE + (drive_no - stage2_start)
.set A_MEMUP,     STAGE2BASE + (mem_upper - stage2_start)
.set A_GDT,       STAGE2BASE + (gdt - stage2_start)
.set A_GDTR,      STAGE2BASE + (gdtr - stage2_start)
.set A_LOADNAME,  STAGE2BASE + (loader_name - stage2_start)
.set A_LOOPCNT,   STAGE2BASE + (loop_cnt - stage2_start)
.set A_PMENTRY,   STAGE2BASE + (pm_entry - stage2_start)

/* Debug heartbeat: one dot per 4096 sectors on COM1. */
.set A_DBGAL,     STAGE2BASE + (dbg_al - stage2_start)
.set A_DBGDL,     STAGE2BASE + (dbg_dl - stage2_start)

.macro DBG c
    mov %al, A_DBGAL
    mov %dl, A_DBGDL
    mov $0x3F8, %dx
    mov $\c, %al
    outb %al, %dx
    mov A_DBGDL, %dl
    mov A_DBGAL, %al
.endm

.section .text
.code16
.global stage2_start
stage2_start:
    cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $STACK16, %sp
    sti
    /* stage1 receives the BIOS boot drive in DL and jumps here with it
     * intact.  Preserve it (hardcoding 0x80 made a second/third disk read
     * the wrong drive and reported the wrong disk to the kernel). */
    movb %dl, A_DRIVE

    /* --- A20 gate (fast method) --- */
    inb $0x92, %al
    or  $0x02, %al
    and $0xFE, %al
    outb %al, $0x92

    /* --- extended memory size in KiB above 1 MiB (for the multiboot info) --- */
    mov $0x88, %ah
    int $0x15
    jc  1f
    mov %ax, A_MEMUP
1:
    xor %ax, %ax                     /* BIOS may not preserve DS */
    mov %ax, %ds
    mov %ax, %es
    /* --- loop state --- */
    movl PARAM_LBA, %eax
    movl %eax, A_LBA
    movl PARAM_SECS, %eax
    movl %eax, A_REMAIN
    movl $KERNEL_DEST, %eax
    movl %eax, A_DEST

load_loop:
    movl A_REMAIN, %eax
    testl %eax, %eax
    jz  load_done
    cmpl $CHUNK_SECS, %eax
    jbe 2f
    movl $CHUNK_SECS, %eax
2:
    movw %ax, A_CHUNK

    /* --- INT 13h AH=42h: read A_CHUNK sectors to 0x10000 --- */
    movb $0x10, A_DAP
    movb $0x00, A_DAP+1
    movw %ax, A_DAP+2
    movw $0x0000, A_DAP+4
    movw $BOUNCE_SEG, A_DAP+6
    movl A_LBA, %eax
    movl %eax, A_DAP+8
    movl $0, A_DAP+12

    movw $A_DAP, %si
    movb $0x42, %ah
    movb A_DRIVE, %dl
    int $0x13
    jc  fail

    /* --- INT 15h AH=87h: lift the chunk to cur_dest ---
     * The service wants a GDT-style descriptor table at ES:SI and the
     * byte count / 2 in CX.  Source and destination descriptors sit at
     * fixed offsets 0x10 and 0x18. */
    call set_dest_descriptor
    movw $A_GDT, %si
    xorw %ax, %ax
    movw %ax, %es
    movzwl A_CHUNK, %eax
    shlw $8, %ax                     /* * 256 = words (512/2) */
    movw %ax, %cx
    movb $0x87, %ah
    int $0x15
    testb %ah, %ah                   /* AH=0 is success; CF is not defined */
    jnz fail
    xorw %ax, %ax                    /* BIOS may clobber the segment regs */
    movw %ax, %ds
    movw %ax, %es

    /* --- advance --- */
    movzwl A_CHUNK, %eax
    addl %eax, A_LBA
    subl %eax, A_REMAIN
    shll $9, %eax
    addl %eax, A_DEST

    /* Heartbeat every 32 chunks.  Testing the remaining-sector count for
     * a 0x1000 boundary never fires with a 120-sector stride (step and
     * modulus are not coprime), so count iterations instead. */
    incb A_LOOPCNT
    testb $0x1F, A_LOOPCNT
    jnz  load_loop
    DBG '.'
    jmp  load_loop

load_done:
    /* ---- fabricate a minimal multiboot info block ----
     * bit0 = mem_lower/mem_upper valid, bit9 = boot_loader_name valid. */
    /* flags: bit0 = mem_*, bit1 = boot_device is valid, bit9 = loader name.
     * bit1 matters: without it the kernel cannot tell a disk boot from a CD
     * boot, and the boot splash has to say "unknown". */
    movl $(1 | 0x2 | 0x200), (MBI_ADDR)
    movl $640, (MBI_ADDR+4)          /* mem_lower in KiB */
    movzwl A_MEMUP, %eax
    movl %eax, (MBI_ADDR+8)          /* mem_upper in KiB */
    movzbl A_DRIVE, %eax
    movl %eax, (MBI_ADDR+12)         /* boot_device: real BIOS boot drive */
    movl $0, (MBI_ADDR+16)           /* cmdline */
    movl $0, (MBI_ADDR+20)           /* mods_count */
    movl $0, (MBI_ADDR+24)           /* mods_addr */
    movl $A_LOADNAME, (MBI_ADDR+0x40) /* boot_loader_name */

    /* --- one-way transition into 32-bit protected mode --- */
    cli
    lgdtl (A_GDTR)
    movl %cr0, %eax
    orl  $1, %eax
    movl %eax, %cr0
    .byte 0x66, 0xEA                 /* ptr16:32: 32-bit offset + selector */
    .long A_PMENTRY
    .word 0x30

/* ======================================================================
 * 32-bit protected mode from here on.
 * ====================================================================== */
.code32
pm_entry:
    mov $0x38, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $0x7F000, %esp

    mov $0x2BADB002, %eax            /* multiboot magic */
    mov $MBI_ADDR, %ebx              /* multiboot info pointer */
    /* The image begins with its 32-byte multiboot header, so the entry is
     * header.entry_addr at offset 0x1C -- not the load address itself. */
    mov (KERNEL_DEST + 28), %ecx
    jmp *%ecx

/* ----------------------------------------------------------------------
 * Copy cur_dest into the destination descriptor at gdt+0x18.
 * Clobbers EAX only.
 * ---------------------------------------------------------------------- */
.code16
set_dest_descriptor:
    movl A_DEST, %eax
    movw %ax, A_GDT+0x18+2           /* base bits 0..15 */
    shrl $16, %eax
    movb %al, A_GDT+0x18+4           /* base bits 16..23 */
    movl A_DEST, %eax
    shrl $24, %eax
    movb %al, A_GDT+0x18+7           /* base bits 24..31 */
    ret

fail:
    DBG 'E'
    mov $0x0E, %ah
    mov $'R', %al
    int $0x10
    cli
1:  hlt
    jmp 1b

/* ----------------------------------------------------------------------
 * GDT: the first 6 descriptors are the layout INT 15h AH=87h expects,
 * the last two are the code/data pair used for the final protected-mode
 * entry (selectors 0x30 and 0x38).
 * ---------------------------------------------------------------------- */
.align 8
gdt:
    .quad 0                          /* 0x00 null */
    .quad 0                          /* 0x08 null */
    /* 0x10 source: base 0x10000, limit 0xFFFF, data r/w.
     * A descriptor is exactly 8 bytes: limit_lo(2) base_lo(2) base_mid(1)
     * access(1) limit_hi+flags(1) base_hi(1).  Writing the flags byte as a
     * word shifts everything by one and silently invalidates the whole
     * table. */
    .word 0xFFFF                     /* limit bits 0..15 */
    .word 0x0000                     /* base bits 0..15 */
    .byte 0x01                       /* base bits 16..23 -> 0x10000 */
    .byte 0x93                       /* present, DPL0, data, writable */
    .byte 0x00                       /* limit bits 16..19 + flags */
    .byte 0x00                       /* base bits 24..31 */
    /* 0x18 destination: base filled in at run time */
    .word 0xFFFF
    .word 0x0000
    .byte 0x00
    .byte 0x93
    .byte 0x00
    .byte 0x00
    /* 0x20 / 0x28: the descriptors INT 15h AH=87h uses for the BIOS' own
     * CS and SS while it runs in protected mode.  Leaving them null makes
     * the call triple-fault before it can return. */
    .long 0x0000FFFF, 0x00CF9A00     /* 0x20 code32 flat (BIOS CS) */
    .long 0x0000FFFF, 0x00CF9200     /* 0x28 data32 flat (BIOS SS) */
    /* 0x30 / 0x38: the pair we use for our own protected-mode entry */
    .long 0x0000FFFF, 0x00CF9A00     /* 0x30 code32 flat */
    .long 0x0000FFFF, 0x00CF9200     /* 0x38 data32 flat */
gdt_end:
gdtr:
    .word (gdt_end - gdt - 1)
    .long A_GDT

.align 8
dap:
    .byte 0x10, 0x00
chunk:
    .word 0
    .word 0x0000, BOUNCE_SEG
    .long 0
    .long 0

.align 4
cur_lba:     .long 0
remain:      .long 0
cur_dest:    .long KERNEL_DEST
mem_upper:   .word 0
drive_no:    .byte 0x80
dbg_al:      .byte 0
dbg_dl:      .byte 0
loop_cnt:    .byte 0
loader_name: .asciz "CatOS stage2 (INT13h + INT15h, MBR)"

    .org 0x600
    .long 20000                      /* kernel LBA    (patched by installer) */
    .long 20467                      /* kernel sectors (patched) */
    .org 0x800
