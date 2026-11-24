/* stage1.s - CatOS hard-disk MBR (512 bytes, GNU as).
 *
 * BIOS loads this at 0x7C00 with DL = boot drive.  It reads stage2 from
 * LBA 1..4 into 0x7E00 via INT 13h AH=42h and jumps there with DL intact.
 * The partition table (0x1BE..0x1FD) and the 0xAA55 signature must stay
 * untouched -- the installer copies only bytes 0..0x1BD from this image.
 */
.set BOOTSEG,  0x7C00
.set STAGE2,   0x7E00
/* Absolute addresses: code is loaded at 0x7C00 and DS=0, so a plain
 * `dap` reference would resolve to offset 0x60 (physical 0x60), not the
 * real variable at 0x7C60.  Always use these absolute forms. */
.set DAP_ABS,  BOOTSEG + (dap - _start)
.set DRV_ABS,  BOOTSEG + (drive_no - _start)

.section .text
.code16
.global _start
_start:
    cli
    xor %ax, %ax
    mov %ax, %ds
    mov %ax, %es
    mov %ax, %ss
    mov $0x7000, %sp
    sti
    mov %dl, DRV_ABS

    /* --- DAP: read 4 sectors from LBA 1 to 0x0000:0x7E00 --- */
    movb $0x10, DAP_ABS
    movb $0x00, DAP_ABS+1
    movw $4,    DAP_ABS+2
    movw $STAGE2, DAP_ABS+4
    movw $0x0000, DAP_ABS+6
    movl $1,    DAP_ABS+8
    movl $0,    DAP_ABS+12

    mov $DAP_ABS, %si
    mov $0x42, %ah
    mov DRV_ABS, %dl
    int $0x13
    jc  fail

    /* --- jump to stage2 at 0x0000:0x7E00, DL = drive --- */
    mov DRV_ABS, %dl
    ljmp $0x0000, $STAGE2

fail:
    mov $0x0E, %ah
    mov $'S', %al
    int $0x10
    cli
1:  hlt
    jmp 1b

    .align 8
dap:
    .byte 0x10, 0x00
    .word 4
    .word STAGE2, 0x0000
    .long 1
    .long 0
drive_no:
    .byte 0x80

    .org 0x1BE                    /* partition table placeholder (installer fills) */
    .space 64
    .org 0x1FE
    .word 0xAA55
