# Multiboot v1 lets QEMU load our ELF into 32-bit protected mode.
.section .multiboot,"a"
.balign 4
.long 0x1BADB002
.long 0x00000003
.long -(0x1BADB002 + 0x00000003)

.section .bss
.balign 16
stack_bottom:
.skip 16384
stack_top:

.section .text
.code32
.global _start
.type _start, @function
_start:
    cli
    cld
    mov $stack_top, %esp
    xor %ebp, %ebp
    # kernel_main(magic in eax, multiboot info pointer in ebx).
    # 8 bytes of padding plus two arguments keep 16-byte call alignment.
    sub $8, %esp
    push %ebx
    push %eax
    call kernel_main
1:
    hlt
    jmp 1b
.size _start, . - _start

.section .note.GNU-stack,"",@progbits
