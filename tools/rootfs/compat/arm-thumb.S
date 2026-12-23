// SPDX-License-Identifier: GPL-2.0-or-later
// Linux ARM EABI probe. The same checks run from ARM and from Thumb entry.
.syntax unified
.arch armv7-a
.text
#ifdef ULIX_THUMB
.thumb
.thumb_func
#else
.arm
#endif
.global _start
.type _start, %function
_start:
    ldr r0, =0x10203040
    ldr r7, =0xf0005              // ARM private set_tls
    svc #0
    cmp r0, #0
    bne failed
    mrc p15, 0, r1, c13, c0, 3    // TPIDRURO
    ldr r0, =0x10203040
    cmp r0, r1
    bne failed

    mov r0, #10                  // SIGUSR1
    ldr r1, =action
    mov r2, #0
    mov r3, #8
    mov r7, #174                 // rt_sigaction
    svc #0
    cmp r0, #0
    bne failed
    mov r7, #20                  // getpid
    svc #0
    mov r1, #10
    mov r7, #37                  // kill
    svc #0
    cmp r0, #0
    bne failed
    ldr r2, =received
    ldr r2, [r2]
    cmp r2, #10
    bne failed

    mov r0, #1
    ldr r1, =passed
    ldr r2, =passed_length
    mov r7, #4                   // write
    svc #0
    cmp r0, r2
    bne failed
    mov r0, #0
    b exit
failed:
    mov r0, #1
exit:
    mov r7, #1
    svc #0
#ifdef ULIX_THUMB
.thumb_func
#endif
.type handle, %function
handle:
    ldr r1, =received
    str r0, [r1]
    bx lr
#ifdef ULIX_THUMB
.thumb_func
#endif
.type restorer, %function
restorer:
    mov r7, #173                 // rt_sigreturn
    svc #0

.section .rodata
.balign 4
action:
    .word handle, 0x04000004, restorer, 0, 0 // SA_RESTORER | SA_SIGINFO
passed:
#ifdef ULIX_THUMB
    .ascii "ULIX_THUMB=pass\n"
#else
    .ascii "ULIX_ARM=pass\n"
#endif
.equ passed_length, .-passed
.bss
.balign 4
received:
    .space 4
.section .note.GNU-stack,"",%progbits
