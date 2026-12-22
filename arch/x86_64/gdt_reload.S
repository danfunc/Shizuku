.section .text, "ax", @progbits
.global shizuku_x86_64_load_gdt_tss
.type shizuku_x86_64_load_gdt_tss, @function

/* void shizuku_x86_64_load_gdt_tss(const Gdtr* gdtr [%rdi], uint16_t tss_sel [%si]) */
shizuku_x86_64_load_gdt_tss:
    lgdt (%rdi)

    /* Reload CS with kernel code selector 0x08 via far return. */
    pushq $0x08
    leaq 1f(%rip), %rax
    pushq %rax
    lretq
1:
    movw $0x10, %ax
    movw %ax, %ds
    movw %ax, %es
    movw %ax, %ss

    xorl %eax, %eax
    movw %ax, %fs
    movw %ax, %gs

    movw %si, %ax
    ltr %ax
    ret
.size shizuku_x86_64_load_gdt_tss, . - shizuku_x86_64_load_gdt_tss
