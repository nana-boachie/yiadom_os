ENTRY(_start)

SECTIONS
{
    /* Keep the Multiboot header early in the ELF file, aligned to 4 bytes. */
    . = 1M;
    .multiboot : { KEEP(*(.multiboot)) }
    .text ALIGN(4K) : { *(.text .text.*) }
    .rodata ALIGN(4K) : { *(.rodata .rodata.*) }
    .data ALIGN(4K) : { *(.data .data.*) }
    .bss ALIGN(4K) : { *(COMMON) *(.bss .bss.*) }
}
