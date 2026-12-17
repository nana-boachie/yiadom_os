ENTRY(_start)

SECTIONS
{
    /* Sections are packed back to back to keep the image small. The
       Multiboot header must sit in the first 8 KiB of the file. */
    . = 1M;
    kernel_start = .;
    .multiboot : { KEEP(*(.multiboot)) }
    .text : { *(.text .text.*) }
    .rodata : { *(.rodata .rodata.*) }
    .data : { *(.data .data.*) }
    .bss : { *(COMMON) *(.bss .bss.*) }
    kernel_end = .;
    /DISCARD/ : { *(.comment) *(.note .note.*) *(.eh_frame .eh_frame_hdr) }
}
