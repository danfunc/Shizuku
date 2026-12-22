.section .text.boot, "ax", @progbits
.global _start
.type _start, @function

_start:
    cli
    cld
    lea _shizuku_boot_stack_top(%rip), %rsp
    andq $-16, %rsp
    xor %rbp, %rbp
    /* %rdi holds const ShizukuX86_64BootInfo* from the UEFI loader. */
    call shizuku_x86_64_kmain
1:
    cli
    hlt
    jmp 1b
.size _start, . - _start

.section .bss.stack, "aw", @nobits
.balign 16
.global _shizuku_boot_stack_bottom
.global _shizuku_boot_stack_top
_shizuku_boot_stack_bottom:
    .skip 16384
_shizuku_boot_stack_top:
