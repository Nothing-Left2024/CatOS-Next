ENTRY(_start)

SECTIONS
{
    . = 0x00100000;   /* kernel loaded at 1MB */

    .text : {
        *(.multiboot)
        *(.text)
    }

    .rodata : { *(.rodata*) }
    .data   : { *(.data*) }
    .bss    : { *(.bss*) *(COMMON) }

    /DISCARD/ : { *(.eh_*) *(.note*) }
}
