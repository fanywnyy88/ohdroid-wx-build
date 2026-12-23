/* SPDX-License-Identifier: GPL-2.0-or-later */
.text
.global _start
_start:
#ifdef __x86_64__
    /* The i386 write ABI reads low halves while long mode preserves all six
       argument registers, including a high %rbp as used by Wine WoW64. */
    movabs $0x1234567800000001, %rbx
    lea message(%rip), %ecx
    movabs $0x2345678900000000, %rax
    or %rax, %rcx
    movabs $0x3456789a00000000 + message_size, %rdx
    movabs $0x456789ab00000000, %rsi
    movabs $0x56789abc00000000, %rdi
    movabs $0x6789abcd00000000, %rbp
    push %rbx
    push %rcx
    push %rdx
    push %rsi
    push %rdi
    push %rbp
    mov $4, %eax
    int $0x80
    cmp $message_size, %rax
    jne failure
    cmp %rbp, 0(%rsp)
    jne failure
    cmp %rdi, 8(%rsp)
    jne failure
    cmp %rsi, 16(%rsp)
    jne failure
    cmp %rdx, 24(%rsp)
    jne failure
    cmp %rcx, 32(%rsp)
    jne failure
    cmp %rbx, 40(%rsp)
    jne failure

    mov $1, %eax
    mov $1, %edi
    lea preserved(%rip), %rsi
    mov $preserved_size, %edx
    syscall
    cmp $preserved_size, %rax
    jne failure
    xor %edi, %edi
    jmp exit
failure:
    mov $1, %edi
exit:
    mov $60, %eax
    syscall
#else
    mov $1, %ebx
    mov $message, %ecx
    mov $message_size, %edx
    mov $4, %eax
    int $0x80
    cmp $message_size, %eax
    setne %bl
    mov $1, %eax
    int $0x80
#endif

.section .rodata
message:
#ifdef __x86_64__
    .ascii "UML_X86_INT80_WRITE=pass\n"
#else
    .ascii "UML_I386_ELF=pass\n"
#endif
.set message_size, . - message
#ifdef __x86_64__
preserved:
    .ascii "UML_X86_INT80_REGISTERS=pass\n"
.set preserved_size, . - preserved
#endif
.section .note.GNU-stack,"",@progbits
