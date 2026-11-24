/* stage2.s - CatOS hard-disk bootloader, stage 2 (GNU as).
 *
 * Loaded at 0x7E00 by stage1.  The only BIOS services used are A20 and
 * INT 15h AH=88h (memory size); everything else happens in 32-bit
 * protected mode with a hand-rolled ATA PIO reader, so there is exactly
 * one real-mode -> protected-mode transition and no BIOS thunk state to
 * corrupt halfway through.
 *
 * Why not INT 13h in a loop: after the first protected-mode round trip
 * the BIOS disk handler (a 32-bit thunk inside SeaBIOS) dies on the next
 * call because we replaced GDTR/IDTR underneath it.  Reading 10 MB with
 * BIOS calls therefore needs one PM trip per block, which is exactly what
 * breaks.  ATA PIO has no such coupling.
 *
 * Params patched by the installer: 0x600 = kernel LBA, 0x604 = sector
 * count (both little-endian dwords).
 */
.set STAGE2BASE,   0x7E00
.set KERNEL_DEST,  0x1000000
.set MBI_ADDR,     0x9000
.set STACK16,      0x7000
.set PARAM_LBA,    (STAGE2BASE + 0x600)
.set PARAM_SECS,   (STAGE2BASE + 0x604)

.set A_MEMUP,      STAGE2BASE + (mem_upper - stage2_start)
.set A_LOADNAME,   STAGE2BASE + (loader_name - stage2_start)
.set GDT_ABS,      STAGE2BASE + (gdt - stage2_start)
.set GDTR_ABS,     STAGE2BASE + (gdtr - stage2_start)
.set PM_ENTRY,     STAGE2BASE + (pm_entry - stage2_start)

/* ATA primary channel I/O ports. */
.set ATA_DATA,     0x1F0
.set ATA_SECCNT,   0x1F2
.set ATA_LBA0,     0x1F3
.set ATA_LBA1,     0x1F4
.set ATA_LBA2,     0x1F5
.set ATA_DRIVE,    0x1F6
.set ATA_STATUS,   0x1F7
.set ATA_CMD_READ, 0x20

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

    /* --- A20 gate (fast method) --- */
    inb $0x92, %al
    or  $0x02, %al
    and $0xFE, %al
    outb %al, $0x92

    /* --- extended memory size in KiB above 1 MiB (for the multiboot info) --- */
    mov $0x88, %ah
    int $0x15
    jc  1f
    movzwl %ax, %eax
    mov %eax, A_MEMUP
1:
    /* --- one-way transition into 32-bit protected mode --- */
    cli
    lgdtl (GDTR_ABS)
    movl %cr0, %eax
    orl  $1, %eax
    movl %eax, %cr0
    .byte 0x66, 0xEA                 /* ptr16:32 -- 32-bit offset + selector */
    .long PM_ENTRY
    .word 0x08

/* ======================================================================
 * 32-bit protected mode from here on.
 * ====================================================================== */
.code32
pm_entry:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $0x7F000, %esp

    cld
    mov PARAM_LBA, %eax              /* current LBA */
    mov PARAM_SECS, %ecx             /* sectors still to read */
    mov $KERNEL_DEST, %edi           /* destination, advanced by rep insw */

load_loop:
    call ata_read_sector             /* EAX=LBA, EDI=dest; EDI += 512 */
    inc %eax
    dec %ecx
    jz  load_done
    test $0xFFF, %ecx                /* heartbeat every 4096 sectors */
    jnz load_loop
    push %eax
    push %ecx
    mov $0x3F8, %dx
    mov $'.', %al
    outb %al, %dx
    pop %ecx
    pop %eax
    jmp load_loop

load_done:
    /* ---- fabricate a minimal multiboot info block ----
     * bit0 = mem_lower/mem_upper valid, bit9 = boot_loader_name valid. */
    movl $(1 | 0x200), (MBI_ADDR)
    movl $640, (MBI_ADDR+4)          /* mem_lower in KiB */
    mov A_MEMUP, %eax
    mov %eax, (MBI_ADDR+8)           /* mem_upper in KiB */
    movl $0, (MBI_ADDR+12)           /* boot_device */
    movl $0, (MBI_ADDR+16)           /* cmdline */
    movl $0, (MBI_ADDR+20)           /* mods_count */
    movl $0, (MBI_ADDR+24)           /* mods_addr */
    movl $A_LOADNAME, (MBI_ADDR+0x40) /* boot_loader_name */

    mov $0x2BADB002, %eax            /* multiboot magic */
    mov $MBI_ADDR, %ebx              /* multiboot info pointer */
    /* The kernel image starts with its 32-byte multiboot header, so the
     * real entry point is header.entry_addr at offset 0x1C -- NOT the load
     * address itself (that is the header, i.e. data). */
    mov (KERNEL_DEST + 28), %ecx
    jmp *%ecx

/* ----------------------------------------------------------------------
 * ata_read_sector: read one sector at LBA %eax into ES:EDI.
 * Advances EDI by 512.  Clobbers EAX, EBX, ECX, EDX.
 * ---------------------------------------------------------------------- */
ata_read_sector:
    push %eax
    push %ebx
    push %ecx
    push %edx
    mov %eax, %ebx                   /* keep the LBA */

    /* 1. wait for BSY to clear */
    mov $ATA_STATUS, %dx
    mov $0x00200000, %ecx
1:  inb %dx, %al
    test $0x80, %al
    jz 2f
    dec %ecx
    jnz 1b
    jmp ata_error
2:
    /* 2. drive/head: master + LBA bits 24..27 */
    mov $ATA_DRIVE, %dx
    mov %ebx, %eax
    shr $24, %eax
    and $0x0F, %al
    or  $0xE0, %al
    outb %al, %dx

    /* 3. sector count = 1 */
    mov $ATA_SECCNT, %dx
    mov $1, %al
    outb %al, %dx

    /* 4. LBA low/mid/high */
    mov $ATA_LBA0, %dx
    mov %ebx, %eax
    outb %al, %dx
    mov $ATA_LBA1, %dx
    mov %ebx, %eax
    shr $8, %eax
    outb %al, %dx
    mov $ATA_LBA2, %dx
    mov %ebx, %eax
    shr $16, %eax
    outb %al, %dx

    /* 5. READ SECTORS */
    mov $ATA_STATUS, %dx
    mov $ATA_CMD_READ, %al
    outb %al, %dx

    /* 6. wait for BSY=0 and DRQ=1 */
    mov $0x00400000, %ecx
3:  inb %dx, %al
    test $0x80, %al
    jnz 4f
    test $0x08, %al
    jnz 5f
4:  dec %ecx
    jnz 3b
    jmp ata_error
5:
    /* 7. 256 words = 512 bytes straight into ES:EDI */
    mov $ATA_DATA, %dx
    mov $256, %ecx
    rep insw

    pop %edx
    pop %ecx
    pop %ebx
    pop %eax
    ret

ata_error:
    mov $0x3F8, %dx
    mov $'A', %al
    outb %al, %dx
    cli
6:  hlt
    jmp 6b

/* ---------------------------------------------------------------------- */
.align 8
gdt:
    .long 0, 0                       /* 0x00 null */
    .long 0x0000FFFF, 0x00CF9A00     /* 0x08 code32 flat */
    .long 0x0000FFFF, 0x00CF9200     /* 0x10 data32 flat */
gdt_end:
gdtr:
    .word (gdt_end - gdt - 1)
    .long GDT_ABS

.align 4
mem_upper:   .long 0
loader_name: .asciz "CatOS stage2 (ATA PIO, MBR)"

    .org 0x600
    .long 20000                      /* kernel LBA    (patched by installer) */
    .long 20467                      /* kernel sectors (patched) */
    .org 0x800
