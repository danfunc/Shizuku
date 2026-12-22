.section .text, "ax", @progbits

/* ExceptionExpectation layout (arch/x86_64/idt.hpp):
 *   +0  active (u64)
 *   +8  expected_vector (u64)
 *   +16 recovery_rip (u64)
 *   +24 recovery_rsp (u64)
 *   +32 record (ExceptionRecord*)
 *
 * ExceptionRecord layout:
 *   +0  caught (u64)
 */

.macro CLEAR_RECORD rec_reg
    movq $0, 0(\rec_reg)
    movq $0, 8(\rec_reg)
    movq $0, 16(\rec_reg)
    movq $0, 24(\rec_reg)
    movq $0, 32(\rec_reg)
    movq $0, 40(\rec_reg)
    movq $0, 48(\rec_reg)
.endm

/* uint64_t st_probe_int3(ExceptionExpectation* exp [%rdi], ExceptionRecord* rec [%rsi], uint64_t* out_after_rip [%rdx]) */
.global st_probe_int3
.type st_probe_int3, @function
st_probe_int3:
    CLEAR_RECORD %rsi
    movq $3, 8(%rdi)
    movq $0, 16(%rdi)       /* recovery_rip = 0: genuine iretq return */
    movq $0, 24(%rdi)       /* recovery_rsp = 0 */
    movq %rsi, 32(%rdi)
    leaq .Lafter_int3(%rip), %rax
    movq %rax, (%rdx)
    movq $1, 0(%rdi)        /* active = 1 */
    int3
.Lafter_int3:
    movq $0, 0(%rdi)        /* disarm */
    movq 0(%rsi), %rax      /* return caught */
    ret
.size st_probe_int3, . - st_probe_int3

/* uint64_t st_probe_ud2(ExceptionExpectation* exp [%rdi], ExceptionRecord* rec [%rsi], uint64_t* out_fault_rip [%rdx]) */
.global st_probe_ud2
.type st_probe_ud2, @function
st_probe_ud2:
    CLEAR_RECORD %rsi
    movq $6, 8(%rdi)
    leaq .Lrec_ud2(%rip), %rax
    movq %rax, 16(%rdi)
    movq %rsp, 24(%rdi)
    movq %rsi, 32(%rdi)
    leaq .Lud2_insn(%rip), %rax
    movq %rax, (%rdx)
    movq $1, 0(%rdi)
.Lud2_insn:
    ud2
    xorl %eax, %eax
.Lrec_ud2:
    movq $0, 0(%rdi)
    movq 0(%rsi), %rax
    ret
.size st_probe_ud2, . - st_probe_ud2

/* uint64_t st_probe_read64(uint64_t addr [%rdi], ExceptionExpectation* exp [%rsi], ExceptionRecord* rec [%rdx], uint64_t* out_fault_rip [%rcx]) */
.global st_probe_read64
.type st_probe_read64, @function
st_probe_read64:
    CLEAR_RECORD %rdx
    movq $14, 8(%rsi)
    leaq .Lrec_rd(%rip), %rax
    movq %rax, 16(%rsi)
    movq %rsp, 24(%rsi)
    movq %rdx, 32(%rsi)
    leaq .Lrd_insn(%rip), %rax
    movq %rax, (%rcx)
    movq $1, 0(%rsi)
.Lrd_insn:
    movq (%rdi), %rax
    xorl %eax, %eax
.Lrec_rd:
    movq $0, 0(%rsi)
    movq 0(%rdx), %rax
    ret
.size st_probe_read64, . - st_probe_read64

/* uint64_t st_probe_write64(uint64_t addr [%rdi], uint64_t val [%rsi], ExceptionExpectation* exp [%rdx], ExceptionRecord* rec [%rcx], uint64_t* out_fault_rip [%r8]) */
.global st_probe_write64
.type st_probe_write64, @function
st_probe_write64:
    CLEAR_RECORD %rcx
    movq $14, 8(%rdx)
    leaq .Lrec_wr(%rip), %rax
    movq %rax, 16(%rdx)
    movq %rsp, 24(%rdx)
    movq %rcx, 32(%rdx)
    leaq .Lwr_insn(%rip), %rax
    movq %rax, (%r8)
    movq $1, 0(%rdx)
.Lwr_insn:
    movq %rsi, (%rdi)
    xorl %eax, %eax
.Lrec_wr:
    movq $0, 0(%rdx)
    movq 0(%rcx), %rax
    ret
.size st_probe_write64, . - st_probe_write64

/* uint64_t st_probe_call_nx(uint64_t addr [%rdi], ExceptionExpectation* exp [%rsi], ExceptionRecord* rec [%rdx]) */
.global st_probe_call_nx
.type st_probe_call_nx, @function
st_probe_call_nx:
    CLEAR_RECORD %rdx
    movq $14, 8(%rsi)
    leaq .Lrec_nx(%rip), %rax
    movq %rax, 16(%rsi)
    movq %rsp, 24(%rsi)
    movq %rdx, 32(%rsi)
    movq $1, 0(%rsi)
    xorl %eax, %eax
    callq *%rdi
    /* If addr was executable and executed 'ret', execution resumes here with caught=0. */
.Lrec_nx:
    movq $0, 0(%rsi)
    movq 0(%rdx), %rax
    ret
.size st_probe_call_nx, . - st_probe_call_nx

/* uint64_t st_probe_double_fault(ExceptionExpectation* exp [%rdi], ExceptionRecord* rec [%rsi])
 * Caller clears IDT[13] (#GP) Present bit while IDT[0x40] is non-present, so
 * int $0x40 escalates #GP -> #GP -> hardware #DF (vector 8) on IST1. */
.global st_probe_double_fault
.type st_probe_double_fault, @function
st_probe_double_fault:
    CLEAR_RECORD %rsi
    movq $8, 8(%rdi)
    leaq .Lrec_df(%rip), %rax
    movq %rax, 16(%rdi)
    movq %rsp, 24(%rdi)
    movq %rsi, 32(%rdi)
    movq $1, 0(%rdi)
    int $0x40
    xorl %eax, %eax
.Lrec_df:
    movq $0, 0(%rdi)
    movq 0(%rsi), %rax
    ret
.size st_probe_double_fault, . - st_probe_double_fault

/* uint64_t st_probe_gpr_preserve()
 * Loads 15 distinct 64-bit canaries, triggers int3, verifies all 15 after iretq.
 * Returns 0 on full match, or a 15-bit mask of mismatched registers. */
.global st_probe_gpr_preserve
.type st_probe_gpr_preserve, @function
st_probe_gpr_preserve:
    pushq %rbx
    pushq %rbp
    pushq %r12
    pushq %r13
    pushq %r14
    pushq %r15

    movabsq $0x1111111111111111, %rax
    movabsq $0x2222222222222222, %rbx
    movabsq $0x3333333333333333, %rcx
    movabsq $0x4444444444444444, %rdx
    movabsq $0x5555555555555555, %rbp
    movabsq $0x6666666666666666, %rsi
    movabsq $0x7777777777777777, %rdi
    movabsq $0x8888888888888888, %r8
    movabsq $0x9999999999999999, %r9
    movabsq $0xAAAAAAAAAAAAAAAA, %r10
    movabsq $0xBBBBBBBBBBBBBBBB, %r11
    movabsq $0xCCCCCCCCCCCCCCCC, %r12
    movabsq $0xDDDDDDDDDDDDDDDD, %r13
    movabsq $0xEEEEEEEEEEEEEEEE, %r14
    movabsq $0xF0F0F0F0F0F0F0F0, %r15

    int3

    pushq %rax
    pushq %rcx
    xorl %eax, %eax

    movabsq $0x1111111111111111, %rcx
    cmpq %rcx, 8(%rsp)
    je 1f
    orl $(1 << 0), %eax
1:
    movabsq $0x2222222222222222, %rcx
    cmpq %rcx, %rbx
    je 2f
    orl $(1 << 1), %eax
2:
    movabsq $0x3333333333333333, %rcx
    cmpq %rcx, 0(%rsp)
    je 3f
    orl $(1 << 2), %eax
3:
    movabsq $0x4444444444444444, %rcx
    cmpq %rcx, %rdx
    je 4f
    orl $(1 << 3), %eax
4:
    movabsq $0x5555555555555555, %rcx
    cmpq %rcx, %rbp
    je 5f
    orl $(1 << 4), %eax
5:
    movabsq $0x6666666666666666, %rcx
    cmpq %rcx, %rsi
    je 6f
    orl $(1 << 5), %eax
6:
    movabsq $0x7777777777777777, %rcx
    cmpq %rcx, %rdi
    je 7f
    orl $(1 << 6), %eax
7:
    movabsq $0x8888888888888888, %rcx
    cmpq %rcx, %r8
    je 8f
    orl $(1 << 7), %eax
8:
    movabsq $0x9999999999999999, %rcx
    cmpq %rcx, %r9
    je 9f
    orl $(1 << 8), %eax
9:
    movabsq $0xAAAAAAAAAAAAAAAA, %rcx
    cmpq %rcx, %r10
    je 10f
    orl $(1 << 9), %eax
10:
    movabsq $0xBBBBBBBBBBBBBBBB, %rcx
    cmpq %rcx, %r11
    je 11f
    orl $(1 << 10), %eax
11:
    movabsq $0xCCCCCCCCCCCCCCCC, %rcx
    cmpq %rcx, %r12
    je 12f
    orl $(1 << 11), %eax
12:
    movabsq $0xDDDDDDDDDDDDDDDD, %rcx
    cmpq %rcx, %r13
    je 13f
    orl $(1 << 12), %eax
13:
    movabsq $0xEEEEEEEEEEEEEEEE, %rcx
    cmpq %rcx, %r14
    je 14f
    orl $(1 << 13), %eax
14:
    movabsq $0xF0F0F0F0F0F0F0F0, %rcx
    cmpq %rcx, %r15
    je 15f
    orl $(1 << 14), %eax
15:
    addq $16, %rsp
    popq %r15
    popq %r14
    popq %r13
    popq %r12
    popq %rbp
    popq %rbx
    ret
.size st_probe_gpr_preserve, . - st_probe_gpr_preserve

/* Safe read-only targets for .text and .rodata write-protection fault checks. */
.align 8
.global st_text_write_target
st_text_write_target:
    nop
    nop
    nop
    nop
    ret

.section .rodata, "a", @progbits
.align 8
.global st_rodata_write_target
st_rodata_write_target:
    .quad 0xCAFEBABE12345678
