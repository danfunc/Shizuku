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
