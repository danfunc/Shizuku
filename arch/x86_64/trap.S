.section .text, "ax", @progbits

.align 16
.global shizuku_x86_64_syscall_entry
.type shizuku_x86_64_syscall_entry, @function
shizuku_x86_64_syscall_entry:
    /* Entered via IDT[0x80] interrupt gate on IST4 (16B-aligned top).
     * CPU pushed ss, rsp, rflags, cs, rip (5 qwords). Push dummy error_code,
     * vector, and all 15 GPRs to form TrapFrame (22 qwords = 176B, 16B-aligned). */
    pushq $0
    pushq $0x80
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
    call shizuku_x86_64_syscall_dispatch
    movq %rax, %rsp
    jmp shizuku_x86_64_trap_restore
.size shizuku_x86_64_syscall_entry, . - shizuku_x86_64_syscall_entry

.align 16
.global shizuku_x86_64_first_return
.type shizuku_x86_64_first_return, @function
shizuku_x86_64_first_return:
    cli
    movq %rdi, %rsp
.global shizuku_x86_64_trap_restore
.type shizuku_x86_64_trap_restore, @function
shizuku_x86_64_trap_restore:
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
.size shizuku_x86_64_first_return, . - shizuku_x86_64_first_return

.align 16
.global shizuku_x86_64_return_stub
.type shizuku_x86_64_return_stub, @function
shizuku_x86_64_return_stub:
    /* Reserve 64B call-record room for outermost thread exit (svc_forward).
     * Invoke EXIT_METHOD / RETURN (2), count=1, value=%rax, error=0, marker=0xA55A. */
    andq $-16, %rsp
    subq $64, %rsp
    movq %rax, %rdx
    movq $2, %rdi
    movq $1, %rsi
    xorl %r10d, %r10d
    movq $0xA55A, %r8
    int $0x80
    movq %rax, %rdi
    movq %rdx, %rsi
    call shizuku_return_stub_failed
1:
    cli
    hlt
    jmp 1b
.size shizuku_x86_64_return_stub, . - shizuku_x86_64_return_stub

.align 16
.global shizuku_x86_64_desc_legacy_probe
.type shizuku_x86_64_desc_legacy_probe, @function
shizuku_x86_64_desc_legacy_probe:
    movq %r8, g_desc_legacy_a4(%rip)
    movq %r9, g_desc_legacy_a5(%rip)
    movq $77, %rax
    ret
.size shizuku_x86_64_desc_legacy_probe, . - shizuku_x86_64_desc_legacy_probe

.align 16
.global shizuku_x86_64_timer_entry
.type shizuku_x86_64_timer_entry, @function
shizuku_x86_64_timer_entry:
    /* Entered via IDT[0x20] interrupt gate on IST5 (16B-aligned top). */
    pushq $0
    pushq $0x20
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
    call shizuku_x86_64_timer_dispatch
    movq %rax, %rsp
    jmp shizuku_x86_64_trap_restore
.size shizuku_x86_64_timer_entry, . - shizuku_x86_64_timer_entry

.align 16
.global shizuku_x86_64_preempt_callee_probe
.type shizuku_x86_64_preempt_callee_probe, @function
shizuku_x86_64_preempt_callee_probe:
    /* %rdi = volatile uint32_t state[2]:
     *   sets state[0] = 1, spins until state[1] != 0 while holding 6 distinct
     *   callee-saved canaries across timer preemption and resume, returns
     *   mismatch bitmask (bits 0..5 for rbx, rbp, r12, r13, r14, r15). */
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movabsq $0x1111222233334444, %rbx
    movabsq $0x5555666677778888, %rbp
    movabsq $0x9999AAAABBBBCCCC, %r12
    movabsq $0xDDDDEEEEFFFF0123, %r13
    movabsq $0x456789ABCDEF0246, %r14
    movabsq $0x13579BDF2468ACE0, %r15

    movl $1, 0(%rdi)
1:
    pause
    movl 4(%rdi), %eax
    testl %eax, %eax
    jz 1b

    xorl %eax, %eax
    movabsq $0x1111222233334444, %rcx
    cmpq %rcx, %rbx
    je 2f
    orl $0x01, %eax
2:
    movabsq $0x5555666677778888, %rcx
    cmpq %rcx, %rbp
    je 3f
    orl $0x02, %eax
3:
    movabsq $0x9999AAAABBBBCCCC, %rcx
    cmpq %rcx, %r12
    je 4f
    orl $0x04, %eax
4:
    movabsq $0xDDDDEEEEFFFF0123, %rcx
    cmpq %rcx, %r13
    je 5f
    orl $0x08, %eax
5:
    movabsq $0x456789ABCDEF0246, %rcx
    cmpq %rcx, %r14
    je 6f
    orl $0x10, %eax
6:
    movabsq $0x13579BDF2468ACE0, %rcx
    cmpq %rcx, %r15
    je 7f
    orl $0x20, %eax
7:
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
.size shizuku_x86_64_preempt_callee_probe, . - shizuku_x86_64_preempt_callee_probe
