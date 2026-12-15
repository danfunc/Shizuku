@ M33 の例外入口が PSPLIM / MPU の線をまたいだとき、何をどこに積むかを記録する。
@ スレッド側は SP を帯の中に置いたまま一切 push しない。

    .syntax unified
    .cpu cortex-m33
    .fpu fpv5-sp-d16
    .thumb

    .equ ICSR, 0xE000ED04
    .equ ICSR_PENDSVSET, (1 << 28)
    .equ FPCCR, 0xE000EF34
    .equ FPCAR, 0xE000EF38
    .equ FPCCR_LSPACT, 1
    .equ CONTROL_SPSEL, 2
    .equ CONTROL_FPCA, 4
    .equ CASE_USES_FP, 1
    .equ TRIGGER_SVC, 0
    .equ TRIGGER_PENDSV, 1
    .equ TRIGGER_SUB_SP, 2
    .equ SUB_SP_BYTES, 64

    .equ TAG_R0, 0xA0A0A000
    .equ TAG_R1, 0xA1A1A101
    .equ TAG_R2, 0xA2A2A202
    .equ TAG_R3, 0xA3A3A303
    .equ TAG_R12, 0xACACAC0C
    .equ TAG_LR, 0xBEEF0001

    .global probe_tag_r0, probe_tag_r1, probe_tag_r2, probe_tag_r3, probe_tag_r12, probe_tag_lr
    .section .rodata.m33_probe_tags, "a"
    .align 2
probe_tag_r0:  .word TAG_R0
probe_tag_r1:  .word TAG_R1
probe_tag_r2:  .word TAG_R2
probe_tag_r3:  .word TAG_R3
probe_tag_r12: .word TAG_R12
probe_tag_lr:  .word TAG_LR

    .text

@ uint32_t probe_run_case(uint32_t psp, uint32_t flags)
@ flags: bit0 = FP を有効にしてから積ませる, bit2:1 = trigger
    .global probe_run_case
    .type probe_run_case, %function
    .thumb_func
probe_run_case:
    push {r4-r11, lr}
    mov r4, r1
    msr psp, r0
    isb
    mrs r2, control
    orr r2, r2, #CONTROL_SPSEL
    msr control, r2
    isb
    tst r4, #CASE_USES_FP
    beq 1f
    vmov s0, r0
1:
    ubfx r5, r4, #1, #2
    ldr r0, =TAG_R0
    ldr r1, =TAG_R1
    ldr r2, =TAG_R2
    ldr r3, =TAG_R3
    ldr r12, =TAG_R12
    ldr lr, =TAG_LR
    cmp r5, #TRIGGER_PENDSV
    beq trigger_pendsv
    cmp r5, #TRIGGER_SUB_SP
    beq trigger_sub_sp

    .global probe_svc_site
probe_svc_site:
    svc #0x42
    .global probe_after_svc
probe_after_svc:
    b case_returned

trigger_pendsv:
    ldr r6, =ICSR
    mov r7, #ICSR_PENDSVSET
    .global probe_pendsv_store
probe_pendsv_store:
    str r7, [r6]
    .global probe_after_pendsv_store
probe_after_pendsv_store:
    dsb
    isb
    nop
    nop
    .global probe_after_pendsv_end
probe_after_pendsv_end:
    b case_returned

trigger_sub_sp:
    .global probe_sub_sp_site
probe_sub_sp_site:
    sub sp, sp, #SUB_SP_BYTES
    .global probe_store_below_site
probe_store_below_site:
    str r0, [sp]
    add sp, sp, #SUB_SP_BYTES
    b case_returned

case_returned:
    mrs r2, control
    bic r2, r2, #(CONTROL_SPSEL | CONTROL_FPCA)
    msr control, r2
    isb
    movs r0, #0
    pop {r4-r11, pc}
    .ltorg
    .size probe_run_case, . - probe_run_case

@ SVC / PendSV: 積めたときだけ来る。帰ってスレッドを続けさせる。
    .global probe_trap_entry
    .type probe_trap_entry, %function
    .thumb_func
probe_trap_entry:
    ldr r0, =probe_trap_seen
    mrs r1, psp
    mrs r2, ipsr
    str r1, [r0]
    str lr, [r0, #4]
    str r2, [r0, #8]
    bx lr
    .ltorg
    .size probe_trap_entry, . - probe_trap_entry

@ fault 入口: r0-r3, r12 をまだ誰も触っていない状態で MSP に退避し、
@ FP の遅延保存が帯へ書きに行かないよう LSPACT を落としてから C へ。
@ MSP 上の並び: fpccr, fpcar, r0, r1, r2, r3, r12, exc_return
    .global probe_fault_entry
    .type probe_fault_entry, %function
    .thumb_func
probe_fault_entry:
    push {r0-r3, r12, lr}
    ldr r0, =FPCCR
    ldr r1, [r0]
    ldr r2, =FPCAR
    ldr r2, [r2]
    push {r1, r2}
    bic r1, r1, #FPCCR_LSPACT
    str r1, [r0]
    dsb
    isb
    mov r0, sp
    bl probe_fault_record
    b .
    .ltorg
    .size probe_fault_entry, . - probe_fault_entry
