/* bootsec.s - El Torito no-emulation boot sector for CatOS (GNU as syntax)
 *
 * The BIOS loads the first 512 bytes of the boot image at 0x7C00 in real
 * mode, with DL = boot drive number.  This sector:
 *   1. reads KERNEL.BIN from the CD via INT 13h AH=42h (LBA packet) to 0x100000
 *   2. queries extended memory size (INT 15h AH=88h) for the multiboot info
 *   3. enters 32-bit protected mode
 *   4. fabricates a minimal multiboot info struct and jumps to the kernel
 *      with EAX = 0x2BADB002 (multiboot magic), EBX = info pointer
 *
 * Fixed-offset fields patched by make_iso.py:
 *   dap + 2  (0x102) = sector count of KERNEL.BIN
 *   dap + 8  (0x108) = LBA of KERNEL.BIN on the CD
 */

.set BOOTSEG,   0x7C00
.set KERNEL_ADDR, 0x100000
.set STACK32,   0x90000

.set DAP_ABS,   BOOTSEG + (dap - _start)
.set MBI_ABS,   BOOTSEG + (mb_info - _start)
.set GDT_ABS,   BOOTSEG + (gdt - _start)
.set GDTR_ABS,  BOOTSEG + (gdtr - _start)
.set FLUSH_ABS, BOOTSEG + (flush - _start)

.section .text
.code16
.global _start
_start:
    cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $BOOTSEG, %sp
    sti

    /* extended memory size in KB -> mb_info.mem_upper */
    mov $0x88, %ah
    int $0x15
    jc 1f
    mov %ax, (MBI_ABS + 8)
1:

    /* read KERNEL.BIN via INT 13h AH=42h */
    mov $DAP_ABS, %si
    mov $0x42, %ah
    int $0x13
    jc fail

    /* enter protected mode */
    cli
    lgdtl (GDTR_ABS)
    movl %cr0, %eax
    orl $1, %eax
    movl %eax, %cr0
    .byte 0x66, 0xEA            /* far jump ptr16:32 -> FLUSH_ABS */
    .long FLUSH_ABS
    .word 0x08

.code32
flush:
    mov $0x10, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %fs
    mov %ax, %gs
    mov %ax, %ss
    mov $STACK32, %esp

    mov $0x2BADB002, %eax       /* multiboot magic */
    mov $MBI_ABS, %ebx          /* multiboot info pointer */
    mov $KERNEL_ADDR, %ecx
    jmp *%ecx

.code16
fail:
    mov $0x0E, %ah              /* teletype output */
    mov $'!', %al
    int $0x10
    cli
    hlt
    jmp fail

    .align 8
gdt:
    .long 0x00000000, 0x00000000    /* null descriptor */
    .long 0x0000FFFF, 0x00CF9A00    /* code32: base 0, limit 4G, exec/read */
    .long 0x0000FFFF, 0x00CF9200    /* data32: base 0, limit 4G, read/write */
gdtr:
    .word (gdt_end - gdt - 1)
    .long GDT_ABS
gdt_end:

    /* disk address packet (patched by make_iso.py) */
    .org 0x100
dap:
    .byte 0x10, 0x00, 0x00, 0x00
    .word 0x0000                 /* sector count    -> patched at 0x102 */
    .word 0x1000                 /* buffer offset */
    .word 0xF000                 /* buffer segment  -> linear 0x100000 */
    .long 0x00000000, 0x00000000 /* 64-bit LBA      -> patched at 0x108 */

    /* minimal multiboot info struct (memory info only) */
    .org 0x180
mb_info:
    .long 0x00000001             /* flags: memory info */
    .long 640                    /* mem_lower KB */
    .long 0                      /* mem_upper KB (filled at runtime) */
    .long 0                      /* boot_device */
    .long 0                      /* cmdline */
    .long 0, 0                   /* mods_count, mods_addr */
    .long 0, 0, 0, 0             /* syms[4] */
    .long 0, 0                   /* mmap_length, mmap_addr */

    .org 0x1FE
    .word 0xAA55                 /* boot signature */
