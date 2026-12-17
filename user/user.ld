/* Programs are loaded at 1 GiB, the bottom of the user part of memory. */
ENTRY(_start)
SECTIONS
{
    . = 0x40000000;
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(COMMON) *(.bss .bss.*) }
    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame .eh_frame_hdr) }
}
