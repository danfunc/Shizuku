.section .text, "ax", @progbits

.macro ISR_NOERR vec
.align 16
shizuku_x86_64_isr_\vec:
    pushq $0
    pushq $\vec
    jmp shizuku_x86_64_isr_common
.endm

.macro ISR_ERR vec
.align 16
shizuku_x86_64_isr_\vec:
    pushq $\vec
    jmp shizuku_x86_64_isr_common
.endm

/* Exceptions 0..31 (error-code vectors: 8, 10, 11, 12, 13, 14, 17, 21, 29, 30). */
ISR_NOERR 0
ISR_NOERR 1
ISR_NOERR 2
ISR_NOERR 3
ISR_NOERR 4
ISR_NOERR 5
ISR_NOERR 6
ISR_NOERR 7
ISR_ERR   8
ISR_NOERR 9
ISR_ERR   10
ISR_ERR   11
ISR_ERR   12
ISR_ERR   13
ISR_ERR   14
ISR_NOERR 15
ISR_NOERR 16
ISR_ERR   17
ISR_NOERR 18
ISR_NOERR 19
ISR_NOERR 20
ISR_ERR   21
ISR_NOERR 22
ISR_NOERR 23
ISR_NOERR 24
ISR_NOERR 25
ISR_NOERR 26
ISR_NOERR 27
ISR_NOERR 28
ISR_ERR   29
ISR_ERR   30
ISR_NOERR 31

/* IRQ vectors 32..47 (32 = LAPIC timer 0x20) and 255 (LAPIC spurious 0xFF). */
ISR_NOERR 32
ISR_NOERR 33
ISR_NOERR 34
ISR_NOERR 35
ISR_NOERR 36
ISR_NOERR 37
ISR_NOERR 38
ISR_NOERR 39
ISR_NOERR 40
ISR_NOERR 41
ISR_NOERR 42
ISR_NOERR 43
ISR_NOERR 44
ISR_NOERR 45
ISR_NOERR 46
ISR_NOERR 47
ISR_NOERR 255

.align 16
.global shizuku_x86_64_isr_unhandled_irq
shizuku_x86_64_isr_unhandled_irq:
    pushq $0
    pushq $0xFE
    jmp shizuku_x86_64_isr_common

.align 16
shizuku_x86_64_isr_common:
    pushq %rax
    pushq %rbx
    pushq %rcx
    pushq %rdx
    pushq %rbp
    pushq %rsi
    pushq %rdi
    pushq %r8
    pushq %r9
    pushq %r10
    pushq %r11
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    cld
    movq %rsp, %rdi
    call shizuku_x86_64_trap_dispatch

    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %r11
    popq %r10
    popq %r9
    popq %r8
    popq %rdi
    popq %rsi
    popq %rbp
    popq %rdx
    popq %rcx
    popq %rbx
    popq %rax
    addq $16, %rsp
    iretq

.section .rodata, "a", @progbits
.align 8
.global shizuku_x86_64_isr_table
shizuku_x86_64_isr_table:
    .quad shizuku_x86_64_isr_0
    .quad shizuku_x86_64_isr_1
    .quad shizuku_x86_64_isr_2
    .quad shizuku_x86_64_isr_3
    .quad shizuku_x86_64_isr_4
    .quad shizuku_x86_64_isr_5
    .quad shizuku_x86_64_isr_6
    .quad shizuku_x86_64_isr_7
    .quad shizuku_x86_64_isr_8
    .quad shizuku_x86_64_isr_9
    .quad shizuku_x86_64_isr_10
    .quad shizuku_x86_64_isr_11
    .quad shizuku_x86_64_isr_12
    .quad shizuku_x86_64_isr_13
    .quad shizuku_x86_64_isr_14
    .quad shizuku_x86_64_isr_15
    .quad shizuku_x86_64_isr_16
    .quad shizuku_x86_64_isr_17
    .quad shizuku_x86_64_isr_18
    .quad shizuku_x86_64_isr_19
    .quad shizuku_x86_64_isr_20
    .quad shizuku_x86_64_isr_21
    .quad shizuku_x86_64_isr_22
    .quad shizuku_x86_64_isr_23
    .quad shizuku_x86_64_isr_24
    .quad shizuku_x86_64_isr_25
    .quad shizuku_x86_64_isr_26
    .quad shizuku_x86_64_isr_27
    .quad shizuku_x86_64_isr_28
    .quad shizuku_x86_64_isr_29
    .quad shizuku_x86_64_isr_30
    .quad shizuku_x86_64_isr_31

.global shizuku_x86_64_irq_table
shizuku_x86_64_irq_table:
    .quad shizuku_x86_64_isr_32
    .quad shizuku_x86_64_isr_33
    .quad shizuku_x86_64_isr_34
    .quad shizuku_x86_64_isr_35
    .quad shizuku_x86_64_isr_36
    .quad shizuku_x86_64_isr_37
    .quad shizuku_x86_64_isr_38
    .quad shizuku_x86_64_isr_39
    .quad shizuku_x86_64_isr_40
    .quad shizuku_x86_64_isr_41
    .quad shizuku_x86_64_isr_42
    .quad shizuku_x86_64_isr_43
    .quad shizuku_x86_64_isr_44
    .quad shizuku_x86_64_isr_45
    .quad shizuku_x86_64_isr_46
    .quad shizuku_x86_64_isr_47

.global shizuku_x86_64_irq_255
shizuku_x86_64_irq_255:
    .quad shizuku_x86_64_isr_255
