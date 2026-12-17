# Interrupt entry stubs.
#   0-31  CPU exceptions (some push an error code, the rest get a zero)
#   32-47 hardware interrupts from the two PICs (IRQ 0-15)
#   48    software interrupt used by the scheduler to yield
#   128   system calls from programs (int 0x80)
# Every stub pushes its vector number and jumps to isr_common, so the C
# handler always sees the same struct interrupt_frame layout.

.section .text
.code32

.macro STUB_NO_ERROR n
isr\n:
    push $0
    push $\n
    jmp isr_common
.endm

.macro STUB_ERROR n
isr\n:
    push $\n
    jmp isr_common
.endm

.irp n, 0,1,2,3,4,5,6,7,9,15,16,18,19,20,22,23,24,25,26,27,28,31
STUB_NO_ERROR \n
.endr

.irp n, 8,10,11,12,13,14,17,21,29,30
STUB_ERROR \n
.endr

.irp n, 32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48,128
STUB_NO_ERROR \n
.endr
.global isr128

isr_common:
    pusha
    cld
    push %esp               # argument: the saved frame
    call isr_handler
    # isr_handler returns the frame to resume. For a task switch it is the
    # frame saved on another task's stack, so switching stacks is one move.
    mov %eax, %esp
    popa
    add $8, %esp            # drop vector and error code
    iret

.section .rodata
.balign 4
.global isr_stub_table
isr_stub_table:
.irp n, 0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,21,22,23,24,25,26,27,28,29,30,31,32,33,34,35,36,37,38,39,40,41,42,43,44,45,46,47,48
    .long isr\n
.endr

.section .note.GNU-stack,"",@progbits
