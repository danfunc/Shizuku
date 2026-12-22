#!/usr/bin/env python3
"""Source ABI invariants; this does not claim execution on a C6."""
import re
from pathlib import Path
root = Path(__file__).absolute().parents[2]
layout = (root / 'arch/riscv/rv32_frame.h').read_text()
# Generic RV32 save/restore/CSR/mret/first-return/return stub (arch side).
asm = (root / 'arch/riscv/rv32_trap.S').read_text()
# C6-only 256B vector table with 32 slots that enter the generic entry (chip side).
vectors = (root / 'chips/esp32_c6/c6_vectors.S').read_text()
header = (root / 'arch/riscv/rv32.hpp').read_text()
offsets = dict((k, int(v)) for k, v in re.findall(r'#define RV32_F_(\w+) (\d+)', layout))
assert sorted(offsets.values()) == list(range(0, 144, 4))
assert '#define RV32_FRAME_BYTES 144' in layout
assert '#define RV32_MSTATUS_MPP 0x1800' in layout and '#define RV32_MSTATUS_MPIE 0x80' in layout
for name in offsets:
    reg = name.lower()
    assert f'offsetof(exception_frame_t, {reg}) == RV32_F_{name}' in header
    if reg in {'mepc', 'mstatus', 'mcause', 'mtval', 'reserved0', 'reserved1'}:
        continue
    assert f'sw {reg}, RV32_F_{name}(sp)' in asm
    assert f'lw {reg}, RV32_F_{name}(sp)' in asm
for csr in ('mepc', 'mstatus', 'mcause', 'mtval'):
    assert f'csrr t0, {csr}\n  sw t0, RV32_F_{csr.upper()}(sp)' in asm
assert 'csrw mepc, t0' in asm and 'csrw mstatus, t0' in asm and 'mret' in asm
# Vector table: 256B aligned, norvc, 32 slots, every slot enters the generic entry.
assert '.balign 256' in vectors and '.option norvc' in vectors and '.rept 32' in vectors
assert '  j shizuku_rv32_trap_entry\n.endr' in vectors
assert 'shizuku_rv32_trap_entry:' in asm and '.option norvc' in asm
# ハンドラ (jalr t1) の前後の stack / mscratch の手順は macro (RV32_ENTER/LEAVE_HANDLER_STACK) で、U-mode 無効の列は
# 従来のまま (mscratch を読んで 0 でなければ sp を替え、戻りで書き戻す)。
_umode_head, _plain_head = asm.split('shizuku_rv32_trap_entry:')[1].split('.Lrv32_is_ecall:')[0].split('#else')
_enter = lambda blk: blk.split('.macro RV32_ENTER_HANDLER_STACK\n')[1].split('.endm')[0]
_leave = lambda blk: blk.split('.macro RV32_LEAVE_HANDLER_STACK\n')[1].split('.endm')[0]
assert 'csrrw t0, mscratch, zero\n  beqz t0, 1f\n  mv sp, t0' in _enter(_plain_head)
assert 'sw t0, 0(sp)' in _enter(_plain_head) and 'lw t0, 0(sp)\n' in _leave(_plain_head)
assert 'csrw mscratch, t0' in _leave(_plain_head)
# 呼ぶ関数は t1 経由 (割込み・例外 = shizuku_rv32_trap_dispatch、ECALL = 番号の表の要素)。
assert 'la t1, shizuku_rv32_trap_dispatch\n.Lrv32_save_done:' in asm
# 呼出しは macro の間 (入る→jalr→戻す)。
tail = asm.split('.Lrv32_save_done:')[1].split('mv sp, a0')[0]
assert tail.index('RV32_ENTER_HANDLER_STACK') < tail.index('jalr t1') < tail.index('RV32_LEAVE_HANDLER_STACK')
# U-mode 有効の列: ハンドラの前後に mscratch の操作は無い。それが成り立つ理由 (mscratch nesting の不変条件) を 3 つ縛る。
#  (1) ハンドラへ入る時点で mscratch は 0: U からは .Lrv32_from_umode で csrrw t0, mscratch, zero、M からは
#      先頭の csrrw sp, mscratch, sp が 0 を読み、同じ csrrw で 0 のまま元に戻した。
#  (2) どの出口も復帰先に応じて自分で mscratch を書く (戻りの書き戻しに頼らない)。
#  (3) 入れ子のトラップ (M から) は sp を替えず、元のスタック (カーネルスタック上) に枠を取る。
assert 'mscratch' not in _enter(_umode_head) and 'mscratch' not in _leave(_umode_head)
assert 'addi sp, sp, -16' in _enter(_umode_head) and 'sw a0, 4(sp)' in _enter(_umode_head)
_u_entry = asm.split('shizuku_rv32_trap_entry:')[1].split('.Lrv32_from_umode:')[0]
assert 'csrrw sp, mscratch, sp\n  bnez sp, .Lrv32_from_umode' in _u_entry
assert _u_entry.split('bnez sp, .Lrv32_from_umode')[1].lstrip().startswith('// mscratch == 0') and \
    'csrrw sp, mscratch, sp\n  addi sp, sp, -RV32_FRAME_BYTES' in _u_entry  # M: 0 のまま sp を元に戻す
assert 'csrrw t0, mscratch, zero' in asm.split('.Lrv32_from_umode:')[1].split('.Lrv32_check_cause:')[0]
_umode_asm = asm.replace(_plain_head, '')
for _label in ('.Lrv32_exit_ecall:', '.Lrv32_exit_scrub:', '.Lrv32_exit_entry:'):
    _blk = _umode_asm.split(_label)[1].split('mret')[0]
    assert 'csrw mscratch, zero' in _blk, _label
for _label in ('.Lrv32_umode_exit_entry:', '.Lrv32_umode_exit_ecall:', '.Lrv32_umode_exit_scrub:'):
    _blk = asm.split(_label)[1].split('mret')[0]
    assert 'lw t0, RV32_F_RESERVED1(sp)\n  csrw mscratch, t0' in _blk, _label
_full = asm.split('shizuku_rv32_restore:')[1].split('.Lrv32_exit_ecall:')[0].split('1:\n  lw t0, RV32_F_MEPC(sp)')[1]
assert 'lw t0, RV32_F_RESERVED1(sp)\n  csrw mscratch, t0' in _full
# ECALL: mepc を asm で進め (route_trap の ecall 枝に頼らない)、a0 の番号で表を引き、範囲外は 0 番。
ecall = asm.split('.Lrv32_full_save:')[0]
assert 'addi t0, t0, 4\n  sw t0, RV32_F_MEPC(sp)' in ecall
assert 'li t0, RV32_ECALL_TABLE_ENTRIES\n  bltu a0, t0, .Lrv32_ecall_in_range\n  li a0, 0\n' in ecall
assert 'slli a0, a0, 2\n  la t1, shizuku_rv32_ecall_table\n  add t1, t1, a0\n  lw t1, 0(t1)\n  j .Lrv32_save_done' in ecall
assert '#define RV32_ECALL_TABLE_ENTRIES 35' in layout
# 戻りの出口は 3 つ (カーネルはルータに徹し、レジスタは素通し。.handoff/v3-design-notes.md §5g):
#   RV32_TAG_ECALL       ECALL の普通の戻り。mepc / mstatus / a0 / a1 だけを読み、何も消さない。
#   RV32_TAG_ECALL_SCRUB callee が自分の意思で戻らない巻き戻し・別スレッドの再開。読むのは同じ 4 つで、
#                        ra・t*・a2-a7・s* を全部 0 に消す (gp / tp は caller stub が戻った直後に自分の
#                        値を入れ直すので触らない)。
#   RV32_TAG_ENTRY       呼び先の入口。ra と a0-a7 を読み、何も消さない。
# 再開フレーム (call_resume) は mepc / mstatus / 目印だけを書くので、消去はこの出口の仕事。
assert '#define RV32_TAG_ECALL 11' in layout and '#define RV32_TAG_ENTRY 0x100' in layout
assert '#define RV32_TAG_ECALL_SCRUB 0x101' in layout
assert '#define RV32_TAG_U_ENTRY 0x110' in layout
assert '#define RV32_TAG_U_ECALL 0x111' in layout
assert '#define RV32_TAG_U_SCRUB 0x112' in layout
restore = asm.split('shizuku_rv32_restore:')[1].split('.Lrv32_exit_ecall:')[0]
assert 'beq t0, t1, .Lrv32_exit_ecall' in restore and 'beq t0, t1, .Lrv32_exit_entry' in restore
assert 'li t1, RV32_TAG_ECALL_SCRUB\n  beq t0, t1, .Lrv32_exit_scrub' in restore
assert 'li t1, RV32_TAG_U_ENTRY\n  beq t0, t1, .Lrv32_umode_exit_entry' in restore
assert 'li t1, RV32_TAG_U_SCRUB\n  beq t0, t1, .Lrv32_umode_exit_scrub' in restore
assert 'li t1, RV32_TAG_U_ECALL\n  beq t0, t1, .Lrv32_umode_exit_ecall' in restore
# 判定の順: M の ECALL / ENTRY が先頭 (M→M を悪化させない)、次に U の往復の U_ENTRY / U_ECALL、まれな SCRUB 系はその後。
_tag_order = [restore.index(f'beq t0, t1, {label}') for label in (
    '.Lrv32_exit_ecall', '.Lrv32_exit_entry', '.Lrv32_umode_exit_entry', '.Lrv32_umode_exit_ecall',
    '.Lrv32_exit_scrub', '.Lrv32_umode_exit_scrub')]
assert _tag_order == sorted(_tag_order), _tag_order
# U-mode off の列にも SCRUB の判定が残る (#else 側)。
assert restore.split('#else')[1].split('#endif')[0].count('beq t0, t1, .Lrv32_exit_scrub') == 1
exit_ecall = asm.split('.Lrv32_exit_ecall:')[1].split('// ---- ECALL からの戻り (RV32_TAG_ECALL_SCRUB')[0]
assert sorted(re.findall(r'lw (\w+), RV32_F_(\w+)\(sp\)', exit_ecall)) == sorted(
    [('t0', 'MEPC'), ('t0', 'MSTATUS'), ('a0', 'A0'), ('a1', 'A1')])
assert not re.findall(r'mv (\w+), zero', exit_ecall)  # 素通しの出口は何も消さない
assert exit_ecall.rstrip().endswith('mret')
exit_scrub = asm.split('.Lrv32_exit_scrub:')[1].split('// ---- 呼び先の入口')[0]
assert sorted(re.findall(r'lw (\w+), RV32_F_(\w+)\(sp\)', exit_scrub)) == sorted(
    [('t0', 'MCAUSE'), ('a2', 'A2'), ('t0', 'MEPC'), ('t0', 'MSTATUS'), ('a0', 'A0'), ('a1', 'A1')])
assert 'mv a2, zero\n  lw t0, RV32_F_MCAUSE(sp)\n  li t1, RV32_TAG_TIME\n  bne t0, t1, 2f\n  lw a2, RV32_F_A2(sp)\n2:' in exit_scrub
cleared = set(re.findall(r'mv (\w+), zero', exit_scrub))
expected_cleared = {'ra', *(f't{i}' for i in range(7)), *(f'a{i}' for i in range(2, 8)),
                    *(f's{i}' for i in range(12))}
assert cleared == expected_cleared, sorted(cleared ^ expected_cleared)
assert exit_scrub.rstrip().endswith('mret')
exit_entry = asm.split('.Lrv32_exit_entry:')[1].split('// ---- U-mode 高速出口')[0]
assert sorted(re.findall(r'lw (\w+), RV32_F_(\w+)\(sp\)', exit_entry)) == sorted(
    [('t0', 'MEPC'), ('t0', 'MSTATUS'), ('ra', 'RA')] + [(f'a{i}', f'A{i}') for i in range(8)])
assert not re.findall(r'mv (\w+), zero', exit_entry)  # 入口も何も消さない
assert exit_entry.rstrip().endswith('mret')
# U-mode 高速出口: 復帰先特権 U-mode 時に mscratch に trusted stack cursor、sp に U-mode sp を復帰
u_exit = asm.split('// ---- U-mode 高速出口 (RV32_TAG_U_*)')[1].split('.size shizuku_rv32_trap_entry')[0]
assert 'csrw mscratch, t0' in u_exit
assert 'lw t0, RV32_F_RESERVED0(sp)' in u_exit
# U-mode 戻り出口 (RV32_TAG_U_ECALL / RV32_TAG_U_SCRUB):
# callee と caller は相互不信のため、通常 return でも a0/a1 以外 (ra, t0-t6, a2-a7, s0-s11) を zero に消去。
# また mscratch 設定に t0 を使った後、mret 直前に t0 を zero に消去し、kernel 領域アドレスの漏洩を防ぐ。
for _u_label in ('.Lrv32_umode_exit_ecall:', '.Lrv32_umode_exit_scrub:'):
    _u_blk = asm.split(_u_label)[1].split('mret')[0]
    _u_cleared = set(re.findall(r'mv (\w+), zero', _u_blk))
    assert _u_cleared == expected_cleared, (_u_label, sorted(_u_cleared ^ expected_cleared))
    assert ('csrw mscratch, t0\n'
            '  sw zero, RV32_F_RESERVED1(sp)\n'
            '  lw t0, RV32_F_RESERVED0(sp)\n'
            '  sw zero, RV32_F_RESERVED0(sp)\n'
            '  mv sp, t0\n'
            '  mv t0, zero') in _u_blk, _u_label

# U 出口での frame 各語のゼロ化 (sw zero, OFF(sp)) の存在と順序を検証
for _u_label, _expected_zero_order in (
    ('.Lrv32_umode_exit_entry:', ['MEPC', 'MSTATUS', 'RA', 'A0', 'A1', 'A2', 'A3', 'A4', 'A5', 'A6', 'A7', 'RESERVED1', 'RESERVED0']),
    ('.Lrv32_umode_exit_ecall:', ['A2', 'MEPC', 'MSTATUS', 'MCAUSE', 'A0', 'A1', 'RESERVED1', 'RESERVED0']),
    ('.Lrv32_umode_exit_scrub:', ['A2', 'MEPC', 'MSTATUS', 'MCAUSE', 'A0', 'A1', 'RESERVED1', 'RESERVED0']),
):
    _blk = asm.split(_u_label)[1].split('mret')[0]
    _zeroed = re.findall(r'sw\s+zero,\s+RV32_F_(\w+)\(sp\)', _blk)
    assert _zeroed == _expected_zero_order, (_u_label, _zeroed, _expected_zero_order)
# The third word is loaded only for the dedicated clock reply. Ordinary U
# returns keep a2 zero; clock replies also erase that word from the frame.
_time_exit = asm.split('.Lrv32_umode_exit_scrub:')[1].split('mret')[0]
assert 'mv a2, zero\n  lw t0, RV32_F_MCAUSE(sp)\n  li t1, RV32_TAG_U_TIME\n  bne t0, t1, 2f\n  lw a2, RV32_F_A2(sp)\n  sw zero, RV32_F_A2(sp)\n2:' in _time_exit
assert 'li t1, RV32_TAG_U_TIME\n  beq t0, t1, .Lrv32_umode_exit_ecall' in restore
assert 'li t1, RV32_TAG_TIME\n  beq t0, t1, .Lrv32_exit_scrub' in restore
# U caller の再開フレームは user stack (caller の ret_sp - 144) 上に作られ、callee の窓 [sp-256, sp) に入る。
# call_resume_at / set_unprivileged_resume_metadata が書く語 (+ 戻り値 a0/a1) は、U 出口 (ecall / scrub) が
# 全部 sw zero で消さなければならない (残ると caller に非 0 の語が見える。目印 mcause=0x111 が残った実機不具合の再発防止)。
_resume_src = header.split('static exception_frame_t *call_resume_at(')[1].split('\n  }\n')[0] + \
    header.split('static void set_unprivileged_resume_metadata(')[1].split('\n  }\n')[0]
_written = {m.upper() for m in re.findall(r'frame(?:->|\.)(\w+)\s*(?:=|&=|\|=)[^=]', _resume_src)} | {'A0', 'A1'}
assert {'MEPC', 'MSTATUS', 'MCAUSE', 'RESERVED0', 'RESERVED1'} <= _written, _written
for _u_label in ('.Lrv32_umode_exit_ecall:', '.Lrv32_umode_exit_scrub:'):
    _zeroed_set = set(re.findall(r'sw\s+zero,\s+RV32_F_(\w+)\(sp\)', asm.split(_u_label)[1].split('mret')[0]))
    assert _written <= _zeroed_set, (_u_label, sorted(_written - _zeroed_set))
# 再開フレームを作るのは call_resume_at (STACK 方式の戻りも、ここへ来る)。
call_resume = header.split('static exception_frame_t *call_resume_at(')[1].split('\n  }\n')[0]
assert 'frame->mcause = scrub ? RV32_TAG_ECALL_SCRUB : RV32_TAG_ECALL' in call_resume
assert 'frame->mepc = pc' in call_resume
assert '*frame = {}' not in call_resume
# 別スレッドへ切り替わった再開は、ECALL で止まっていたフレームだけ消去の目印に替える。
scrub_on_switch = header.split('static void scrub_on_switch(')[1].split('\n  }\n')[0]
assert 'frame->mcause == RV32_TAG_ECALL' in scrub_on_switch
assert 'frame->mcause = RV32_TAG_ECALL_SCRUB' in scrub_on_switch
assert 'mv sp, a0\n  j shizuku_rv32_restore' in asm
assert 'shizuku_rv32_restore:' in asm and 'call shizuku_rv32_return_failed' in asm
assert 'shizuku_rv32_return_stub:' in asm and 'shizuku_rv32_first_return:' in asm
assert 'mv a2, a0' in asm and 'ecall' in asm
# Entry marker must not destroy ring.magic before retention validation.
diag = (root / 'modules/esp_idf_support/firmware/main/early_diag.c').read_text()
begin = diag.split('void shizuku_c6_early_diag_begin(void)')[1].split('void shizuku_c6_early_diag_writer_result')[0]
assert 'shizuku_c6_early_diag_log.magic = SHIZUKU_C6_EARLY_DIAG_ENTRY_MAGIC' not in begin
assert begin.index('shizuku_c6_early_diag_progress = SHIZUKU_C6_EARLY_DIAG_ENTRY_MAGIC') < begin.index('esp_rom_get_reset_reason')

trap_src = (root / 'chips/esp32_c6/trap.cpp').read_text()
# U 境界の固有 PMP (4-9) は U へ戻る直前の context_to_frame が 1 回だけ書く。CALL (enter_u_object) と
# RETURN (switch_object_pmp) は同じ 8 本と fence を重ねて書かない。書かれる bounds は変わらない。
# 固有 PMP は共通の表の activate が chip の write_object_image を呼んで書く。呼ぶのは context_to_frame の 1 か所で、
# trap.cpp は CSR の書込みを直接呼ばない。
chip_hpp = (root / 'chips/esp32_c6/chip.hpp').read_text()
assert trap_src.count('switch_to_precomputed(') == 0
assert chip_hpp.count('pmp_controller::switch_to_precomputed(image.csr);') == 1
assert trap_src.count('c6_bounds_table::activate(') == 1
c2f = trap_src.split('SHIZUKU_HOT void context_to_frame(arch::context_t &c) {')[1].split('\nextern "C" void shizuku_c6_mark_boot_phase')[0]
act = c2f.split('if (!c6_bounds_table::activate(cur_obj, 0, check_stack_once)) {')[1].split('\n    }\n')[0]
assert 'stop(0xE004)' in act  # 未登録・書込み中の object は止まる
assert 'if (__builtin_expect(trampoline == 0, 0)) {' in c2f and 'if (f.mepc < code_base || f.mepc >= code_limit) {' in c2f
# 表を書き換える口は set / revoke / set_user_entry だけ。chip 側と selftest は列へ代入しない
# (登録し直すと版が進むので、古い窓は残らない。版の照合は object_bounds_table_test)。
column_store = r'c6_bounds_table::(version|image|bounds|programmed_id|programmed_version|user_entry|version_of|image_of)(\[[^\]]*\]|\([^()]*\)|<>)*(\.\w+(\[[^\]]*\])?)*\s*=(?!=)'
for rel in ('chips/esp32_c6/trap.cpp', 'source/selftest/c6_stage1_safety.cpp'):
    assert not re.search(column_store, (root / rel).read_text()), rel
# M へ戻る側は context_to_frame_to_m に分けてある (U へ入る側の枠を太らせない)。固有・固定の shadow は
# disable() の後と起動時にだけ 0 / nullptr へ戻り、U へ入る側 (c2f) では消さない。
to_m = trap_src.split('context_to_frame_to_m(arch::context_t &c, arch::exception_frame_t &f) {')[1].split('SHIZUKU_HOT void context_to_frame(')[0]
assert 'pmp_controller::disable()' in to_m and to_m.count('s_pmp_shadow = {};') == 1
assert to_m.count('c6_bounds_table::invalidate(0);') == 1 and 'invalidate(' not in c2f
assert 'pmp_controller::disable()' not in c2f and 's_pmp_shadow = {}' not in c2f
assert 'context_to_frame_to_m(c, f);' in c2f
assert trap_src.count('s_pmp_shadow = {};') == 3  # 宣言 + disable() の後 + 起動時
sw_obj = trap_src.split('void plic_vector_mode::switch_object_pmp(uint32_t object_id) {')[1].split('template <class Context, class Frame>')[0]
assert 'activate(' not in sw_obj and 'stop(0xE004)' in sw_obj  # 未知の caller は止まる
enter_obj = trap_src.split('void plic_vector_mode::enter_u_object(')[1].split('template void plic_vector_mode::enter_u_object')[0]
assert 'activate(' not in enter_obj and 'frame.ra = c6_bounds_table::user_entry_of(callee_id);' in enter_obj

assert '__attribute__((weak))' not in trap_src
assert 'shizuku_esp_ble_' not in trap_src
assert 'shizuku_freertos_' not in trap_src
assert 'SHIZUKU_IRQ_DELAY_US' not in trap_src
assert 'shizuku_rv32_trap_dispatch' in trap_src and 'shizuku_rv32_return_failed' in trap_src
# 別のスレッドへ切り替わりうる出口 (ecall_run、ecall の svc_dispatch、周辺割込み、タイマー) は、
# 再開するスレッドの素通しの出口を消去の出口に替える (切り替わる前のスレッドの値を見せない)。
# 切替えが起きない ecall_direct には無い (上で context_to_frame を禁じている)。
assert trap_src.count('const auto *const entered = context;') == 4
assert trap_src.count('if (context != entered) arch::scrub_on_switch(*context);') == 4
# U-mode selftest assembly follows the ECALL caller ABI: returning raw ECALL probes preserve RA.
stage1 = (root / 'source/selftest/c6_stage1_safety.cpp').read_text()
for label, next_label, ra_offset, frame_bytes in (
    ('.Lprobe_ecall', '.Lprobe_unpriv', 12, 16),
    ('.Lprobe_unpriv', '.Lprobe_caller_stack', 44, 48),
    ('.Lprobe_multi_trap_combo', '.Lprobe_u_to_u_call_1', 12, 16),
):
    block = stage1.split(f'"{label}:\\n"', 1)[1].split(f'"{next_label}:\\n"', 1)[0]
    ecall_pos = block.index('"  ecall\\n"')
    assert block.index(f'"  sw ra, {ra_offset}(sp)\\n"') < ecall_pos
    assert block.index(f'"  lw ra, {ra_offset}(sp)\\n"', ecall_pos) > ecall_pos
    assert block.index(f'"  addi sp, sp, {frame_bytes}\\n"', ecall_pos) < block.rindex('"  ret\\n"')
# U-to-U probe: ecall 通常 return / scrub で s0-s11, ra が消去されるため、
# .Lprobe_u_to_u_call_fault は ecall 直後に自窓アドレス (u_mode_stage1_data_pool) を再ロードしてから
# 16(s0) をアクセスすること (40(sp) にあるのは caller の s0 であり自窓アドレスではない)。
u2u_fault = stage1.split('".Lprobe_u_to_u_call_fault:\\n"', 1)[1].split('".Lprobe_u_to_u_leak:\\n"', 1)[0]
u2u_ecall = u2u_fault.index('"  ecall\\n"')
u2u_s0_save = u2u_fault.index('"  sw s0, 40(sp)\\n"')
u2u_s0_reload = u2u_fault.index('"  la s0, u_mode_stage1_data_pool\\n"', u2u_ecall)
u2u_s0_use = u2u_fault.index('"  lw t0, 16(s0)\\n"', u2u_ecall)
assert u2u_s0_save < u2u_ecall < u2u_s0_reload < u2u_s0_use
# U probe の枠規約 (実機で再入の内側 probe が枠なしに 16(sp) へ書き Store Access Fault した再発防止)。
# U callee の入場 sp は callee 窓の上端 hi で、sp 以上は caller の枠 (PMP が拒否する)。したがって probe 内の
# sp 基準の正のオフセットの store/load (N(sp), N >= 0, 4 バイト) は、その probe の中で先に
# `addi sp, sp, -M` で確保した枠の中 (N + 4 <= M) になければならない。負のオフセット (sp より下 = 自分の窓、
# 窓伸長) は対象外。許可リスト: 窓の外を意図的に叩く probe (cmd 5 caller 枠の読み・cmd 8 caller 枠への書き) は
# 「pool から取ったアドレスのレジスタ基準」で叩き sp 基準ではないので、この検査の対象にそもそも入らない。
# sp 基準で窓の外を意図的に叩く probe が将来できた場合だけ、理由つきで下の表に足す。
_STACK_FRAME_ALLOW = {}  # {entry ラベル: 理由}
_asm_region = stage1.split('"u_mode_probe_worker:\\n"', 1)[1].split('".size u_mode_driver_worker', 1)[0]


def _u_probe_frame_violations(region, allow=None):
    allow = allow or {}
    out, entry, frame, peak, n_checked = [], None, 0, 0, 0
    for raw in region.splitlines():
        m = re.match(r'^\s*"\s*(.*?)\\n"\s*$', raw)
        if not m:
            continue
        line = m.group(1).strip()
        lab = re.match(r'^(\.L\w+|u_mode_\w+_worker):$', line)
        if lab:
            name = lab.group(1)
            if re.search(r'(error|done|fail)', name):  # 同じ probe の出口・失敗枝: 枠は entry の最大値
                frame = peak
            else:
                entry, frame, peak = name, 0, 0
            continue
        a = re.match(r'^addi sp, sp, (-?\d+)$', line)
        if a:
            frame -= int(a.group(1))
            peak = max(peak, frame)
            continue
        s = re.match(r'^(sw|lw)\s+\w+, (-?\d+)\(sp\)$', line)
        if s and int(s.group(2)) >= 0 and entry not in allow:
            n_checked += 1
            if int(s.group(2)) + 4 > frame:
                out.append((entry, line, frame))
    return out, n_checked


_viol, _n_checked = _u_probe_frame_violations(_asm_region, _STACK_FRAME_ALLOW)
assert not _viol, f'U probe が自分の枠 (addi sp, sp, -M) の外 = sp 以上に触れる: {_viol}'
assert _n_checked > 100  # 空振り防止: 退避・復帰・パターンの sp 相対アクセスを実際に検査している
# 検査自体の試験: 枠なしの内側 probe (修正前の .Lreentrant_a_child) と、枠が足りない probe を検出できること。
_bad_child = '    ".Lreentrant_a_child:\\n"\n    "  li t0, 0xAA02BEEF\\n"\n    "  sw t0, 16(sp)\\n"\n    "  ret\\n"\n'
assert _u_probe_frame_violations(_bad_child)[0] == [('.Lreentrant_a_child', 'sw t0, 16(sp)', 0)]
_short = '    ".Lp:\\n"\n    "  addi sp, sp, -16\\n"\n    "  sw ra, 16(sp)\\n"\n'
assert len(_u_probe_frame_violations(_short)[0]) == 1
_ok = '    ".Lp:\\n"\n    "  addi sp, sp, -32\\n"\n    "  sw ra, 28(sp)\\n"\n    "  sw t0, -512(sp)\\n"\n    "  addi sp, sp, 32\\n"\n'
assert _u_probe_frame_violations(_ok)[0] == []
# 内側 probe 2 つは自分の枠を取り、外側の 16(sp) と別の枠に書く。
for _inner in ('.Lreentrant_a_child', '.Lreentrant_aba_child_a2'):
    _blk = stage1.split(f'"{_inner}:\\n"', 1)[1].split('"  ret\\n"', 1)[0]
    assert _blk.index('"  addi sp, sp, -32\\n"') < _blk.index('"  sw t0, 16(sp)\\n"') < _blk.index('"  addi sp, sp, 32\\n"'), _inner
    assert '"  li a0, 0x42\\n"' in _blk, _inner
c5_src = (root / 'chips/esp32_c5/trap.cpp').read_text()
assert c5_src.count('const auto *const entered = context;') == 3
assert c5_src.count('if (context != entered) arch::scrub_on_switch(*context);') == 3
board_src = (root / 'boards/esp32_c6/board_esp32_c6.cpp').read_text()
api_src = (root / 'chips/esp32_c6/trap_api.hpp').read_text()
assert 'void esp32_c6::init(uint32_t core)' in board_src
assert 'install_traps();' in board_src and 'interrupt_init();' in board_src
assert 'void esp32_c6::init' not in trap_src  # board 実装は chips に残さない
assert 'void install_traps();' in api_src and '[[noreturn]] void stop(uint32_t status);' in api_src
assert 'kernel.timer_expired()' in trap_src
assert 'run_pending_switch()' in trap_src
assert 'reg_write(c6::SYSTIMER_INT_CLR, c6::TARGET0_INT_BIT)' in trap_src
assert 'shizuku_c6_timer_diag' in trap_src
# ECALL は番号の表から直接入る。表は svc_attributes の handler 集合と static_assert で一致させ、
# ECALL の経路でも stack probe (1024 回に 1 回) を保つ。
assert 'shizuku_rv32_ecall_table = make_ecall_table()' in trap_src
assert 'ecall_table_consistent(' in trap_src
ecall_run = trap_src.split('inline arch::exception_frame_t *ecall_run(')[1].split('template <bool (shizuku::KERNEL::*Body)')[0]
assert 'check_stack_canary(0u)' in ecall_run and 'kStackProbeInterval' in ecall_run
assert 'SHIZUKU_C6_ECALL_FAST' in ecall_run
# FAST build (--config=esp32c6_fast) でも stack probe の間引き検査・canary 検査と
# active_mstatus の退避・更新・復元は残す (FAST ガードの中に入れてはいけない)。
fast_guarded_lines = []
fast_kept_lines = []
pp_stack = []
for line in ecall_run.splitlines():
    stripped = line.strip()
    if stripped.startswith('#if'):
        pp_stack.append('fast_off' if '!defined(SHIZUKU_C6_ECALL_FAST)' in stripped else 'other')
    elif stripped.startswith('#elif'):
        if pp_stack:
            pp_stack[-1] = 'fast_off' if '!defined(SHIZUKU_C6_ECALL_FAST)' in stripped else 'other'
    elif stripped.startswith('#else'):
        if pp_stack and pp_stack[-1] == 'fast_off':
            pp_stack[-1] = 'other'
    elif stripped.startswith('#endif'):
        if pp_stack:
            pp_stack.pop()
    else:
        (fast_guarded_lines if 'fast_off' in pp_stack else fast_kept_lines).append(line)
fast_guarded = '\n'.join(fast_guarded_lines)
fast_kept = '\n'.join(fast_kept_lines)
for kept in ('trap_probe_interval_count', 'check_stack_canary', 'active_mstatus'):
    assert kept not in fast_guarded, kept
    assert kept in fast_kept, kept
assert '++trap_probe_interval_count' in fast_kept
assert 'check_stack_canary(0u)' in fast_kept
assert 'active_mstatus = frame->mstatus;' in fast_kept
assert 'active_mstatus = previous_mstatus;' in fast_kept
for dropped in ('shizuku_c6_trap_diag', 'active_frame', 'active_context', 'active_stop_phase', 'record_u_mode_ecall_diag'):
    assert dropped in fast_guarded, dropped
    assert dropped not in fast_kept, dropped
# 実行権を渡す API (切替えが起きる) だけが記帳つきの ecall_run を通る (ecall_native)。
assert trap_src.count('ecall_native<&K::svc_') == 2
assert '&ecall_native<&K::svc_yield>' in trap_src and '&ecall_native<&K::svc_run_for>' in trap_src
# 切替えが起きない API は ecall_direct (1 API = 1 関数)。診断・入れ子の記帳・pend_flag を持たず、
# stack probe (1024 回に 1 回) と kernel 内からの ECALL (0xE003) の検査は残す。
ecall_direct = trap_src.split('inline arch::exception_frame_t *ecall_direct(')[1].split('using K = shizuku::KERNEL;')[0]
for forbidden in ('shizuku_c6_trap_diag', 'trap_depth =', 'active_frame', 'active_mstatus', 'pend_flag',
                  'current_context()', 'frame_to_context', 'context_to_frame'):
    assert forbidden not in ecall_direct, forbidden
assert 'kStackProbeInterval' in ecall_direct and 'trap_probe_interval_count' in ecall_direct
assert 'return ecall_other(frame);' in ecall_direct  # 1024 回目は記帳つきの経路で probe する
assert 'ecall_fault_nested(frame)' in ecall_direct and 'svc_native_route_of(thread)' in ecall_direct
assert 'stop(0xE003)' in trap_src.split('ecall_fault_nested(')[1].split('}')[0]
# 遅い経路はどれも tail call (成功経路に関数呼出しを持たない): 本体の中で呼ぶのは return 付きだけ。
import re as _re
assert not _re.search(r'(?<!return )\b(ecall_other|ecall_fault_\w+|ecall_to_kobj|stop)\(', ecall_direct)
for name, call in (('exit_method', 'exit_in_place<K, shizuku::KERNEL_OBJECT, false>'),
                   ('forward_child_exit', 'exit_in_place<K, shizuku::KERNEL_OBJECT, true>'),
                   ('call_method', 'call_method_in_place'), ('call_descriptor', 'call_descriptor_in_place')):
    body = trap_src.split(f'ecall_{name}(arch::exception_frame_t *frame) {{')[1].split('\n}\n')[0]
    assert 'ecall_direct(frame' in body and call in body, name
for name in ('exit_method', 'call_method', 'get_current', 'get_caller', 'get_time', 'set_budget',
             'forward_child_exit', 'call_descriptor'):
    assert f'= &ecall_{name};' in trap_src, name

# ecall の caller 側 (rv32_abi.hpp): 既定は s1–s11 を全部 clobber (callee を信用しない)、gp/tp/s0 は asm で
# 退避・復元。試験的な遅延退避 (SHIZUKU_ABI_LAZY_SAVE、-fcall-used-s2..s11 と対で call_cost.cpp にだけ付く) は
# 別の inline 名前空間で、s1 を asm で退避して clobber から外し、s2–s11 は clobber に残す。
abi = (root / 'internal_headers/shizuku/rv32_abi.hpp').read_text()
assert abi.count(r'"sw gp, 32(sp)\n"') == 2 and abi.count(r'"sw tp, 36(sp)\n"') == 2
assert abi.count(r'"sw s0, 40(sp)\n" SHIZUKU_RV32_ABI_EXTRA_SAVE') == 2
lazy_block = abi.split('#if defined(SHIZUKU_ABI_LAZY_SAVE)\n#define SHIZUKU_RV32_ABI_EXTRA_SAVE')[1].split('#else')[0]
assert r'"sw s1, 44(sp)\n"' in lazy_block and r'"lw s1, 44(sp)\n"' in lazy_block
lazy_clobbers = lazy_block.split('SHIZUKU_RV32_ABI_SAVE_RESTORE_CLOBBERS')[1]
assert '"s1"' not in lazy_clobbers and all(f'"s{i}"' in lazy_clobbers for i in range(2, 12))
default_block = abi.split('#else\n#define SHIZUKU_RV32_ABI_EXTRA_SAVE ""')[1].split('#endif')[0]
assert all(f'"s{i}"' in default_block for i in range(1, 12))  # 既定: s1–s11 全部 clobber
assert 'inline namespace lazy_save {' in abi and '} // inline namespace lazy_save' in abi
# callee 側: 使ったレジスタだけ消す属性は機能検出つきで、使えなければ空 (ビルドを壊さない)。
entry = (root / 'internal_headers/shizuku/method_entry.hpp').read_text()
assert '__has_attribute(zero_call_used_regs)' in entry and 'zero_call_used_regs("used-gpr")' in entry
assert 'defined(__riscv)' in entry and '#  define SHIZUKU_ZERO_USED_REGS\n' in entry

# 記述子の呼出し経路は「index → 世代照合 → 前計算の写しで入る」だけ。項目 (36 バイト) は呼び先の入口・親の入口・
# 種別・親・特権・窓・instance 世代と、照合用の持ち主と呼び先の世代を写しで持つ。表は [持ち主][index] の平坦配列で、
# 行は 128 バイトに揃えて id からシフトで引く。状態語の構成の呼出しは呼び先の行を引かない。
ko = (root / 'internal_headers/shizuku/templates/kernel_object.hpp').read_text()
assert 'static constexpr uintptr_t OBJECT_ROW_ALIGN = 128;' in ko
assert 'struct alignas(OBJECT_ROW_ALIGN) object_t' in ko
assert 'sizeof(object_t) == OBJECT_ROW_ALIGN' in ko and 'sizeof(method_descriptor_entry) == 36' in ko
assert 'method_descriptor_entry m_descriptors[OBJECT_COUNT][METHOD_DESCRIPTOR_CAPACITY];' in ko
# 項目は前計算の写しを持つ (行への生ポインタは持たない)。
entry_struct = ko.split('struct method_descriptor_entry {')[1].split('\n  };')[0]
for field in ('target_entry', 'parent_handler_entry', 'owner_generation', 'target_generation',
              'instance_generation', 'region_base', 'region_limit', 'callee', 'attributes',
              'parent_handler_object'):
    assert f' {field};' in entry_struct, field
assert 'uint32_t seq;' in entry_struct
assert 'const object_t *target' not in entry_struct
assert 'static constexpr uint8_t DESCRIPTOR_NONE = 0xFF;' in ko
view_desc = ko.split('inline bool snapshot_descriptor(')[1].split('// 呼び先の行から入場の形')[0]
assert 'm_descriptors[owner][index]' in view_desc and 'm_objects[' not in view_desc
assert view_desc.index('read_begin(desc.seq)') < view_desc.index('load(desc.attributes)')
assert view_desc.index('load(desc.target_generation)') < view_desc.index('read_end(desc.seq, before)')
pub = ko.split('bool publish_descriptor(')[1].split('// 項目を無効にする')[0]
assert pub.index('write_begin(desc.seq)') < pub.index('store(desc.target_entry')
assert pub.index('store(desc.callee') < pub.index('write_end(desc.seq)')
# 状態語の構成: 中身を書き終えてから VALID を release で公開し、逆リンクにつなぐ。
assert pub.index('store(desc.callee') < pub.index('__atomic_store_n(&desc.state, DESCRIPTOR_VALID, __ATOMIC_RELEASE)')
assert pub.index('DESCRIPTOR_VALID, __ATOMIC_RELEASE') < pub.index('link_descriptor(')
nc = (root / 'internal_headers/shizuku/native_call.hpp').read_text()
call_desc = nc.split('inline bool try_call_descriptor_in_place(')[1].split('inline void call_descriptor_in_place(')[0]
call_desc_wrapper = nc.split('inline void call_descriptor_in_place(')[1].split('template <class K, class KObj>')[0]
assert 'try_call_descriptor_in_place<K, KObj>(kernel, thread, context, kobj, core)' in call_desc_wrapper
assert 'row' not in call_desc and 'kobj.row_id' not in call_desc and 'callee_row' not in call_desc
assert 'enter_in_place<K, KObj>(' in call_desc
assert 'kobj.find_descriptor(caller_id, index, caller_generation)' in call_desc
assert 'kobj.resolve_method_descriptor(caller_id, index, caller_generation, desc)' in call_desc
# 猶予期間のある構成の引きは状態語の acquire を 1 回だけ行い、VALID を確かめてから中身を読む。
resolve = ko.split('inline object_error resolve_method_descriptor(')[1].split('inline bool snapshot_descriptor(')[0]
direct = ko.split('inline descriptor_lookup find_descriptor(')[1].split('inline object_error resolve_method_descriptor(')[0]
assert direct.count('__atomic_load_n(&desc.state, __ATOMIC_ACQUIRE)') == 1
assert direct.index('__atomic_load_n(&desc.state') < direct.index('desc.owner_generation') < direct.index('return {object_error::OK')
assert 'find_descriptor(caller_id, index, caller_generation)' in resolve
# 呼出し経路は呼び先の行を読まない (版照合も seqlock も無い)。
assert 'object_version' not in direct and 'm_objects' not in direct and 'read_begin' not in direct
assert 'while' not in direct and 'for ' not in direct and 'table_lock' not in direct
assert 'while' not in resolve and 'for ' not in resolve and 'table_lock' not in resolve
# trap 内の desc call 経路に表の錠 (table_lock) や LR/SC (cas32)、後方分岐の再試行ループが無いこと
assert 'table_lock' not in call_desc and 'table_unlock' not in call_desc
assert 'cas32' not in call_desc and 'lr.w' not in call_desc and 'sc.w' not in call_desc
assert 'while' not in call_desc and 'for ' not in call_desc and 'goto' not in call_desc
assert 'object_version' not in call_desc  # 版照合は resolve_method_descriptor にある
enter_body = nc.split('inline kernel_error enter_in_place(')[1].split('// CALL_METHOD (4)')[0]
assert 'row.' not in enter_body and 'kobj.' not in enter_body  # 入場は形 (view) だけを読む

# 行を書き換える操作のうち、写しの元になる値を変えるものは必ず呼び先の version を上げる (項目を STALE にする)。
# 上げるのは生成・差し替え・EXPORT_METHOD・GRANT_REGION の 4 つと init。SET_OBJECT_AFFINITY は版を上げない。
hd = (root / 'source/kernel_object/handler.cpp').read_text()
assert 'publish_descriptor(m_descriptors[caller_id][free_slot], target_id,' in hd
assert hd.count('invalidate_descriptor(d);') == 2  # init と差し替え
assert '__atomic_store_n(&m_objects[target].generation, generation + 1u, __ATOMIC_RELEASE)' in hd
assert '__atomic_store_n(&m_objects[self].generation, generation + 1u, __ATOMIC_RELEASE)' in hd
assert 'm_objects[id].generation,\n                             current_generation + 1u' in hd or \
       'current_generation + 1u' in hd  # 生成・差し替え
aff = hd.split('uintptr_t KERNEL_OBJECT::set_object_affinity(uintptr_t id, uintptr_t cores,')[1].split(
    'template <> SHIZUKU_HOT SHIZUKU_SVC_RAM uintptr_t KERNEL_OBJECT::object_region_base')[0]
assert 'generation' not in aff  # アフィニティの書き換えは版を上げない
# 版を上げる書き手 (init 以外) は記述子を取り消し、錠の外で猶予期間を待つ。
assert hd.count('revoke_descriptors_of(') == 4  # 差し替え・GRANT_REGION・EXPORT_METHOD・handler の付替え
assert hd.count('grace_period<DIRECT_DESCRIPTORS> grace;') == 3
for chunk in hd.split('grace_period<DIRECT_DESCRIPTORS> grace;')[1:]:
    assert chunk.lstrip().split('\n')[1].strip() == 'table_guard guard;'  # 破棄は錠を外した後

boot_src = (root / 'modules/esp_idf_support/c6/early_boot.cpp').read_text()
assert 'shizuku_c6_thread1_diag' in boot_src
assert 'records[2]' in boot_src
assert 'thread1' in boot_src
assert 'c6_idf_ble_freertos_policy' in boot_src
assert 'set_irq_dispatch_hooks' in boot_src
assert 'set_irq_dispatch_hooks' in api_src
assert 'make_irq_dispatch_hooks' in api_src

# 計測の区間に入る caller/callee を C6 だけ .iram1 へ置く (SHIZUKU_HOT)。
# chip.hpp は rv32.hpp (経由で rv32_abi.hpp) より前に SHIZUKU_HOT を定義しないと stub が空に展開される。
chip_src = (root / 'chips/esp32_c6/chip.hpp').read_text()
assert chip_src.index('#define SHIZUKU_HOT ') < chip_src.index('#include "arch/riscv/rv32.hpp"')
assert 'section(".iram1." SHIZUKU_CHIP_STR(__COUNTER__))' in chip_src
abi_src = (root / 'internal_headers/shizuku/rv32_abi.hpp').read_text()
# テンプレートの入口 stub には付けない (__COUNTER__ が 1 回しか評価されず section type conflict になる)。
assert 'template <auto F> [[gnu::naked, gnu::used]] void method_stub_body()' in abi_src
assert 'SHIZUKU_HOT' not in abi_src.split('method_stub_body()')[0].rsplit('template <auto F>', 1)[-1]
trap_src = (root / 'chips/esp32_c6/trap.cpp').read_text()
assert 'SHIZUKU_HOT uint32_t plic_vector_mode::cycle_counter_read()' in trap_src
call_src = (root / 'source/selftest/call_cost.cpp').read_text()
for fn in ['cost_leaf', 'cost_nest', 'cost_dnest', 'cost_owner']:
    assert re.search(r'SHIZUKU_HOT SHIZUKU_ZERO_USED_REGS uintptr_t ' + fn + r'\(', call_src), fn
for fn in ['plain_callee', 'op_nothing', 'op_direct', 'op_svc', 'op_call', 'op_call2', 'op_desc1', 'op_desc2']:
    assert re.search(r'SHIZUKU_HOT __attribute__\(\(noinline\)\) uintptr_t ' + fn + r'\(', call_src), fn
assert 'SHIZUKU_HOT __attribute__((noinline)) stat_t measure(' in call_src
assert '#include "shizuku/hot.hpp"' in call_src

print('PASS: frame offsets, full saves/restores, CSR capture, vector slots, mscratch nesting, ring retention, timer/thread1 invariants')
