// ARMv8-M (Cortex-M33) の文脈退避・復帰。旧参照実装 (svc_asm_handler.S) の
// 実機検証済みコードを移植したもの。シンボル名だけ
// shizuku_* に付け替えてある。
.syntax unified
.cpu cortex-m33
#if defined(__ARM_FP)
.fpu fpv5-sp-d16   // .cpu 指定は FPU を含まないため、vstmia/vldmia 用に明示する
#endif
.thumb
// ARMv8-M は SVC 経路を SRAM に置くのが既定 (internal_headers/shizuku/hot.hpp と同じ規則)。
#if defined(__ARM_ARCH_8M_MAIN__) && !defined(SHIZUKU_SVC_IN_RAM)
#define SHIZUKU_SVC_IN_RAM 1
#endif
#ifndef SHIZUKU_RP2350_SVC_BREAKDOWN
#define SHIZUKU_RP2350_SVC_BREAKDOWN 0
#endif
.macro BREAKDOWN_PROBE point
#if SHIZUKU_RP2350_SVC_BREAKDOWN
    push {r0-r3, r12, lr}
    mov  r1, lr
    mov  r2, r0
    movs r0, \point
    bl   shizuku_svc_breakdown_probe
    pop  {r0-r3, r12, lr}
#endif
.endm
.macro SERVICE_PROFILE hook
#if SHIZUKU_KERNEL_SERVICE_PROFILE
    push {r0-r3,r12,lr}
    bl \hook
    pop {r0-r3,r12,lr}
#endif
.endm

// context_t のオフセット。shizuku/archs/armv8m.hpp の static_assert と一致させること。
//   0..28 : r4-r11
//   32    : sp (PSP)
//   36    : exc_return (キャッシュした EXC_RETURN)
//   40    : fp[16] (S16-S31 退避域)
.equ CTX_EXC_RETURN, 36
.equ CTX_FP,         40
.equ CTX_PSPLIM,     104  // armv8m.hpp context_t::psplim と一致
.equ CTX_CONTROL,    108  // armv8m.hpp context_t::control と一致

#if defined(__ARM_FP)
// コア別の「FP レジスタに以前の値が残っている」印。
.section .bss.shizuku_armv8m_fp_dirty, "aw", %nobits
.global shizuku_armv8m_fp_dirty
shizuku_armv8m_fp_dirty:
    .space 2
.text
#endif

// r0 (保存した context) はそのまま dispatch へ渡す。
.macro MARK_FP_DIRTY
#if defined(__ARM_FP)
    movw r1, #:lower16:shizuku_armv8m_fp_dirty
    movt r1, #:upper16:shizuku_armv8m_fp_dirty
    mov.w r2, #0xd0000000         // SIO CPUID
    ldr  r2, [r2]
    movs r3, #1
    strb r3, [r1, r2]
#endif
.endm

// ---------------------------------------------------------------------------
// CTX_SAVE — 現在スレッドの context_t へ {r4-r11, PSP, EXC_RETURN, 遅延 S16-S31}
// を退避する。入口条件: lr = EXC_RETURN (例外入口直後)。出口: r0 = context 先頭。
// ---------------------------------------------------------------------------
.macro CTX_SAVE
    push {r1, lr}                 // Keep MSP 8-byte aligned across the C++ call
    bl   shizuku_current_context  // r0 = 現在スレッドの context 先頭

    // 整数 callee-saved と PSP を退避
    stmia r0!,{r4-r7}             // ctx[0..3] = r4-r7 ; r0 += 16
    mov  r1,r8
    mov  r2,r9
    mov  r3,r10
    mov  r4,r11
    mrs  r5,PSP
    stmia r0!,{r1-r5}             // ctx[4..8] = r8,r9,r10,r11,PSP ; r0 = base+36
    add  r0, #-36                 // r0 を context 先頭へ巻き戻す

    pop  {r1, r2}
    mov  r1, r2                   // r1 = saved EXC_RETURN (first word is scratch)
    str  r1,[r0, #CTX_EXC_RETURN] // ctx->exc_return = EXC_RETURN

#if defined(__ARM_FP)
    // EXC_RETURN bit4 == 0 なら拡張(FP)フレーム。S16-S31 を退避する。
    // (この vstmia 自体が FP 命令なので、遅延スタッキングされていた呼び出し元
    //  フレームの push を完了させる。)
    tst.w r1, #0x10
    bne  1f                       // bit4=1 → FP 無し。退避スキップ
    add.w r1, r0, #CTX_FP         // r1 = &ctx->fp[0]
    vstmia r1!, {s16-s31}
    // このコアの FP レジスタにはこのスレッドの値が残る。次に基本フレームへ復帰するとき消す。
    MARK_FP_DIRTY
1:
#endif
.endm

// ---------------------------------------------------------------------------
// CTX_RESTORE — shizuku_current_context を再取得し (dispatch が別スレッドへ
// 切替えたかもしれない)、context_t から復元して例外復帰する。
// ---------------------------------------------------------------------------
.macro CTX_RESTORE svc=0
    // ★GDB stub の 1 命令実行はここで立てる。「次の 1 命令」はこの直後に
    //   復帰する文脈のものと確定しているので、対象を取り違えない
    //   (立てる場所を間違えると「呼び出し側自身が刻まれる」— 実測で踏んだ)。
    bl   shizuku_arm_prepare_restore
    .if \svc
    BREAKDOWN_PROBE 3
    .endif
    // ★Q8 (DESIGN §11.3)。同じ理由で「次に復帰する文脈が確定した今」書く。
    .if \svc
    BREAKDOWN_PROBE 4
    .endif
    .if \svc
    BREAKDOWN_PROBE 5
    .endif

    // 整数 callee-saved と PSP を復元
    ldmia r0!,{r4-r7}             // r4-r7 ; r0 += 16
    ldmia r0!,{r1-r3}             // r8,r9,r10 ; r0 += 12
    mov  r8,r1
    mov  r9,r2
    mov  r10,r3
    ldmia r0!,{r1-r2}             // r11,PSP ; r0 = base+36
    mov  r11,r1
    msr  PSP,r2

    ldr  r3,[r0]                  // r3 = ctx->exc_return (r0 は base+36)

    // スタック上限を復元 (スレッドごと不変なので restore のみ。PSP がここを下回ると
    // UsageFault→HardFault でスタックオーバーフローを即検出)。
    ldr  r1,[r0, #(CTX_PSPLIM - CTX_EXC_RETURN)]
    msr  PSPLIM, r1

    // CONTROL.nPRIV を復元。bit0(nPRIV) だけを ctx->control の値へ差し替える
    // read-modify-write — MRS で読んだ「現在の」CONTROL を土台にすることで、
    // bit1(SPSEL, 常に1で不変) と bit2(FPCA, ハードウェアが遅延 FPU 文脈で管理) を
    // 絶対に壊さない。r0/r3 (context 先頭+36 / exc_return) は温存必須。
    ldr  r1,[r0, #(CTX_CONTROL - CTX_EXC_RETURN)]
    mrs  r2, CONTROL
    bic  r2, r2, #1
    and  r1, r1, #1
    orr  r2, r2, r1
    msr  CONTROL, r2
    // ISB は置かない: この後の例外復帰が文脈同期イベントで、nPRIV はスレッドモードにだけ効く
    // (ハンドラモードは常に特権)。FPCA は上の read-modify-write で保たれる。

#if defined(__ARM_FP)
    // 復帰対象が拡張(FP)フレームなら S16-S31 を復元する。
    tst.w r3, #0x10
    bne  2f                       // bit4=1 → FP 無し
    add  r0, #4                   // r0 = base+40 = &ctx->fp[0]
    vldmia r0!, {s16-s31}
    b    3f
2:
    // FPCA=0 で走るスレッドから見た s16-s31 は 0。このコアが汚れていれば s0-s31 を消す
    // (汚れの印はコア別)。
    movw r1, #:lower16:shizuku_armv8m_fp_dirty
    movt r1, #:upper16:shizuku_armv8m_fp_dirty
    mov.w r2, #0xd0000000         // SIO CPUID
    ldr  r2, [r2]
    ldrb r0, [r1, r2]
    cbz  r0, 3f
    movs r0, #0
    strb r0, [r1, r2]
    .irp n, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15
    vmov d\n, r0, r0
    .endr
3:
#endif

    .if \svc
    BREAKDOWN_PROBE 6
    SERVICE_PROFILE shizuku_service_handler_end
    .endif
    mov  lr, r3                   // LR = 復帰対象の EXC_RETURN
    bx   lr                       // 例外復帰
.endm

// ---------------------------------------------------------------------------
// Compatibility symbol only. The vector points directly at the C++ handler.
// ---------------------------------------------------------------------------
#if defined(SHIZUKU_SVC_IN_RAM) && SHIZUKU_SVC_IN_RAM
.section .time_critical.shizuku_svc_entry, "ax", %progbits
#endif
.thumb_func
.global shizuku_armv8m_svc_entry
.align 8
.type shizuku_armv8m_svc_entry, %function
shizuku_armv8m_svc_entry:
    b    shizuku_armv8m_svc_handler
.size shizuku_armv8m_svc_entry, .-shizuku_armv8m_svc_entry

// ---------------------------------------------------------------------------
// PendSV 入口 (時限実行権の期限回収 = 最低優先度の遅延切替例外)。退避/復元は
// SVC と完全同型 (遅延 FPU 退避含む)。
// ---------------------------------------------------------------------------
.thumb_func
.global shizuku_armv8m_pendsv_entry
.align 2
.type shizuku_armv8m_pendsv_entry, %function
shizuku_armv8m_pendsv_entry:
    CTX_SAVE
    bl   shizuku_pendsv_dispatch  // shizuku_pendsv_dispatch(context = r0)
    CTX_RESTORE
.size shizuku_armv8m_pendsv_entry, .-shizuku_armv8m_pendsv_entry

#if defined(SHIZUKU_SVC_IN_RAM) && SHIZUKU_SVC_IN_RAM
.text
#endif
// ---------------------------------------------------------------------------
// 戻り口 — ハンドラが普通に return するとここへ落ちる (カーネルが lr に載せる)。
// 自分の枠を 1 枚ぶん巻き戻す。
//   r0 = 呼び先の戻り値 (C の return 値がそのまま乗っている)
// ★ここでは callee-saved を信用しない。a4 の marker は syscall frame に退避され、
//   dispatch が ledger の unwind floor へ置き換える。
//
// ★stub image (shizuku_armv8m_stub_image_begin..end): call_entry / return_stub / float / double と、
//   失敗口の literal を 1 本の連続領域にした位置独立のコード。外へ出る参照は
//   (a) image 内の pc 相対 (adr.w / b / ldr literal) と (b) literal の絶対アドレス (カーネルの
//   shizuku_return_stub_failed、コピーしても変わらない) だけ。だから SRAM へそのままコピーして
//   「そのオブジェクト専用の stub」にできる (ARCH::install_object_stubs)。flash 上の本体は
//   従来どおり静的オブジェクトの既定の stub。コピー先は呼び先が U で実行する窓の中 (W^X) に置くこと。
// ---------------------------------------------------------------------------
.balign 4
.global shizuku_armv8m_stub_image_begin
.type shizuku_armv8m_stub_image_begin, %object
shizuku_armv8m_stub_image_begin:
.thumb_func
.global shizuku_armv8m_call_entry
.type shizuku_armv8m_call_entry, %function
shizuku_armv8m_call_entry:
    sub   sp, sp, #8      // AAPCS fifth argument; keep SP 8-byte aligned
    str   r12, [sp]
    mov   r12, lr         // kernel supplied the actual entry in LR
    // 戻り口は同じ image 内の return_stub (pc 相対。+1 は Thumb ビット)。ldr = の literal だと
    // image の外 (flash) を読んでしまい、コピーした意味がなくなる。
    adr.w lr, .Lstub_return_stub + 1
    bx    r12
.size shizuku_armv8m_call_entry, .-shizuku_armv8m_call_entry

.thumb_func
.global shizuku_armv8m_return_stub
.align 2
.type shizuku_armv8m_return_stub, %function
shizuku_armv8m_return_stub:
.Lstub_return_stub:
    mov   r2, r0        // a2 = 戻り値
    mrs   r3, control
    tst   r3, #4
    beq   .Lreturn_no_fp
    movs  r3, #0
    vmov  s0, r3
    vmov  s1, r3
    vmov  s2, r3
    vmov  s3, r3
    vmov  s4, r3
    vmov  s5, r3
    vmov  s6, r3
    vmov  s7, r3
    vmov  s8, r3
    vmov  s9, r3
    vmov  s10, r3
    vmov  s11, r3
    vmov  s12, r3
    vmov  s13, r3
    vmov  s14, r3
    vmov  s15, r3
    vmsr  fpscr, r3
.Lreturn_no_fp:
.Lreturn_exit:
    movw  r12, #0xA55A  // RETURN_STUB_MARKER
.Lreturn_exit_marked:
    mov   r3, sp
    bic   r3, r3, #31
    mov   sp, r3          // EXIT does not return to this stack
    // converter と同じ 96B の枠 (converter の退避・カーネルの記録・caller の再開の像) を空けておく。
    // 最外の method の戻りは kobj へ回って dispatch の記録を積むことがあり、記録と像は ret_sp + 32 から書かれるため。
    sub   sp, sp, #96
    movs  r1, #1        // legacy one-pop notification
    movs  r3, #0        // a3 = エラーコード 0 (成功)
    movs  r0, #2        // a0 = RETURN (kernel_abi.hpp と static_assert で両縛り)
    svc   0
    // 戻ってきた = 巻き戻しが弾かれた。r0/r1 (error, depth) はそのまま渡す。b だと到達距離の外 (コピー先から
    // flash のカーネルまで) になり得るので、image 内の literal 経由で絶対アドレスへ飛ぶ (r2 は空いている)。
    ldr   r2, .Lstub_failed_target
    bx    r2

// FP results occupy s0 or s0/s1. All other lower registers and FPSCR are
// cleared after the ordinary C++ body's AAPCS epilogue has completed.
.thumb_func
.global shizuku_armv8m_return_float_stub
.type shizuku_armv8m_return_float_stub, %function
shizuku_armv8m_return_float_stub:
    mrs   r3, control
    tst   r3, #4
    beq   .Lreturn_fp_exit
    movs  r3, #0
    vmov  s1, r3
    b     .Lreturn_fp_scrub_s2
.size shizuku_armv8m_return_float_stub, .-shizuku_armv8m_return_float_stub

.thumb_func
.global shizuku_armv8m_return_double_stub
.type shizuku_armv8m_return_double_stub, %function
shizuku_armv8m_return_double_stub:
    mrs   r3, control
    tst   r3, #4
    beq   .Lreturn_fp_exit
    movs  r3, #0
.Lreturn_fp_scrub_s2:
    vmov  s2, r3
    vmov  s3, r3
    vmov  s4, r3
    vmov  s5, r3
    vmov  s6, r3
    vmov  s7, r3
    vmov  s8, r3
    vmov  s9, r3
    vmov  s10, r3
    vmov  s11, r3
    vmov  s12, r3
    vmov  s13, r3
    vmov  s14, r3
    vmov  s15, r3
    vmsr  fpscr, r3
    movs  r2, #0
    movw  r12, #0xA55B  // RETURN_STUB_MARKER_FP: s0 / s1 を caller へ渡す
    b     .Lreturn_exit_marked
.Lreturn_fp_exit:
    movs  r2, #0
    b     .Lreturn_exit
.size shizuku_armv8m_return_double_stub, .-shizuku_armv8m_return_double_stub

.balign 4
.Lstub_failed_target:
    .word shizuku_return_stub_failed
.global shizuku_armv8m_stub_image_end
.type shizuku_armv8m_stub_image_end, %object
shizuku_armv8m_stub_image_end:

// ---------------------------------------------------------------------------
// DebugMonitor の入口。フォールトとまったく同じ形にしてある —
// 「止めて別のスレッドへ切り替えて復帰する」は既にある経路なので、増やさない。
// ---------------------------------------------------------------------------
.thumb_func
.global shizuku_armv8m_debugmon_entry
.align 2
.type shizuku_armv8m_debugmon_entry, %function
shizuku_armv8m_debugmon_entry:
    CTX_SAVE
    MARK_FP_DIRTY                // 診断コード自身が FP を使い得る
    bl   shizuku_debug_dispatch
    CTX_RESTORE
.size shizuku_armv8m_debugmon_entry, .-shizuku_armv8m_debugmon_entry

// ---------------------------------------------------------------------------
// ブート時にスレッドスタック (PSP) へ移り、entry を呼ぶ。
//   r0 = スタック先頭 (高位), r1 = スタック下限, r2 = entry
// SP を差し替える処理をコンパイラに任せると、切替後に SP 相対の局所変数へ触って
// 壊れ得る。ここは全部 asm で書いて確定させる。entry が万一 return しても、
// blx の lr がすぐ下の無限ループを指すので暴走しない。
// ---------------------------------------------------------------------------
.thumb_func
.global shizuku_armv8m_enter_thread_mode
.align 2
.type shizuku_armv8m_enter_thread_mode, %function
shizuku_armv8m_enter_thread_mode:
    msr  PSPLIM, r1
    msr  PSP, r0
    movs r3, #2         // CONTROL: SPSEL=1 (スレッドは PSP), nPRIV=0 (特権)
    msr  CONTROL, r3
    isb
    blx  r2
1:  b    1b

// ---------------------------------------------------------------------------
// フォールト入口。**普通の例外と同じ退避/復帰経路に乗せる**のが肝で、これにより
// 「落ちたスレッドを止めて別のスレッドへ切り替えて復帰する」が特別扱い無しにできる。
// 落ちた文脈も一度は退避する (捨てる予定でも、経路を分けない方が壊れにくい)。
// ---------------------------------------------------------------------------
.thumb_func
.global shizuku_armv8m_fault_entry
.align 2
.type shizuku_armv8m_fault_entry, %function
shizuku_armv8m_fault_entry:
#if SHIZUKU_RP2350_BOOT_DIAG
    // Boot faults can precede kernel/context initialization. Capture the raw
    // hardware frame before CTX_SAVE asks the kernel for a current thread.
    // The board hook returns for expected Thread/PSP fault selftests.
    push {r0-r3, r12, lr}
    mov  r0, lr
    tst  r0, #4
    ite  eq
    mrseq r1, msp
    mrsne r1, psp
    it   eq
    addeq r1, r1, #24  // original MSP, before our aligned save
    bl   shizuku_rp2350_boot_fault
    pop  {r0-r3, r12, lr}
#endif
#if defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
    // 診断専用: CTX_SAVE (PSP へ積む) より前に、fault の素性だけを MSP 上の C で記録する。
    push {r0-r3, r12, lr}
    mov  r0, lr
    mrs  r1, psp
    bl   shizuku_selftest_fault_pre
    pop  {r0-r3, r12, lr}
#endif
    CTX_SAVE
    MARK_FP_DIRTY                // 診断コード自身が FP を使い得る
    bl   shizuku_fault_dispatch   // 報告 + 停止 + 切替 (現在文脈を差し替える)
    CTX_RESTORE
.size shizuku_armv8m_fault_entry, .-shizuku_armv8m_fault_entry

// ---------------------------------------------------------------------------
// ブート時にスレッドスタック (PSP) へ移り、entry を呼ぶ。
//   r0 = スタック先頭 (高位), r1 = スタック下限, r2 = entry
// SP を差し替える処理をコンパイラに任せると、切替後に SP 相対の局所変数へ触って
// 壊れ得る。ここは全部 asm で書いて確定させる。entry が万一 return しても、
// blx の lr がすぐ下の無限ループを指すので暴走しない。
