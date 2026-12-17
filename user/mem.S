# memcpy and friends for programs. Rust's core library calls these but,
# without a C library, nothing provides them. Written in assembly because a
# compiler can turn a plain C or Rust copy loop back into a memcpy call.
.text
.global memcpy, memmove, memset, memcmp, bcmp, strlen

memcpy:                     # (dest, src, n) -> dest
    push %esi
    push %edi
    mov 12(%esp), %edi
    mov 16(%esp), %esi
    mov 20(%esp), %ecx
    mov %edi, %eax
    rep movsb
    pop %edi
    pop %esi
    ret

memmove:                    # like memcpy, but safe when the areas overlap
    push %esi
    push %edi
    mov 12(%esp), %edi
    mov 16(%esp), %esi
    mov 20(%esp), %ecx
    mov %edi, %eax
    cmp %esi, %edi
    jbe 1f
    lea -1(%esi,%ecx), %esi # copy backwards from the end
    lea -1(%edi,%ecx), %edi
    std
    rep movsb
    cld
    jmp 2f
1:  rep movsb
2:  pop %edi
    pop %esi
    ret

memset:                     # (dest, value, n) -> dest
    push %edi
    mov 8(%esp), %edi
    movzbl 12(%esp), %eax
    mov 16(%esp), %ecx
    mov %edi, %edx
    rep stosb
    mov %edx, %eax
    pop %edi
    ret

memcmp:                     # (a, b, n) -> <0, 0 or >0
bcmp:
    push %esi
    push %edi
    mov 12(%esp), %esi
    mov 16(%esp), %edi
    mov 20(%esp), %ecx
    xor %eax, %eax
    repe cmpsb
    je 1f
    movzbl -1(%esi), %eax
    movzbl -1(%edi), %edx
    sub %edx, %eax
1:  pop %edi
    pop %esi
    ret

strlen:                     # (text) -> length
    push %edi
    mov 8(%esp), %edi
    xor %eax, %eax
    mov $-1, %ecx
    repne scasb
    mov $-2, %eax
    sub %ecx, %eax
    pop %edi
    ret

.section .note.GNU-stack,"",@progbits
