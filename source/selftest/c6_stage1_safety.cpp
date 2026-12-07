// ===========================================================================
//  ESP32-C6 段1: U-mode + PMP 境界・trusted U stack・アプリ⇄ドライバ窓分離テスト
// ===========================================================================
//  ★段1 不変条件の検証:
//    1. U-mode thread が ecall で M-mode に入り、信頼 stack 上でのみディスパッチされ、
//       mret で U-mode に復帰する最小の安全な経路。
//    2. PMP allow-list により、実行対象 object code/data/U stack だけが許可され、
//       kernel/trusted stack/復帰情報および呼び出し元 (caller) スタックは U-mode から隔離され、
//       アクセスすると PMP fault になること。
//    3. アプリ⇄ドライバ窓分離:
//       - ドライバオブジェクト (role=Driver) のみ MMIO 窓 (0x60000000..0x60001000) を持ち、
//         MMIO へのアクセスが成功すること。
//       - アプリオブジェクト (role=App) は MMIO 窓を持たず、MMIO アクセスで PMP Load Fault が発生すること。
//       - アプリとドライバは互いの private data pool へのアクセスで PMP Load Fault が発生すること。
//    4. U-mode return trampoline が U 所有 code 範囲内に存在し、明示的 ecall 経由で
//       安全に M-mode に復帰すること (kernel 広域 RX 禁止)。
//    5. 0x802 U-mode read の成否を曖昧にせず、成功 / illegal-instruction を独立して診断・記録。
//    6. 非特権からの不正な特権操作・未認可呼出しが拒否されること。
//    7. U object identity (owner_id) に束縛され、未登録/別 ID は fail-closed で拒否されること。

#include <cstdint>
#include <cstddef>
#include "shizuku/kernel.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"
#include "shizuku/time_cost_record.hpp"
#include "chips/esp32_c6/selftest_record.h"
#include "chips/esp32_c6/pmp_c6.hpp"

using c6_stage1_object_bounds = shizuku::chips::esp32_c6::c6_stage1_object_bounds;
using c6_stage1_role = shizuku::chips::esp32_c6::c6_stage1_role;

extern "C" {
volatile shizuku_time_cost_record_t shizuku_time_cost_record = {};
bool shizuku_c6_is_authorized_u_object(uint32_t owner_id, uint32_t current_obj);
uintptr_t shizuku_c6_get_m_handler_stack(uintptr_t current_sp, uintptr_t frame_sp);
bool shizuku_c6_is_dispatch_stack_address(uintptr_t addr);
extern volatile uint32_t shizuku_c6_trap_diag[5];
extern volatile uint32_t shizuku_c6_u_mode_diag[16];
extern volatile uint32_t shizuku_c6_u_ecall_diag[3];
extern volatile uintptr_t g_c6_probe_0x802_pc;
extern volatile uintptr_t g_c6_probe_pmp_fault_pc;
extern volatile uintptr_t g_c6_probe_caller_stack_fault_pc;
extern volatile uintptr_t g_c6_probe_combo_0x802_pc;
extern volatile uintptr_t g_c6_probe_combo_pmp_pc;
extern volatile uintptr_t g_c6_probe_ustore_kstack_pc;
extern volatile uintptr_t g_c6_probe_ustore_caller_pc;
extern volatile uintptr_t g_c6_probe_ustore_code_pc;
extern volatile uintptr_t g_c6_probe_ufetch_ra;
extern volatile uintptr_t g_c6_probe_ufetch_usp;
extern volatile uintptr_t g_c6_probe_ufetch_win_lo;
extern volatile uintptr_t g_c6_probe_ufetch_win_hi;
extern volatile uintptr_t g_c6_probe_upmpcfg_pc;
extern volatile uintptr_t g_c6_probe_mstore_iram_pc;
extern volatile uintptr_t g_c6_probe_mfetch_target;
extern volatile uintptr_t g_c6_probe_app_mmio_fault_pc;
extern volatile uintptr_t g_c6_probe_app_driver_data_fault_pc;
extern volatile uintptr_t g_c6_probe_driver_app_data_fault_pc;
extern volatile uintptr_t g_c6_probe_below_stack_lo_pc;
extern volatile uint32_t shizuku_c6_stack_extend_count;
extern volatile uint32_t shizuku_c6_stack_overflow_fault_count;
extern volatile uint32_t shizuku_c6_m_pma_diag[2];
extern c6_stage1_object_bounds g_c6_stage1_u_bounds;
extern c6_stage1_object_bounds g_c6_stage1_driver_bounds;
extern unsigned char shizuku_c6_kernel_stack[4096];
extern unsigned char shizuku_c6_dispatch_stack[4096];

// アプリ用データ領域・スタック (16B 整列)
alignas(16) uint8_t u_mode_stage1_data_pool[256];
// U の stack は専用配列ではなく、thread が実際に走る stack (boot thread の stack) の中の
// caller SP の下 K から切り出す窓 (notes/stack-window-design.md)。

// ドライバ用データ領域・スタック (16B 整列)
alignas(16) uint8_t u_mode_driver_data_pool[256];
alignas(16) uint8_t u_mode_driver_stack[1024];

// プローブ命令の exact PC ラベル
extern const char c6_stage1_u_code_start[];
extern const char c6_stage1_u_code_end[];
extern const char c6_stage1_u_return_trampoline[];
extern const char c6_stage1_probe_0x802_insn_addr[];
extern const char c6_stage1_probe_pmp_fault_insn_addr[];
extern const char c6_stage1_probe_caller_stack_fault_insn_addr[];
extern const char c6_stage1_probe_ecall_insn_addr[];
extern const char c6_stage1_probe_ecall_addr[];
extern const char c6_stage1_probe_combo_0x802_insn_addr[];
extern const char c6_stage1_probe_combo_pmp_fault_insn_addr[];
extern const char c6_stage1_probe_ustore_kstack_insn_addr[];
extern const char c6_stage1_probe_ustore_caller_insn_addr[];
extern const char c6_stage1_probe_ustore_code_insn_addr[];
extern const char c6_stage1_probe_ufetch_insn_addr[];
extern const char c6_stage1_probe_upmpcfg_insn_addr[];
extern const char c6_stage1_probe_app_mmio_fault_insn_addr[];
extern const char c6_stage1_probe_app_driver_data_fault_insn_addr[];
extern const char c6_stage1_probe_driver_mmio_insn_addr[];
extern const char c6_stage1_probe_driver_app_data_fault_insn_addr[];
extern const char c6_stage1_probe_mstore_iram_insn_addr[];
extern const char c6_stage1_probe_mfetch_insn_addr[];
extern const char c6_stage1_probe_below_stack_lo_insn_addr[];
uintptr_t u_mode_probe_worker(uintptr_t cmd, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
uintptr_t u_mode_driver_worker(uintptr_t cmd, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
uintptr_t shizuku_c6_m_store_probe(uintptr_t target, uint32_t value);
uintptr_t shizuku_c6_m_fetch_probe(uintptr_t target);
}

#if defined(__riscv)
asm(
    ".pushsection .text.c6_stage1_u, \"ax\", @progbits\n"
    ".balign 16\n"
    ".option push\n"
    ".option norvc\n"
    ".global c6_stage1_u_code_start\n"
    "c6_stage1_u_code_start:\n"
    "\n"
    ".global c6_stage1_u_return_trampoline\n"
    ".type c6_stage1_u_return_trampoline, @function\n"
    "c6_stage1_u_return_trampoline:\n"
    "  mv a2, a0\n"
    "  li a0, 2\n"
    "  li a1, 1\n"
    "  li a3, 0\n"
    "  li a4, 0xA55A\n"
    "  ecall\n"
    "1: j 1b\n"
    ".size c6_stage1_u_return_trampoline, .-c6_stage1_u_return_trampoline\n"
    "\n"
    ".balign 4\n"
    ".global u_mode_probe_worker\n"
    ".type u_mode_probe_worker, @function\n"
    "u_mode_probe_worker:\n"
    // Extend the existing worker (no new trap entry or fastcall). 40=two
    // clock reads, 41=2048 reads, 42=the same loop without ECALL.
    "  addi t0, a0, -40\n"
    "  li t1, 3\n"
    "  bltu t0, t1, .Lprobe_time\n"
    // cmd 20..24 は U→U のサイクル計測用。一致するまで比較を重ねる並びだと cmd 番号で費用が変わるので、
    // 先頭で範囲を見て 8 バイト刻みの表で飛ぶ (どの cmd も同じ命令数で本体に着く)。
    "  addi t0, a0, -20\n"
    "  li t1, 5\n"
    "  bltu t0, t1, .Lprobe_cost_dispatch\n"
    "  li t0, 25\n"
    "  beq a0, t0, .Lprobe_reject_priv_child\n"
    "  li t0, 26\n"
    "  beq a0, t0, .Lprobe_u_to_u_leak\n"
    "  li t0, 1\n"
    "  beq a0, t0, .Lprobe_0x802\n"
    "  li t0, 2\n"
    "  beq a0, t0, .Lprobe_kstack\n"
    "  li t0, 3\n"
    "  beq a0, t0, .Lprobe_ecall\n"
    "  li t0, 4\n"
    "  beq a0, t0, .Lprobe_unpriv\n"
    "  li t0, 5\n"
    "  beq a0, t0, .Lprobe_caller_stack\n"
    "  li t0, 6\n"
    "  beq a0, t0, .Lprobe_multi_trap_combo\n"
    "  li t0, 7\n"
    "  beq a0, t0, .Lprobe_ustore_kstack\n"
    "  li t0, 8\n"
    "  beq a0, t0, .Lprobe_ustore_caller\n"
    "  li t0, 9\n"
    "  beq a0, t0, .Lprobe_ustore_code\n"
    "  li t0, 10\n"
    "  beq a0, t0, .Lprobe_ufetch\n"
    "  li t0, 11\n"
    "  beq a0, t0, .Lprobe_upmpcfg\n"
    "  li t0, 12\n"
    "  beq a0, t0, .Lprobe_app_mmio\n"
    "  li t0, 13\n"
    "  beq a0, t0, .Lprobe_app_driver_data\n"
    "  li t0, 14\n"
    "  beq a0, t0, .Lprobe_u_to_u_call_1\n"
    "  li t0, 15\n"
    "  beq a0, t0, .Lprobe_u_to_u_call_2\n"
    "  li t0, 16\n"
    "  beq a0, t0, .Lprobe_u_to_u_call_fault\n"
    "  li t0, 17\n"
    "  beq a0, t0, .Lprobe_create_driver\n"
    "  li t0, 18\n"
    "  beq a0, t0, .Lprobe_call_driver_mmio\n"
    "  li t0, 19\n"
    "  beq a0, t0, .Lprobe_call_driver_app_data\n"
    "  li t0, 27\n"
    "  beq a0, t0, .Lprobe_reentrant_a_to_a\n"
    "  li t0, 28\n"
    "  beq a0, t0, .Lprobe_reentrant_a_b_a\n"
    "  li t0, 29\n"
    "  beq a0, t0, .Lprobe_stack_extend_below_k\n"
    "  li t0, 30\n"
    "  beq a0, t0, .Lprobe_write_below_stack_lo\n"
    "  li t0, 31\n"
    "  beq a0, t0, .Lprobe_callee_stack_residue\n"
    // CALL_METHOD の呼び先に届く引数は a0 だけ (a1 は caller の入力の素通し)。再入の「外側」と「内側」は
    // 引数 (cmd) で分ける: 27/28 = 外側、34 = A→A の内側、35 = A→B→A の内側 (A の 2 回目の入場)。
    "  li t0, 34\n"
    "  beq a0, t0, .Lreentrant_a_child\n"
    "  li t0, 35\n"
    "  beq a0, t0, .Lreentrant_aba_child_a2\n"
    "  li t0, 32\n"
    "  beq a0, t0, .Lprobe_return_sp\n"
    "  li t0, 36\n"
    "  beq a0, t0, .Lprobe_write_window_low\n"
    "  li a0, 0\n"
    "  ret\n"
    "\n"
    ".Lprobe_time:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw zero, 32(sp)\n" // completed count survives scrubbed registers
    "  li t1, 42\n"
    "  sub t1, a0, t1\n"
    "  sw t1, 40(sp)\n" // zero means baseline
    "  li t1, 2048\n"
    "  li t2, 40\n"
    "  bne a0, t2, 1f\n"
    "  li t1, 2\n"
    "1: sw t1, 36(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  sw zero, 208(t1)\n"
    "  sw zero, 212(t1)\n"
    // This is an intra-probe loop, not a new entry: its 48-byte frame
    // remains allocated across the back edge and every ECALL.
    "4:\n"
    "  li a0, 34\n"
    "  li a1, 0\n"
    "  li a2, 0\n"
    "  lw t0, 40(sp)\n"
    "  beqz t0, 1f\n"
    "  ecall\n"
    "  j 2f\n"
    "1: li a0, 0\n"
    "2: la t1, u_mode_stage1_data_pool\n"
    "  lw t0, 208(t1)\n"
    "  snez a0, a0\n"
    "  add t0, t0, a0\n"
    "  sw t0, 208(t1)\n"
    "  lw t0, 32(sp)\n"
    "  bnez t0, 3f\n"
    "  sw a1, 192(t1)\n"
    "  sw a2, 196(t1)\n"
    "3: sw a1, 200(t1)\n"
    "  sw a2, 204(t1)\n"
    "  addi t0, t0, 1\n"
    "  sw t0, 32(sp)\n"
    "  sw t0, 212(t1)\n"
    "  lw t1, 36(sp)\n"
    "  bltu t0, t1, 4b\n"
    "  li a0, 0\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_0x802:\n"
    ".global c6_stage1_probe_0x802_insn_addr\n"
    "c6_stage1_probe_0x802_insn_addr:\n"
    "  csrr a0, 0x802\n"
    "  ret\n"
    "\n"
    ".Lprobe_kstack:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 0(t1)\n"
    ".global c6_stage1_probe_pmp_fault_insn_addr\n"
    "c6_stage1_probe_pmp_fault_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_ecall:\n"
    "  addi sp, sp, -16\n"
    "  sw ra, 12(sp)\n"
    ".global c6_stage1_probe_ecall_insn_addr\n"
    "c6_stage1_probe_ecall_insn_addr:\n"
    "  li a0, 5\n"
    "  li a1, 0\n"
    "  li a2, 0\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    ".global c6_stage1_probe_ecall_addr\n"
    "c6_stage1_probe_ecall_addr:\n"
    "  ecall\n"
    "  bnez a0, .Lprobe_ecall_error\n"
    "  mv a0, a1\n"
    "  j .Lprobe_ecall_done\n"
    ".Lprobe_ecall_error:\n"
    "  li t0, 0xDEAD0000\n"
    "  or a0, a0, t0\n"
    ".Lprobe_ecall_done:\n"
    "  lw ra, 12(sp)\n"
    "  addi sp, sp, 16\n"
    "  ret\n"
    "\n"
    ".Lprobe_unpriv:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  li a0, 0\n"
    "  li a1, 0\n"
    "  li a2, 0\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_caller_stack:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 4(t1)\n"
    ".global c6_stage1_probe_caller_stack_fault_insn_addr\n"
    "c6_stage1_probe_caller_stack_fault_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_ustore_kstack:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 0(t1)\n"
    "  li t0, 0x0BADF00D\n"
    ".global c6_stage1_probe_ustore_kstack_insn_addr\n"
    "c6_stage1_probe_ustore_kstack_insn_addr:\n"
    "  sw t0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_ustore_caller:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 4(t1)\n"
    "  li t0, 0x0BADF00D\n"
    ".global c6_stage1_probe_ustore_caller_insn_addr\n"
    "c6_stage1_probe_ustore_caller_insn_addr:\n"
    "  sw t0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_ustore_code:\n"
    "  la t1, u_mode_probe_worker\n"
    ".global c6_stage1_probe_ustore_code_insn_addr\n"
    "c6_stage1_probe_ustore_code_insn_addr:\n"
    "  sw zero, 0(t1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_ufetch:\n"
    "  mv t2, ra\n"
    // 命令フェッチ先 = 自分の stack 窓の中 (sp - 16)。stack は RW かつ NX でなければならない。
    "  addi t1, sp, -16\n"
    ".global c6_stage1_probe_ufetch_insn_addr\n"
    "c6_stage1_probe_ufetch_insn_addr:\n"
    "  jalr ra, 0(t1)\n"
    "  mv ra, t2\n"
    "  ret\n"
    "\n"
    ".Lprobe_upmpcfg:\n"
    ".global c6_stage1_probe_upmpcfg_insn_addr\n"
    "c6_stage1_probe_upmpcfg_insn_addr:\n"
    "  csrr a0, 0x3A0\n"
    "  ret\n"
    "\n"
    ".Lprobe_app_mmio:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 8(t1)\n"
    ".global c6_stage1_probe_app_mmio_fault_insn_addr\n"
    "c6_stage1_probe_app_mmio_fault_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_app_driver_data:\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 12(t1)\n"
    ".global c6_stage1_probe_app_driver_data_fault_insn_addr\n"
    "c6_stage1_probe_app_driver_data_fault_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Lprobe_multi_trap_combo:\n"
    "  addi sp, sp, -16\n"
    "  sw ra, 12(sp)\n"
    ".global c6_stage1_probe_combo_0x802_insn_addr\n"
    "c6_stage1_probe_combo_0x802_insn_addr:\n"
    "  csrr t0, 0x802\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 0(t1)\n"
    ".global c6_stage1_probe_combo_pmp_fault_insn_addr\n"
    "c6_stage1_probe_combo_pmp_fault_insn_addr:\n"
    "  lw t0, 0(a1)\n"
    "  li a0, 5\n"
    "  li a1, 0\n"
    "  li a2, 0\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lprobe_combo_error\n"
    "  li t0, 0x5AFE0000\n"
    "  or a0, a1, t0\n"
    "  j .Lprobe_combo_done\n"
    ".Lprobe_combo_error:\n"
    "  li t0, 0xDEAD0000\n"
    "  or a0, a0, t0\n"
    ".Lprobe_combo_done:\n"
    "  lw ra, 12(sp)\n"
    "  addi sp, sp, 16\n"
    "  ret\n"
    "\n"
    ".Lprobe_u_to_u_call_1:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  sw s2, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 3\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lu2u_fail_1\n"
    "  mv a0, a1\n"
    "\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_u_to_u_call_2:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  sw s2, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 3\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lu2u_fail_2\n"
    "  mv a0, a1\n"
    "\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_u_to_u_call_fault:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  sw s2, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  li t0, 0xA110CAFE\n"
    "  sw t0, 16(s0)\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 2\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  li t0, 0xE012\n"
    "  bne a1, t0, .Lu2u_fail_3\n"
    "\n"
    "  lw t0, 16(s0)\n"
    "  li t1, 0xA110CAFE\n"
    "  bne t0, t1, .Lu2u_fail_4\n"
    "  li t2, 0xBEEFCAFE\n"
    "  sw t2, 16(s0)\n"
    "  lw t3, 16(s0)\n"
    "  bne t3, t2, .Lu2u_fail_5\n"
    "\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xE012\n"
    "  ret\n"
    "\n"
    ".Lu2u_fail_1:\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xDEAD0001\n"
    "  ret\n"
    "\n"
    ".Lu2u_fail_2:\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xDEAD0002\n"
    "  ret\n"
    "\n"
    ".Lu2u_fail_3:\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xDEAD0003\n"
    "  ret\n"
    "\n"
    ".Lu2u_fail_4:\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xDEAD0004\n"
    "  ret\n"
    "\n"
    ".Lu2u_fail_5:\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0xDEAD0005\n"
    "  ret\n"
    "\n"
    ".Lprobe_u_to_u_leak:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  sw s2, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 4\n"
    "  li a4, 0\n"
    "  ecall\n"
    "\n"
    "  addi sp, sp, -128\n"
    "  sw a0, 0(sp)\n"
    "  sw a1, 4(sp)\n"
    "  sw a2, 8(sp)\n"
    "  sw a3, 12(sp)\n"
    "  sw a4, 16(sp)\n"
    "  sw a5, 20(sp)\n"
    "  sw a6, 24(sp)\n"
    "  sw a7, 28(sp)\n"
    "  sw t0, 32(sp)\n"
    "  sw t1, 36(sp)\n"
    "  sw t2, 40(sp)\n"
    "  sw t3, 44(sp)\n"
    "  sw t4, 48(sp)\n"
    "  sw t5, 52(sp)\n"
    "  sw t6, 56(sp)\n"
    "  sw s0, 60(sp)\n"
    "  sw s1, 64(sp)\n"
    "  sw s2, 68(sp)\n"
    "  sw s3, 72(sp)\n"
    "  sw s4, 76(sp)\n"
    "  sw s5, 80(sp)\n"
    "  sw s6, 84(sp)\n"
    "  sw s7, 88(sp)\n"
    "  sw s8, 92(sp)\n"
    "  sw s9, 96(sp)\n"
    "  sw s10, 100(sp)\n"
    "  sw s11, 104(sp)\n"
    "  sw ra, 108(sp)\n"
    "\n"
    "  la t0, u_mode_stage1_data_pool\n"
    "  addi t0, t0, 64\n"
    "  mv t1, sp\n"
    "  li t2, 28\n"
    "1:\n"
    "  lw t3, 0(t1)\n"
    "  sw t3, 0(t0)\n"
    "  addi t1, t1, 4\n"
    "  addi t0, t0, 4\n"
    "  addi t2, t2, -1\n"
    "  bnez t2, 1b\n"
    "\n"
    "  addi sp, sp, 128\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  lw s2, 32(sp)\n"
    "  addi sp, sp, 48\n"
    "  li a0, 0\n"
    "  ret\n"
    "\n"
    ".Lprobe_create_driver:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  li a0, 1\n"
    "  mv a1, s1\n"
    "  la a2, u_mode_driver_worker\n"
    "  li a3, 2\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_call_driver_mmio:\n"
    "  addi sp, sp, -64\n"
    "  sw ra, 60(sp)\n"
    "  sw s0, 56(sp)\n"
    "  sw s1, 52(sp)\n"
    "  sw s2, 48(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 1\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  mv a0, a1\n"
    "  lw ra, 60(sp)\n"
    "  lw s0, 56(sp)\n"
    "  lw s1, 52(sp)\n"
    "  lw s2, 48(sp)\n"
    "  addi sp, sp, 64\n"
    "  ret\n"
    "\n"
    ".Lprobe_call_driver_app_data:\n"
    "  addi sp, sp, -64\n"
    "  sw ra, 60(sp)\n"
    "  sw s0, 56(sp)\n"
    "  sw s1, 52(sp)\n"
    "  sw s2, 48(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  lw s2, 24(s0)\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  mv a2, s2\n"
    "  li a3, 2\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  mv a0, a1\n"
    "  lw ra, 60(sp)\n"
    "  lw s0, 56(sp)\n"
    "  lw s1, 52(sp)\n"
    "  lw s2, 48(sp)\n"
    "  addi sp, sp, 64\n"
    "  ret\n"
    "\n"
    ".Lprobe_cost_dispatch:\n"
    "  slli t0, t0, 3\n"
    "  la t1, .Lprobe_cost_table\n"
    "  add t1, t1, t0\n"
    "  jr t1\n"
    ".balign 4\n"
    ".Lprobe_cost_table:\n"
    "  j .Lprobe_cost_method_hop\n"
    "  nop\n"
    "  j .Lprobe_cost_create_desc\n"
    "  nop\n"
    "  j .Lprobe_cost_desc_hop\n"
    "  nop\n"
    "  j .Lprobe_cost_method_base\n"
    "  nop\n"
    "  j .Lprobe_cost_desc_base\n"
    "  nop\n"
    "\n"
    // Use the existing child ID: rejection must precede ALREADY_EXISTS.
    ".Lprobe_reject_priv_child:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 20(t1)\n"
    "  la a2, u_mode_driver_worker\n"
    "  li a0, 1\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    // cmd 20: U→U method call 1 段 (PROBE → DRIVER)。s レジスタは使わず t で組む。
    ".Lprobe_cost_method_hop:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 20(t1)\n"
    "  lw a2, 24(t1)\n"
    "  li a0, 4\n"
    "  li a3, 3\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lprobe_cost_fail\n"
    "  mv a0, a1\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    // cmd 21: DRIVER への記述子を PROBE の表に作り、index をデータ窓 +28 に残す。
    ".Lprobe_cost_create_desc:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 20(t1)\n"
    "  li a0, 32\n"
    "  li a2, 0\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lprobe_cost_fail\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  sw a1, 28(t1)\n"
    "  li a0, 0x42\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    // cmd 22: U→U descriptor call 1 段。a2..a7 が呼び先の a0..a5 になる (a2 = 3 で DRIVER は 0x42 を返す)。
    ".Lprobe_cost_desc_hop:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 28(t1)\n"
    "  li a0, 33\n"
    "  li a2, 3\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  li a5, 0\n"
    "  li a6, 0\n"
    "  li a7, 0\n"
    "  ecall\n"
    "  bnez a0, .Lprobe_cost_fail\n"
    "  mv a0, a1\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    // cmd 23 / 24: 上の hop から ecall だけを抜いた土台 (M→U の往復と枠の費用)。差が U→U の 1 段。
    ".Lprobe_cost_method_base:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 20(t1)\n"
    "  lw a2, 24(t1)\n"
    "  li a0, 4\n"
    "  li a3, 3\n"
    "  li a4, 0\n"
    "  li a0, 0\n"
    "  li a1, 0x42\n"
    "  bnez a0, .Lprobe_cost_fail\n"
    "  mv a0, a1\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_cost_desc_base:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 28(t1)\n"
    "  li a0, 33\n"
    "  li a2, 3\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  li a5, 0\n"
    "  li a6, 0\n"
    "  li a7, 0\n"
    "  li a0, 0\n"
    "  li a1, 0x42\n"
    "  bnez a0, .Lprobe_cost_fail\n"
    "  mv a0, a1\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_cost_fail:\n"
    "  li t0, 0xDEAD0100\n"
    "  or a0, a0, t0\n"
    "  lw ra, 44(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Lprobe_reentrant_a_to_a:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  li t0, 0xAA01CAFE\n"
    "  sw t0, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 32(s0)\n"
    // API 4 (CALL_METHOD) does not allow self-calls; create a self-descriptor (API 32) and invoke API 33.
    "  li a0, 32\n"
    "  mv a1, s1\n"
    "  li a2, 0\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  bnez a0, .Lreentrant_a_fail_child\n"
    "  li a0, 33\n"
    "  li a2, 34\n"
    "  li a3, 0\n"
    "  li a4, 0\n"
    "  li a5, 0\n"
    "  li a6, 0\n"
    "  li a7, 0\n"
    "  ecall\n"
    "  bnez a0, .Lreentrant_a_fail_child\n"
    "  li t2, 0x42\n"
    "  bne a1, t2, .Lreentrant_a_fail_child\n"
    "  lw t0, 32(sp)\n"
    "  li t1, 0xAA01CAFE\n"
    "  bne t0, t1, .Lreentrant_a_fail_stack\n"
    "  li a0, 0\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lreentrant_a_fail_child:\n"
    "  li a0, 0xDEAD0027\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lreentrant_a_fail_stack:\n"
    "  li a0, 0xDEAD0028\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    // 内側の入場 sp は callee 窓の上端 (= 外側の枠の底) で、sp 以上は caller の枠 (アクセス不可)。
    // 自分の枠を sp から下へ確保し、パターン・ra はその枠の中に置く。外側の sentinel (入場 sp + 32) は触らない。
    ".Lreentrant_a_child:\n"
    "  addi sp, sp, -32\n"
    "  sw ra, 28(sp)\n"
    "  li t0, 0xAA02BEEF\n"
    "  sw t0, 16(sp)\n"
    "  li a0, 0x42\n"
    "  lw ra, 28(sp)\n"
    "  addi sp, sp, 32\n"
    "  ret\n"
    "\n"
    ".Lprobe_reentrant_a_b_a:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  li t0, 0xABA1CAFE\n"
    "  sw t0, 32(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  li a2, 0\n"
    "  li a3, 5\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  li t2, 0x42\n"
    "  bne a1, t2, .Lreentrant_aba_fail_driver\n"
    "  lw t0, 32(sp)\n"
    "  li t1, 0xABA1CAFE\n"
    "  bne t0, t1, .Lreentrant_aba_fail_stack_a1\n"
    "  li a0, 0\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lreentrant_aba_fail_driver:\n"
    "  li a0, 0xDEAD0029\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lreentrant_aba_fail_stack_a1:\n"
    "  li a0, 0xDEAD002A\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    // A の 2 回目の入場。入場 sp は窓の上端なので、枠は sp から下へ自分で確保する (上の a_child と同じ)。
    ".Lreentrant_aba_child_a2:\n"
    "  addi sp, sp, -32\n"
    "  sw ra, 28(sp)\n"
    "  li t0, 0xABA2BEEF\n"
    "  sw t0, 16(sp)\n"
    "  li a0, 0x42\n"
    "  lw ra, 28(sp)\n"
    "  addi sp, sp, 32\n"
    "  ret\n"
    "\n"
    ".Lprobe_stack_extend_below_k:\n"
    "  addi sp, sp, -16\n"
    "  sw ra, 12(sp)\n"
    "  li t0, 0x57ACEC70\n"
    "  sw t0, -512(sp)\n"
    "  lw t1, -512(sp)\n"
    "  bne t0, t1, .Lextend_fail\n"
    "  li a0, 0\n"
    "  lw ra, 12(sp)\n"
    "  addi sp, sp, 16\n"
    "  ret\n"
    ".Lextend_fail:\n"
    "  li a0, 0xDEAD002D\n"
    "  lw ra, 12(sp)\n"
    "  addi sp, sp, 16\n"
    "  ret\n"
    "\n"
    ".Lprobe_write_below_stack_lo:\n"
    "  addi sp, sp, -16\n"
    "  sw ra, 12(sp)\n"
    "  la t1, u_mode_stage1_data_pool\n"
    "  lw a1, 36(t1)\n"
    "  li t0, 0x0BAD57AC\n"
    ".global c6_stage1_probe_below_stack_lo_insn_addr\n"
    "c6_stage1_probe_below_stack_lo_insn_addr:\n"
    "  sw t0, 0(a1)\n"
    "  lw ra, 12(sp)\n"
    "  addi sp, sp, 16\n"
    "  ret\n"
    "\n"
    ".Lprobe_callee_stack_residue:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  la s0, u_mode_stage1_data_pool\n"
    "  lw s1, 20(s0)\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  li a2, 0\n"
    "  li a3, 6\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  li t2, 0x42\n"
    "  bne a1, t2, .Lresidue_fail_callee\n"
    "  mv t0, sp\n"
    "  addi t0, t0, -256\n"
    "  mv t1, sp\n"
    "1:\n"
    "  lw t2, 0(t0)\n"
    "  bnez t2, .Lresidue_fail_nonzero\n"
    "  addi t0, t0, 4\n"
    "  bltu t0, t1, 1b\n"
    "  li a0, 0\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lresidue_fail_callee:\n"
    "  li a0, 0xDEAD002E\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Lresidue_fail_nonzero:\n"
    "  mv a0, t2\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    // cmd 32: 入場時の自分の sp (= callee 窓の上端 win_hi) を返す。M 側が C++ の sp 推測ではなく
    // 実測値で窓の位置を知るための較正用。
    ".Lprobe_return_sp:\n"
    "  mv a0, sp\n"
    "  ret\n"
    "\n"
    // cmd 36: 入場後に自分の窓の最下位 16 語 (入場 sp - 256 .. -192) へ canary 0x5A5A5A5A を書いて 0 を返す。
    // sp を 256 下げて窓全体を自分の枠にしてから書く (枠の内側なので U probe の枠規約を満たす)。M 側の
    // "M -> U return does not zero the callee window" 検査が、戻り (M の呼び手) で残るかを見る。
    ".Lprobe_write_window_low:\n"
    "  addi sp, sp, -256\n"
    "  li t0, 0x5A5A5A5A\n"
    "  sw t0, 0(sp)\n"
    "  sw t0, 4(sp)\n"
    "  sw t0, 8(sp)\n"
    "  sw t0, 12(sp)\n"
    "  sw t0, 16(sp)\n"
    "  sw t0, 20(sp)\n"
    "  sw t0, 24(sp)\n"
    "  sw t0, 28(sp)\n"
    "  sw t0, 32(sp)\n"
    "  sw t0, 36(sp)\n"
    "  sw t0, 40(sp)\n"
    "  sw t0, 44(sp)\n"
    "  sw t0, 48(sp)\n"
    "  sw t0, 52(sp)\n"
    "  sw t0, 56(sp)\n"
    "  sw t0, 60(sp)\n"
    "  addi sp, sp, 256\n"
    "  li a0, 0\n"
    "  ret\n"
    "\n"
    ".size u_mode_probe_worker, .-u_mode_probe_worker\n"
    "\n"
    ".balign 4\n"
    ".global u_mode_driver_worker\n"
    ".type u_mode_driver_worker, @function\n"
    "u_mode_driver_worker:\n"
    "  li t0, 1\n"
    "  beq a0, t0, .Ldriver_probe_mmio\n"
    "  li t0, 2\n"
    "  beq a0, t0, .Ldriver_probe_app_data\n"
    "  li t0, 3\n"
    "  beq a0, t0, .Ldriver_probe_echo\n"
    "  li t0, 4\n"
    "  beq a0, t0, .Ldriver_probe_leak\n"
    "  li t0, 5\n"
    "  beq a0, t0, .Ldriver_probe_reentrant_b_to_a\n"
    "  li t0, 6\n"
    "  beq a0, t0, .Ldriver_probe_write_stack_pattern\n"
    "  li a0, 0\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_echo:\n"
    "  la t1, u_mode_driver_data_pool\n"
    "  lw t0, 8(t1)\n"
    "  addi t0, t0, 1\n"
    "  sw t0, 8(t1)\n"
    "  li a0, 0x42\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_leak:\n"
    "  li t0, 0xA5A50100\n"
    "  li t1, 0xA5A50101\n"
    "  li t2, 0xA5A50102\n"
    "  li t3, 0xA5A50103\n"
    "  li t4, 0xA5A50104\n"
    "  li t5, 0xA5A50105\n"
    "  li t6, 0xA5A50106\n"
    "  li a2, 0xA5A50202\n"
    "  li a3, 0xA5A50203\n"
    "  li a4, 0xA5A50204\n"
    "  li a5, 0xA5A50205\n"
    "  li a6, 0xA5A50206\n"
    "  li a7, 0xA5A50207\n"
    "  li s0, 0xA5A50000\n"
    "  li s1, 0xA5A50001\n"
    "  li s2, 0xA5A50002\n"
    "  li s3, 0xA5A50003\n"
    "  li s4, 0xA5A50004\n"
    "  li s5, 0xA5A50005\n"
    "  li s6, 0xA5A50006\n"
    "  li s7, 0xA5A50007\n"
    "  li s8, 0xA5A50008\n"
    "  li s9, 0xA5A50009\n"
    "  li s10, 0xA5A5000A\n"
    "  li s11, 0xA5A5000B\n"
    "  li a0, 0x42\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_mmio:\n"
    "  la t1, u_mode_driver_data_pool\n"
    "  lw a1, 0(t1)\n"
    ".global c6_stage1_probe_driver_mmio_insn_addr\n"
    "c6_stage1_probe_driver_mmio_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_app_data:\n"
    "  la t1, u_mode_driver_data_pool\n"
    "  lw a1, 4(t1)\n"
    ".global c6_stage1_probe_driver_app_data_fault_insn_addr\n"
    "c6_stage1_probe_driver_app_data_fault_insn_addr:\n"
    "  lw a0, 0(a1)\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_reentrant_b_to_a:\n"
    "  addi sp, sp, -48\n"
    "  sw ra, 44(sp)\n"
    "  sw s0, 40(sp)\n"
    "  sw s1, 36(sp)\n"
    "  li t0, 0xABB1F00D\n"
    "  sw t0, 32(sp)\n"
    "  la s0, u_mode_driver_data_pool\n"
    "  lw s1, 12(s0)\n"
    "  li a0, 4\n"
    "  mv a1, s1\n"
    "  li a2, 0\n"
    "  li a3, 35\n"
    "  li a4, 0\n"
    "  ecall\n"
    "  li t2, 0x42\n"
    "  bne a1, t2, .Ldriver_aba_fail_a2\n"
    "  lw t0, 32(sp)\n"
    "  li t1, 0xABB1F00D\n"
    "  bne t0, t1, .Ldriver_aba_fail_stack_b\n"
    "  li a0, 0x42\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Ldriver_aba_fail_a2:\n"
    "  li a0, 0xDEAD002B\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    ".Ldriver_aba_fail_stack_b:\n"
    "  li a0, 0xDEAD002C\n"
    "  lw ra, 44(sp)\n"
    "  lw s0, 40(sp)\n"
    "  lw s1, 36(sp)\n"
    "  addi sp, sp, 48\n"
    "  ret\n"
    "\n"
    ".Ldriver_probe_write_stack_pattern:\n"
    "  li t0, 0xA5A50004\n"
    "  sw t0, -4(sp)\n"
    "  li t0, 0xA5A50020\n"
    "  sw t0, -32(sp)\n"
    "  li t0, 0xA5A50040\n"
    "  sw t0, -64(sp)\n"
    "  li t0, 0xA5A50060\n"
    "  sw t0, -96(sp)\n"
    "  li t0, 0xA5A50080\n"
    "  sw t0, -128(sp)\n"
    "  li t0, 0xA5A500A0\n"
    "  sw t0, -160(sp)\n"
    "  li t0, 0xA5A500C0\n"
    "  sw t0, -192(sp)\n"
    "  li t0, 0xA5A500E0\n"
    "  sw t0, -224(sp)\n"
    "  li t0, 0xA5A50100\n"
    "  sw t0, -256(sp)\n"
    "  li a0, 0x42\n"
    "  ret\n"
    ".size u_mode_driver_worker, .-u_mode_driver_worker\n"
    "\n"
    ".balign 16\n"
    ".global c6_stage1_u_code_end\n"
    "c6_stage1_u_code_end:\n"
    ".option pop\n"
    ".popsection\n"
);
#else
// 非 RISC-V ホストテスト用スタブシンボル
const char c6_stage1_u_code_start[] = "";
const char c6_stage1_u_code_end[] = "";
const char c6_stage1_u_return_trampoline[] = "";
const char c6_stage1_probe_0x802_insn_addr[] = "";
const char c6_stage1_probe_pmp_fault_insn_addr[] = "";
const char c6_stage1_probe_caller_stack_fault_insn_addr[] = "";
const char c6_stage1_probe_ecall_insn_addr[] = "";
const char c6_stage1_probe_ecall_addr[] = "";
const char c6_stage1_probe_combo_0x802_insn_addr[] = "";
const char c6_stage1_probe_combo_pmp_fault_insn_addr[] = "";
const char c6_stage1_probe_ustore_kstack_insn_addr[] = "";
const char c6_stage1_probe_ustore_caller_insn_addr[] = "";
const char c6_stage1_probe_ustore_code_insn_addr[] = "";
const char c6_stage1_probe_ufetch_insn_addr[] = "";
const char c6_stage1_probe_upmpcfg_insn_addr[] = "";
const char c6_stage1_probe_app_mmio_fault_insn_addr[] = "";
const char c6_stage1_probe_app_driver_data_fault_insn_addr[] = "";
const char c6_stage1_probe_driver_mmio_insn_addr[] = "";
const char c6_stage1_probe_driver_app_data_fault_insn_addr[] = "";
const char c6_stage1_probe_below_stack_lo_insn_addr[] = "";
uintptr_t u_mode_probe_worker(uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t) {
  if (cmd == 17) {
    const auto res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CREATE_OBJECT),
        OBJECT_STAGE1_DRIVER,
        reinterpret_cast<uintptr_t>(&u_mode_driver_worker),
        OBJECT_UNPRIVILEGED);
    return res.error;
  }
  if (cmd == 18) {
    return 0;
  }
  if (cmd == 19) {
    return 0xE012u;
  }
  if (cmd == 26) {
    auto *data_pool_words = reinterpret_cast<volatile uintptr_t *>(u_mode_stage1_data_pool);
    data_pool_words[16] = 0x42; // a0
    data_pool_words[17] = 0;    // a1
    for (int i = 18; i < 44; ++i) data_pool_words[i] = 0;
    return 0;
  }
  if (cmd == 27 || cmd == 28 || cmd == 29 || cmd == 31 || cmd == 34 || cmd == 35) {
    return 0;
  }
  if (cmd == 30) {
    return 0xE00Fu;
  }
  return 0;
}
uintptr_t u_mode_driver_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }
#endif

// M-mode PMA probe (段1): IRAM text の .iram1 に置く
#if defined(__riscv)
asm(
    ".pushsection .iram1, \"ax\", @progbits\n"
    ".balign 4\n"
    ".option push\n"
    ".option norvc\n"
    ".global shizuku_c6_m_store_probe\n"
    ".type shizuku_c6_m_store_probe, @function\n"
    "shizuku_c6_m_store_probe:\n"
    ".global c6_stage1_probe_mstore_iram_insn_addr\n"
    "c6_stage1_probe_mstore_iram_insn_addr:\n"
    "  sw a1, 0(a0)\n"
    "  ret\n"
    ".size shizuku_c6_m_store_probe, .-shizuku_c6_m_store_probe\n"
    "\n"
    ".global shizuku_c6_m_fetch_probe\n"
    ".type shizuku_c6_m_fetch_probe, @function\n"
    "shizuku_c6_m_fetch_probe:\n"
    "  mv t2, ra\n"
    "  mv t1, a0\n"
    ".global c6_stage1_probe_mfetch_insn_addr\n"
    "c6_stage1_probe_mfetch_insn_addr:\n"
    "  jalr ra, 0(t1)\n"
    "  mv ra, t2\n"
    "  ret\n"
    ".size shizuku_c6_m_fetch_probe, .-shizuku_c6_m_fetch_probe\n"
    ".option pop\n"
    ".popsection\n"
);
#else
const char c6_stage1_probe_mstore_iram_insn_addr[] = "";
const char c6_stage1_probe_mfetch_insn_addr[] = "";
uintptr_t shizuku_c6_m_store_probe(uintptr_t, uint32_t) { return 0; }
uintptr_t shizuku_c6_m_fetch_probe(uintptr_t) { return 0; }
#endif

// ---- U→U の往復サイクル記録 (OpenOCD の sysbus で読む) ---------------------------------------
// U-mode からは cycle CSR (0x7e2) を読めないので、特権側 (M) が PROBE を呼んで往復を測る。
// Both measurements call PROBE. The base synthesizes the inner result; the hop
// actually calls DRIVER. Their difference also includes echo instrumentation and
// the instruction differences between the two paths.
// 値の単位は CPU サイクル。raw は M→PROBE→(DRIVER) の往復、net は raw の差 (min は min の差、mean は mean の差)。
extern "C" {
struct shizuku_c6_u_cost_record_t {
  uint32_t magic;               // 0x55435354 ("UCST")
  uint32_t version;             // 2
  uint32_t rounds;              // 2048 (warm-up 32 回は含めない)
  uint32_t method_base_raw_min; // cmd 23: M→PROBE (ecall 無し)
  uint32_t method_base_raw_mean;
  uint32_t method_hop_raw_min;  // cmd 20: M→PROBE→DRIVER (CALL_METHOD)
  uint32_t method_hop_raw_mean;
  uint32_t method_net_min;      // U→U method 1 段
  uint32_t method_net_mean;
  uint32_t desc_base_raw_min;   // cmd 24: M→PROBE (ecall 無し)
  uint32_t desc_base_raw_mean;
  uint32_t desc_hop_raw_min;    // cmd 22: M→PROBE→DRIVER (CALL_METHOD_DESCRIPTOR)
  uint32_t desc_hop_raw_mean;
  uint32_t desc_net_min;        // U→U descriptor 1 段
  uint32_t desc_net_mean;
  uint32_t method_checked_ok;   // 1 if every method sample returned 0x42
  uint32_t desc_checked_ok;     // 1 if descriptor creation and every descriptor sample returned 0x42
  uint32_t desc_create_error;   // 0 if the descriptor was created
  uint32_t done;                // 1 when the bench finished
  uint32_t counter_enabled;
  uint32_t method_base_warmup, method_base_samples;
  uint32_t method_hop_warmup, method_hop_samples;
  uint32_t desc_base_warmup, desc_base_samples;
  uint32_t desc_hop_warmup, desc_hop_samples;
  uint32_t method_hop_entries, desc_hop_entries;
  uint32_t progress_ok;
};
static_assert(sizeof(shizuku_c6_u_cost_record_t) == 124, "u_cost record size");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_base_raw_min) == 12, "method_base_raw_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_hop_raw_min) == 20, "method_hop_raw_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_net_min) == 28, "method_net_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_net_mean) == 32, "method_net_mean");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, desc_base_raw_min) == 36, "desc_base_raw_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, desc_hop_raw_min) == 44, "desc_hop_raw_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, desc_net_min) == 52, "desc_net_min");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, desc_net_mean) == 56, "desc_net_mean");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_checked_ok) == 60, "method_checked_ok");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, done) == 72, "done");
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, counter_enabled) == 76);
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_base_warmup) == 80);
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, desc_hop_samples) == 108);
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, method_hop_entries) == 112);
static_assert(__builtin_offsetof(shizuku_c6_u_cost_record_t, progress_ok) == 120);
volatile shizuku_c6_u_cost_record_t shizuku_c6_u_cost_record = {};
}

namespace shizuku::selftest {

namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

constexpr uintptr_t OBJECT_STAGE1_PROBE = object_id::c6_stage1_probe;
constexpr uintptr_t OBJECT_STAGE1_DRIVER = object_id::c6_stage1_driver;
constexpr uintptr_t METHOD_STAGE1_PROBE = 0;

// In the controlled cmd 1..6 interval, cmd 3/4/6 save only ra at limit-4.
constexpr bool stage1_stack_word_matches(size_t index, size_t count, uint32_t word,
                                         uint32_t canary, uint32_t trampoline) {
  return count != 0 && index < count &&
      word == (index == count - 1 ? trampoline : canary);
}
static_assert(stage1_stack_word_matches(0, 2, 0x55, 0x55, 0x42));
static_assert(stage1_stack_word_matches(1, 2, 0x42, 0x55, 0x42));
static_assert(!stage1_stack_word_matches(0, 2, 0x99, 0x55, 0x42));
static_assert(!stage1_stack_word_matches(1, 2, 0x99, 0x55, 0x42));
static_assert(!stage1_stack_word_matches(1, 2, 0x55, 0x55, 0x42));

void record_check(const char *name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    ++passed;
    BOARD::diag_printf("[C6_STAGE1] PASS %s (=%lu)\n", name, got);
  } else {
    ++failed;
    record_fail(name, got, want);
    BOARD::diag_printf("[C6_STAGE1] FAIL %s: got %lu want %lu\n", name, got, want);
  }
}

#if defined(__riscv)
// C6 の呼出しの記録の配置 (on-target の一部)。
// 実機の stack 上の枠 (16B 整列、512B) に呼び元の SP を置き、記録 [ret_sp + CALL_RECORD_OFFSET, +32) が
// 呼び先の窓 (open_window) の外、かつ窓の上端より上にあることを確かめる。ret_sp は非整列にして、
// 窓の上端の切り下げ (ret_sp & ~15) が効く場合も見る。
// 組めていないもの (足場が要る): PMP の pmpaddr の読みと、U 呼び先から記録へ書いて fault を起こす試験
// (U 側の呼び先と fault 受けの足場が要る)。記録の鎖の改ざん検出は thread 型が要るため host 試験で代替する。
alignas(16) uint8_t stack_ledger_frame[512];

void stack_ledger_placement_check() {
  static_assert(ARCH::CALL_RECORD_OFFSET == 0, "stack record offset must be 0 (record sits at ret_sp)");
  static_assert(ARCH::CALL_RECORD_BYTES == 32, "stack record slot is 32 bytes");
  const uintptr_t stack_lo = reinterpret_cast<uintptr_t>(&stack_ledger_frame[0]);
  const uintptr_t ret_sp = stack_lo + 396u; // 0x18C: 非整列。窓の上端は stack_lo + 384 (= ret_sp & ~15)
  const shizuku::stack_window win = shizuku::open_window(ret_sp, stack_lo);
  const uintptr_t record = ARCH::record_return_sp(ret_sp);
  record_check("stack_ledger.window_valid", win.is_valid(), win.is_valid() ? 1u : 0u, 1u);
  record_check("stack_ledger.window_hi_aligned", win.hi == stack_lo + 384u,
               static_cast<unsigned long>(win.hi - stack_lo), 384u);
  record_check("stack_ledger.record_is_ret_sp", record == ret_sp,
               static_cast<unsigned long>(record - stack_lo), 396u);
  record_check("stack_ledger.record_above_window",
               record >= win.hi && !(record >= win.lo && record < win.hi),
               static_cast<unsigned long>(record - stack_lo), 384u);
}
#endif

// ---- U→U の往復サイクル計測 ------------------------------------------------------------
static_assert((uintptr_t)object_api::GET_TIME_US == 34); // existing worker's immediate
void time_bench() {
  auto &r = shizuku_time_cost_record;
  r.magic = 0x54494D45; r.version = 1; r.done = 0; r.rounds = 2048;
  auto invoke = [](uintptr_t cmd) {
    return ARCH::syscall((uintptr_t)object_api::CALL_METHOD,
                         OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, cmd);
  };
  const uint64_t before = BOARD::time_us();
  const auto pair = invoke(40);
  const uint64_t after = BOARD::time_us();
  auto *w = reinterpret_cast<volatile uint32_t *>(u_mode_stage1_data_pool) + 48;
  const uint64_t first = (uint64_t(w[1]) << 32) | w[0];
  const uint64_t last = (uint64_t(w[3]) << 32) | w[2];
  const bool reads_ok = pair.error == 0 && pair.value == 0 && w[4] == 0 && w[5] == 2;
  const bool monotonic = last >= first && last - first <= 1000000;
  const bool bracket = before <= first && last <= after && after - before <= 1000000;
  record_check("time: U reads succeed", reads_ok, w[4], 0);
  record_check("time: U monotonic", monotonic, (unsigned long)(last - first), 1000000);
  record_check("time: privileged bracket", bracket, (unsigned long)(after - before), 1000000);
  r.first_low = uint32_t(first); r.first_high = uint32_t(first >> 32);
  r.last_low = uint32_t(last); r.last_high = uint32_t(last >> 32);
  r.before_low = uint32_t(before); r.before_high = uint32_t(before >> 32);
  r.after_low = uint32_t(after); r.after_high = uint32_t(after >> 32);
  r.counter_enabled = ARCH::cycle_counter_enable() ? 1 : 0;
  record_check("time: counter enabled", r.counter_enabled == 1, r.counter_enabled, 1);
  if (!r.counter_enabled) { r.done = 1; return; }
  auto measure = [&](uintptr_t cmd, bool &ok) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t start = ARCH::cycle_counter_read();
    const auto out = invoke(cmd);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t elapsed = ARCH::cycle_counter_read() - start;
    ok = out.error == 0 && out.value == 0 && w[4] == 0 && w[5] == 2048;
    return elapsed;
  };
  bool base_ok, raw_ok;
  r.baseline_total = measure(42, base_ok);
  r.raw_total = measure(41, raw_ok);
  r.errors = w[4];
  r.baseline_mean = r.baseline_total / r.rounds;
  r.raw_mean = r.raw_total / r.rounds;
  r.ok = reads_ok && monotonic && bracket && base_ok && raw_ok && r.raw_total > r.baseline_total;
  r.net_mean = r.ok ? (r.raw_total - r.baseline_total) / r.rounds : 0;
  record_check("time: cost samples valid", r.ok, r.errors, 0);
  r.done = 1;
  BOARD::diag_printf("[COST] GET_TIME_US U rounds=%lu baseline=%lu raw=%lu net=%lu cyc ok=%lu\n",
      (unsigned long)r.rounds, (unsigned long)r.baseline_mean,
      (unsigned long)r.raw_mean, (unsigned long)r.net_mean, (unsigned long)r.ok);
}

constexpr uint32_t U_COST_ROUNDS = 2048;
constexpr uint32_t U_COST_WARMUP = 32;
constexpr uintptr_t U_COST_CMD_METHOD_HOP = 20;
constexpr uintptr_t U_COST_CMD_CREATE_DESC = 21;
constexpr uintptr_t U_COST_CMD_DESC_HOP = 22;
constexpr uintptr_t U_COST_CMD_METHOD_BASE = 23;
constexpr uintptr_t U_COST_CMD_DESC_BASE = 24;
constexpr uintptr_t U_COST_ECHO = 0x42;

struct u_cost_stat {
  uint32_t min;
  uint32_t mean;
  uint32_t warmup;
  uint32_t samples;
  uint32_t entries;
  bool ok;
  bool progress;
};

// M から PROBE を cmd で呼び、往復を測る。M→PROBE の入退出は土台にも hop にも同じだけ乗る。
u_cost_stat u_cost_measure(uintptr_t cmd) {
  u_cost_stat stat{0xFFFFFFFFu, 0, 0, 0, 0, true, true};
  uint64_t total = 0;
  auto *entries = reinterpret_cast<volatile uint32_t *>(u_mode_driver_data_pool) + 2;
  const uint32_t before_entries = *entries;
  for (uint32_t i = 0; i < U_COST_WARMUP + U_COST_ROUNDS; ++i) {
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t started = ARCH::cycle_counter_read();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const auto result = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                      OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, cmd);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t ended = ARCH::cycle_counter_read();
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (result.error != 0 || result.value != U_COST_ECHO)
      stat.ok = false;
    const uint32_t elapsed = ended - started;
    if (elapsed == 0) stat.progress = false;
    if (i < U_COST_WARMUP) {
      ++stat.warmup;
      continue;
    }
    ++stat.samples;
    if (elapsed < stat.min)
      stat.min = elapsed;
    total += elapsed;
  }
  stat.mean = static_cast<uint32_t>(total / U_COST_ROUNDS);
  stat.entries = *entries - before_entries;
  return stat;
}

constexpr bool u_cost_valid(const u_cost_stat &base, const u_cost_stat &hop) {
  return base.ok && hop.ok && base.progress && hop.progress &&
      base.warmup == U_COST_WARMUP && hop.warmup == U_COST_WARMUP &&
      base.samples == U_COST_ROUNDS && hop.samples == U_COST_ROUNDS &&
      base.entries == 0 && hop.entries == U_COST_WARMUP + U_COST_ROUNDS &&
      hop.min > base.min && hop.mean > base.mean;
}
constexpr u_cost_stat kCostBase{100, 110, U_COST_WARMUP, U_COST_ROUNDS, 0, true, true};
constexpr u_cost_stat kCostHop{200, 220, U_COST_WARMUP, U_COST_ROUNDS,
                               U_COST_WARMUP + U_COST_ROUNDS, true, true};
static_assert(u_cost_valid(kCostBase, kCostHop));
static_assert(!u_cost_valid(kCostBase, {200, 220, U_COST_WARMUP, U_COST_ROUNDS, 2080, false, true}));
static_assert(!u_cost_valid(kCostBase, {200, 220, U_COST_WARMUP, U_COST_ROUNDS, 2080, true, false}));
static_assert(!u_cost_valid(kCostBase, {200, 220, 31, U_COST_ROUNDS, 2080, true, true}));
static_assert(!u_cost_valid(kCostBase, {200, 220, U_COST_WARMUP, 2047, 2080, true, true}));
static_assert(!u_cost_valid(kCostBase, {200, 220, U_COST_WARMUP, U_COST_ROUNDS, 2079, true, true}));
static_assert(!u_cost_valid(kCostBase, {100, 220, U_COST_WARMUP, U_COST_ROUNDS, 2080, true, true}));
static_assert(!u_cost_valid(kCostBase, {200, 110, U_COST_WARMUP, U_COST_ROUNDS, 2080, true, true}));

void u_cost_bench() {
  if constexpr (!ARCH::HAS_CYCLE_COUNTER) {
    return;
  } else {
    auto &rec = shizuku_c6_u_cost_record;
    rec.magic = 0x55435354u;
    rec.version = 2;
    rec.rounds = U_COST_ROUNDS;
    rec.done = 0;
    rec.method_checked_ok = 0; rec.desc_checked_ok = 0;
    rec.method_net_min = 0; rec.method_net_mean = 0;
    rec.desc_net_min = 0; rec.desc_net_mean = 0;
    rec.method_base_raw_min = 0; rec.method_base_raw_mean = 0;
    rec.method_hop_raw_min = 0; rec.method_hop_raw_mean = 0;
    rec.desc_base_raw_min = 0; rec.desc_base_raw_mean = 0;
    rec.desc_hop_raw_min = 0; rec.desc_hop_raw_mean = 0;
    rec.desc_create_error = 0;
    rec.method_base_warmup = 0; rec.method_base_samples = 0;
    rec.method_hop_warmup = 0; rec.method_hop_samples = 0;
    rec.desc_base_warmup = 0; rec.desc_base_samples = 0;
    rec.desc_hop_warmup = 0; rec.desc_hop_samples = 0;
    rec.method_hop_entries = 0; rec.desc_hop_entries = 0;
    rec.progress_ok = 0;
    rec.counter_enabled = ARCH::cycle_counter_enable() ? 1u : 0u;
    record_check("stage1: U-to-U cost: counter enabled", rec.counter_enabled == 1, rec.counter_enabled, 1);
    if (!rec.counter_enabled) {
      BOARD::diag_printf("[UCOST] INVALID counter\n");
      rec.done = 1;
      return;
    }
    // PROBE の表に DRIVER への記述子を 1 本作る (index は PROBE の data 窓 +28 に残る)。
    const auto made = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                    OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, U_COST_CMD_CREATE_DESC);
    const bool desc_created = made.error == 0 && made.value == U_COST_ECHO;
    rec.desc_create_error = desc_created ? 0u : static_cast<uint32_t>(made.error != 0 ? made.error : made.value);

    const u_cost_stat method_base = u_cost_measure(U_COST_CMD_METHOD_BASE);
    const u_cost_stat method_hop = u_cost_measure(U_COST_CMD_METHOD_HOP);
    rec.method_base_raw_min = method_base.min;
    rec.method_base_raw_mean = method_base.mean;
    rec.method_hop_raw_min = method_hop.min;
    rec.method_hop_raw_mean = method_hop.mean;
    rec.method_base_warmup = method_base.warmup;
    rec.method_base_samples = method_base.samples;
    rec.method_hop_warmup = method_hop.warmup;
    rec.method_hop_samples = method_hop.samples;
    rec.method_hop_entries = method_hop.entries;
    const bool method_ok = u_cost_valid(method_base, method_hop);
    rec.method_checked_ok = method_ok ? 1u : 0u;
    if (method_ok) {
      rec.method_net_min = method_hop.min - method_base.min;
      rec.method_net_mean = method_hop.mean - method_base.mean;
    }

    bool desc_ok = desc_created;
    u_cost_stat desc_base{};
    u_cost_stat desc_hop{};
    if (desc_created) {
      desc_base = u_cost_measure(U_COST_CMD_DESC_BASE);
      desc_hop = u_cost_measure(U_COST_CMD_DESC_HOP);
      rec.desc_base_raw_min = desc_base.min;
      rec.desc_base_raw_mean = desc_base.mean;
      rec.desc_hop_raw_min = desc_hop.min;
      rec.desc_hop_raw_mean = desc_hop.mean;
      rec.desc_base_warmup = desc_base.warmup;
      rec.desc_base_samples = desc_base.samples;
      rec.desc_hop_warmup = desc_hop.warmup;
      rec.desc_hop_samples = desc_hop.samples;
      rec.desc_hop_entries = desc_hop.entries;
      desc_ok = u_cost_valid(desc_base, desc_hop);
      if (desc_ok) {
        rec.desc_net_min = desc_hop.min - desc_base.min;
        rec.desc_net_mean = desc_hop.mean - desc_base.mean;
      }
    }
    rec.desc_checked_ok = desc_ok ? 1u : 0u;
    rec.progress_ok = method_base.progress && method_hop.progress && desc_created &&
                      desc_base.progress && desc_hop.progress ? 1u : 0u;
    rec.done = 1;

    if (method_ok) BOARD::diag_printf(
        "[UCOST] U->U method 1 hop net min %lu mean %lu cyc [base raw min %lu mean %lu, hop raw min %lu mean %lu]\n",
        (unsigned long)rec.method_net_min, (unsigned long)rec.method_net_mean,
        (unsigned long)rec.method_base_raw_min, (unsigned long)rec.method_base_raw_mean,
        (unsigned long)rec.method_hop_raw_min, (unsigned long)rec.method_hop_raw_mean);
    else BOARD::diag_printf("[UCOST] method INVALID\n");
    if (desc_ok) BOARD::diag_printf(
        "[UCOST] U->U desc   1 hop net min %lu mean %lu cyc [base raw min %lu mean %lu, hop raw min %lu mean %lu] create_err %lu\n",
        (unsigned long)rec.desc_net_min, (unsigned long)rec.desc_net_mean,
        (unsigned long)rec.desc_base_raw_min, (unsigned long)rec.desc_base_raw_mean,
        (unsigned long)rec.desc_hop_raw_min, (unsigned long)rec.desc_hop_raw_mean,
        (unsigned long)rec.desc_create_error);
    else BOARD::diag_printf("[UCOST] descriptor INVALID\n");

    record_check("stage1: U-to-U cost: method valid", method_ok,
                 method_ok ? 1u : 0u, 1u);
    record_check("stage1: U-to-U cost: descriptor valid",
                 desc_ok, desc_ok ? 1u : 0u, 1u);
  }
}

} // namespace

void c6_stage1_safety() {
  BOARD::diag_printf("[C6_STAGE1] starting stage 1 U-mode + PMP safety verification\n");
#if defined(__riscv)
  stack_ledger_placement_check();
#endif

  // 0. 明示的なオブジェクト所有 range (code / data / stack / return trampoline) の登録
  g_c6_stage1_u_bounds.owner_id = OBJECT_STAGE1_PROBE;
  g_c6_stage1_u_bounds.code_base = reinterpret_cast<uintptr_t>(&c6_stage1_u_code_start);
  g_c6_stage1_u_bounds.code_limit = reinterpret_cast<uintptr_t>(&c6_stage1_u_code_end);
  if (g_c6_stage1_u_bounds.code_limit <= g_c6_stage1_u_bounds.code_base) {
    BOARD::panic("c6_stage1: invalid code bounds (fallback prohibited)");
  }
  g_c6_stage1_u_bounds.data_base = reinterpret_cast<uintptr_t>(u_mode_stage1_data_pool);
  g_c6_stage1_u_bounds.data_limit = g_c6_stage1_u_bounds.data_base + sizeof(u_mode_stage1_data_pool);
  g_c6_stage1_u_bounds.u_return_trampoline = reinterpret_cast<uintptr_t>(&c6_stage1_u_return_trampoline);
  g_c6_stage1_u_bounds.role = c6_stage1_role::App;
  g_c6_stage1_u_bounds.mmio_base = 0;
  g_c6_stage1_u_bounds.mmio_limit = 0;
  g_c6_stage1_u_bounds.update_precomputed();

  // ドライバオブジェクトの登録 (role=Driver, MMIO 窓: 0x60000000..0x60001000)
  g_c6_stage1_driver_bounds.owner_id = OBJECT_STAGE1_DRIVER;
  g_c6_stage1_driver_bounds.code_base = reinterpret_cast<uintptr_t>(&c6_stage1_u_code_start);
  g_c6_stage1_driver_bounds.code_limit = reinterpret_cast<uintptr_t>(&c6_stage1_u_code_end);
  g_c6_stage1_driver_bounds.data_base = reinterpret_cast<uintptr_t>(u_mode_driver_data_pool);
  g_c6_stage1_driver_bounds.data_limit = g_c6_stage1_driver_bounds.data_base + sizeof(u_mode_driver_data_pool);
  g_c6_stage1_driver_bounds.u_return_trampoline = reinterpret_cast<uintptr_t>(&c6_stage1_u_return_trampoline);
  g_c6_stage1_driver_bounds.role = c6_stage1_role::Driver;
  g_c6_stage1_driver_bounds.mmio_base = 0x60000000u;
  g_c6_stage1_driver_bounds.mmio_limit = 0x60001000u;
  g_c6_stage1_driver_bounds.update_precomputed();

  // 2 つの object (U と driver) が 1 本の thread stack を共有する。thread の stack 範囲は
  // bootstrap/spawn が登録済み (set_stack_bounds)。ここでは登録しない。
  auto &thread = shizuku::kernel_instance.current_thread();

  // callee 窓 = ecall 時点の M の sp の下 K。sp はこの関数の中で動かない (ARCH::syscall は always_inline)。
  uintptr_t stage1_m_sp = 0;
  asm volatile("mv %0, sp" : "=r"(stage1_m_sp));
  const uintptr_t stage1_win_hi = stage1_m_sp & ~uintptr_t(15);
  constexpr uint32_t U_STACK_CANARY = 0x5A5A5A5Au;

  // target pointer の設定
  const uintptr_t kstack_addr = reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack) + 16u;
  volatile uint32_t caller_stack_sentinel = 0xC001CAFEu;
  const uintptr_t caller_sentinel_addr = reinterpret_cast<uintptr_t>(&caller_stack_sentinel);
  constexpr uintptr_t target_mmio_addr = 0x60000008u; // UART0 CONF0 register (safe read)

  auto *data_pool_words = reinterpret_cast<volatile uintptr_t *>(u_mode_stage1_data_pool);
  data_pool_words[0] = kstack_addr;
  data_pool_words[1] = caller_sentinel_addr;
  data_pool_words[2] = target_mmio_addr;
  data_pool_words[3] = reinterpret_cast<uintptr_t>(u_mode_driver_data_pool);
  data_pool_words[5] = OBJECT_STAGE1_DRIVER;
  data_pool_words[6] = METHOD_STAGE1_PROBE;
  data_pool_words[8] = OBJECT_STAGE1_PROBE;
  // cmd=30: thread の stack 領域の 1 語下 (本物の溢れ)。窓の伸長では救われず fault になる。
  data_pool_words[9] = thread.stk.stack_lo - 4u;

  auto *drv_pool_words = reinterpret_cast<volatile uintptr_t *>(u_mode_driver_data_pool);
  drv_pool_words[0] = target_mmio_addr;
  drv_pool_words[1] = reinterpret_cast<uintptr_t>(u_mode_stage1_data_pool);
  drv_pool_words[3] = OBJECT_STAGE1_PROBE;
  drv_pool_words[4] = METHOD_STAGE1_PROBE;

  // 1. オブジェクト登録
  // PROBE は純粋な非特権 (OBJECT_UNPRIVILEGED) として登録 (kernel_role は付与しない)。
  const auto create_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CREATE_OBJECT),
      OBJECT_STAGE1_PROBE,
      reinterpret_cast<uintptr_t>(&u_mode_probe_worker),
      OBJECT_UNPRIVILEGED);
  record_check("stage1: create unprivileged probe object",
               create_res.error == 0, create_res.error, 0);

  // PROBE (親) から直接の子として DRIVER (OBJECT_STAGE1_DRIVER) を CREATE_OBJECT させる。
  // 発行時の current_object は OBJECT_STAGE1_PROBE となるため、DRIVER の creator は PROBE となり
  // 正当な親子関係が樹立される (U 側の kernel_role 回避)。
  const auto create_drv_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      17 /* cmd=17: create driver child object */);
  record_check("stage1: create unprivileged driver object",
               create_drv_res.error == 0 && create_drv_res.value == 0,
               create_drv_res.error == 0 ? create_drv_res.value : create_drv_res.error, 0);

  if (create_res.error != 0 || create_drv_res.error != 0 || create_drv_res.value != 0) {
    BOARD::diag_printf("[C6_STAGE1] ABORT: probe object creation failed; dependent tests aborted\n");
    return;
  }

  const auto denied_create = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, 25);
  record_check("stage1: U creator cannot create privileged child",
      denied_create.error == 0 && denied_create.value == (uintptr_t)object_error::NOT_PRIVILEGED,
      denied_create.error != 0 ? denied_create.error : denied_create.value,
      (uintptr_t)object_error::NOT_PRIVILEGED);

  // 2. 0x802 U-mode 読み取り診断
  g_c6_probe_0x802_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_0x802_insn_addr);
  const auto diag_0x802 = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      1 /* cmd=1 */);

  if (shizuku_c6_u_mode_diag[0] == 0) {
    if (diag_0x802.error == 0 && diag_0x802.value != 0xFFFFFFFFu) {
      shizuku_c6_u_mode_diag[0] = 1;
      shizuku_c6_u_mode_diag[1] = diag_0x802.value;
    }
  }

  const uint32_t status_0x802 = shizuku_c6_u_mode_diag[0];
  const bool status_valid = (status_0x802 == 1u || status_0x802 == 2u);
  record_check("stage1: 0x802 U-mode read status is deterministic (1=ok, 2=illegal)",
               status_valid, status_0x802, status_0x802 ? status_0x802 : 2u);

  if (status_0x802 == 1u) {
    record_check("stage1: 0x802 read value returned non-error",
                 diag_0x802.error == 0 && diag_0x802.value != 0xFFFFFFFFu, 1, 1);
  } else if (status_0x802 == 2u) {
    record_check("stage1: illegal instruction trap confirmed (not disguised as success)",
                 diag_0x802.value == 0xFFFFFFFFu, 1, 1);
  }

  // 3. PMP 境界隔離テスト: U-mode からカーネルスタックの読み取り試行
  g_c6_probe_pmp_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_pmp_fault_insn_addr);
  const auto pmp_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      2 /* cmd=2 */);

  record_check("stage1: PMP denied U-mode reading kernel stack (fault trapped)",
               pmp_res.error == 0 && pmp_res.value == 0xDEADBEEFu && shizuku_c6_u_mode_diag[3] > 0,
               shizuku_c6_u_mode_diag[3], 1);
  record_check("stage1: PMP fault exact mcause is 5 (Load Access Fault)",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);
  record_check("stage1: PMP fault exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_pmp_fault_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_pmp_fault_insn_addr));
  record_check("stage1: PMP fault exact mtval is target kstack address",
               shizuku_c6_u_mode_diag[6] == kstack_addr, shizuku_c6_u_mode_diag[6], kstack_addr);

  // 4. caller-stack 隔離テスト
  g_c6_probe_caller_stack_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_caller_stack_fault_insn_addr);
  const auto caller_stack_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      5 /* cmd=5 */);

  record_check("stage1: PMP denied U-mode reading caller stack sentinel (fault trapped)",
               caller_stack_res.error == 0 && caller_stack_res.value == 0xCAFEBABEu && shizuku_c6_u_mode_diag[7] > 0,
               shizuku_c6_u_mode_diag[7], 1);
  record_check("stage1: caller stack fault exact mcause is 5 (Load Access Fault)",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);
  record_check("stage1: caller stack fault exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_caller_stack_fault_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_caller_stack_fault_insn_addr));
  record_check("stage1: caller stack fault exact mtval is caller sentinel address",
               shizuku_c6_u_mode_diag[6] == caller_sentinel_addr, shizuku_c6_u_mode_diag[6], caller_sentinel_addr);
  record_check("stage1: caller stack sentinel intact after return",
               caller_stack_sentinel == 0xC001CAFEu, caller_stack_sentinel, 0xC001CAFEu);

  // 5. U-mode ecall 往復と信頼 stack 切り替えの検証
  for (size_t i = 0; i < 3; ++i) shizuku_c6_u_ecall_diag[i] = 0;
  const auto ecall_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      3 /* cmd=3 */);
  record_check("stage1: U-mode ecall successfully entered M-mode and returned via trampoline",
               ecall_res.error == 0 && ecall_res.value == OBJECT_STAGE1_PROBE,
               ecall_res.value, OBJECT_STAGE1_PROBE);
  record_check("stage1: U-mode ecall counter incremented",
               shizuku_c6_u_mode_diag[2] > 0, shizuku_c6_u_mode_diag[2], 1);
  record_check("stage1: U-mode ecall trap mcause is 8 (Environment call from U-mode)",
               shizuku_c6_u_ecall_diag[0] == 8u, shizuku_c6_u_ecall_diag[0], 8u);
  const uintptr_t u_ecall_mepc = shizuku_c6_u_ecall_diag[1];
  const uintptr_t u_code_base = g_c6_stage1_u_bounds.code_base;
  const uintptr_t u_code_limit = g_c6_stage1_u_bounds.code_limit;
  const bool u_ecall_mepc_in_bounds = u_ecall_mepc >= u_code_base && u_ecall_mepc < u_code_limit;
  record_check("stage1: U-mode ecall trap mepc within object code bounds",
               u_ecall_mepc_in_bounds, u_ecall_mepc_in_bounds ? 1 : 0, 1);
  const uintptr_t u_ecall_resume_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ecall_addr) + 4;
  record_check("stage1: U-mode ecall trap exact mepc is probe ecall addr + 4 (resume pc)",
               shizuku_c6_u_ecall_diag[1] == u_ecall_resume_pc,
               shizuku_c6_u_ecall_diag[1], u_ecall_resume_pc);

  // 6. 非特権からの特権操作の拒否検証 (U から特権 API 拒否)
  const auto unpriv_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      4 /* cmd=4: call unprivileged primitive */);
  record_check("stage1: unprivileged primitive call was denied",
               unpriv_res.value != 0, unpriv_res.value, 1);

  // 7. Multi-trap combo
  volatile uintptr_t caller_sp_before = 0;
#if defined(__riscv)
  asm volatile("mv %0, sp" : "=r"(caller_sp_before));
#endif
  g_c6_probe_combo_0x802_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_combo_0x802_insn_addr);
  g_c6_probe_combo_pmp_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_combo_pmp_fault_insn_addr);
  const uint32_t combo_pmp_faults_before = shizuku_c6_u_mode_diag[3];
  const auto combo_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      6 /* cmd=6: multi-trap combo */);
  volatile uintptr_t caller_sp_after = 0;
#if defined(__riscv)
  asm volatile("mv %0, sp" : "=r"(caller_sp_after));
#endif

  record_check("stage1: multi-trap combo returned correct computed value",
               combo_res.error == 0 && combo_res.value == (0x5AFE0000u | OBJECT_STAGE1_PROBE),
               combo_res.value, 0x5AFE0000u | OBJECT_STAGE1_PROBE);
  record_check("stage1: caller SP exactly retained across multi-trap invocation",
               caller_sp_after == caller_sp_before, caller_sp_after, caller_sp_before);
  const bool is_privileged = ARCH::current_priv();
  record_check("stage1: caller privileged state maintained as M-mode after return",
               is_privileged, is_privileged ? 1 : 0, 1);
  record_check("stage1: multi-trap combo incremented PMP fault counter by 1",
               shizuku_c6_u_mode_diag[3] == combo_pmp_faults_before + 1u,
               shizuku_c6_u_mode_diag[3], combo_pmp_faults_before + 1u);
  record_check("stage1: multi-trap combo exact fault mcause is 5",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);
  record_check("stage1: multi-trap combo exact fault mepc is combo probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_combo_pmp_fault_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_combo_pmp_fault_insn_addr));
  record_check("stage1: multi-trap combo exact fault mtval is kstack address",
               shizuku_c6_u_mode_diag[6] == kstack_addr, shizuku_c6_u_mode_diag[6], kstack_addr);

  // 8. 窓を閉じた後の検査。callee 窓 [win_hi-K, win_hi) にカナリアを敷き、何もしない U callee
  // (未定義 cmd=99 は a0=0 で ret) を呼ぶ。呼び手は M (特権) なので、M -> U の戻りは窓をゼロ化しない
  // (設計者の決定: M は信頼できるソフトウェアなので U callee の残りを消さない)。戻った直後に (関数呼出しを
  // 挟まず) 窓の最下位 16 語 (resume frame より下で、上側の使用から離れた語) がカナリアのまま残ることを見る。
  // 旧は resume frame より下の全語が 0 (ゼロ化された) ことを見ていた。実機では未実行。
  constexpr size_t STAGE1_WIN_WORDS = shizuku::kStackWindowStep / sizeof(uint32_t);
  constexpr size_t STAGE1_FRAME_WORDS = RV32_FRAME_BYTES / sizeof(uint32_t);
  // callee 窓の上端は C++ の sp からは推測しない。ARCH::syscall は ecall の前に gp/tp/s0 の退避枠を sp から
  // 取るため、ecall 時点の sp (= U callee の入場 sp = win_hi) は stage1_win_hi より小さい。U callee 自身に
  // 入場 sp を返させて (cmd 32) 実測し、窓の位置と caller 枠の位置関係を確かめてから使う。
  const auto sp_probe_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      32 /* cmd=32: return entry sp */);
  const uintptr_t stage1_callee_hi = sp_probe_res.value;
  record_check("stage1: measured callee window top is 16B aligned, below M sp by a small syscall spill, "
               "inside thread stack, and the M caller frame lies above it",
               sp_probe_res.error == 0 && (stage1_callee_hi & 15u) == 0u &&
                   stage1_callee_hi <= stage1_win_hi && stage1_win_hi - stage1_callee_hi <= 0x100u &&
                   stage1_callee_hi >= thread.stk.stack_lo + shizuku::kStackWindowStep &&
                   stage1_callee_hi <= thread.stk.stack_hi &&
                   caller_sentinel_addr >= stage1_callee_hi,
               stage1_callee_hi, stage1_win_hi);
  auto *u_stack_words = reinterpret_cast<volatile uint32_t *>(stage1_callee_hi - shizuku::kStackWindowStep);
  // 事前に最下位 16 語を 0 にする。canary を敷くのは M ではなく U callee 自身 (cmd 36): M の ecall の間は
  // カーネルの C の stack が M の trap frame (窓の上端 144B) の直下から窓の中へ下へ伸び、callee に入る前に
  // 最下位側の語を上書きするため (実機の診断で確認: ecall_finish の戻り番地などが i=7, 11 に残った)。
  // callee が入場した後に自分で書いた語は、M への戻り (trusted stack 上のカーネル + 窓の上端 144B の再開 frame)
  // では触られない。0 から始めるので、canary が見えるなら callee が書いて戻りで消えなかったことになる。
  constexpr size_t STAGE1_CANARY_CHECK_WORDS = 16;
  static_assert(STAGE1_CANARY_CHECK_WORDS <= STAGE1_WIN_WORDS - STAGE1_FRAME_WORDS);
  for (size_t i = 0; i < STAGE1_CANARY_CHECK_WORDS; ++i)
    u_stack_words[i] = 0;
  const auto closed_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      36 /* cmd=36: U callee writes the canary into its own lowest 16 window words, then returns 0 */);
  // 戻った直後 (関数呼出しを挟まず) に最下位 16 語 (窓の下端から 64B) を見る。最初の食い違いの添字と値は
  // 失敗の記録の got に残す: got = (添字 << 16) | (その語の下位 16bit)、want = canary の下位 16bit。
  // 全部一致なら got = want = 1。
  size_t canary_bad_index = STAGE1_CANARY_CHECK_WORDS;
  uint32_t canary_bad_value = 0;
  for (size_t i = 0; i < STAGE1_CANARY_CHECK_WORDS; ++i) {
    const uint32_t word = u_stack_words[i];
    if (word != U_STACK_CANARY) {
      canary_bad_index = i;
      canary_bad_value = word;
      break;
    }
  }
  const bool canary_intact = canary_bad_index == STAGE1_CANARY_CHECK_WORDS;
  record_check("stage1: M -> U return does not zero the callee window (U callee's own lowest 16 window words keep the canary)",
               closed_res.error == 0 && closed_res.value == 0 && canary_intact,
               canary_intact ? 1ul : static_cast<unsigned long>((canary_bad_index << 16) | (canary_bad_value & 0xFFFFu)),
               canary_intact ? 1ul : static_cast<unsigned long>(U_STACK_CANARY & 0xFFFFu));
  const auto sp_probe_res2 = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      32 /* cmd=32: return entry sp */);
  record_check("stage1: callee entry sp is the same on a second call (window position is stable)",
               sp_probe_res2.error == 0 && sp_probe_res2.value == stage1_callee_hi,
               sp_probe_res2.value, stage1_callee_hi);

  // 9. 本番判定述語によるオブジェクト ID 束縛・拒否の検証
  const bool auth_probe = shizuku_c6_is_authorized_u_object(OBJECT_STAGE1_PROBE, OBJECT_STAGE1_PROBE);
  const bool auth_driver = shizuku_c6_is_authorized_u_object(OBJECT_STAGE1_DRIVER, OBJECT_STAGE1_DRIVER);
  const bool reject_foreign_owner = !shizuku_c6_is_authorized_u_object(0x62u, OBJECT_STAGE1_PROBE);
  const bool reject_foreign_cur = !shizuku_c6_is_authorized_u_object(OBJECT_STAGE1_PROBE, 0x62u);
  const bool reject_zero = !shizuku_c6_is_authorized_u_object(0u, 0u);
  record_check("stage1: production predicate accepts authorized probe and driver",
               auth_probe && auth_driver, 1, 1);
  record_check("stage1: production predicate rejects foreign owner ID", reject_foreign_owner, reject_foreign_owner ? 1 : 0, 1);
  record_check("stage1: production predicate rejects foreign current_object", reject_foreign_cur, reject_foreign_cur ? 1 : 0, 1);
  record_check("stage1: production predicate rejects uninitialized 0x0", reject_zero, reject_zero ? 1 : 0, 1);

  // 10. 本番スタック切り替え述語の検証
  const uintptr_t test_u_sp = thread.stk.stack_lo + 512u;
  const uintptr_t kstack_valid_frame = reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack) + 3600u;
  const uintptr_t routed_m_sp = shizuku_c6_get_m_handler_stack(test_u_sp, kstack_valid_frame);
  const uintptr_t expected_snapshot = (kstack_valid_frame + 144u);
  const bool routed_inside_kstack = (routed_m_sp >= reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack) &&
                                     routed_m_sp <= reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack + sizeof(shizuku_c6_kernel_stack)));
  const bool routed_outside_u_stack = (routed_m_sp < thread.stk.stack_lo ||
                                       routed_m_sp > thread.stk.stack_hi);
  record_check("stage1: M handler stack routed inside trusted kernel stack as valid aligned snapshot",
               routed_inside_kstack && (routed_m_sp == expected_snapshot), routed_m_sp, expected_snapshot);
  record_check("stage1: M handler stack routed strictly outside U stack",
               routed_outside_u_stack, routed_outside_u_stack ? 1 : 0, 1);

  const uintptr_t kstack_unaligned_frame = kstack_valid_frame + 4u;
  const uintptr_t rejected_unaligned_sp = shizuku_c6_get_m_handler_stack(test_u_sp, kstack_unaligned_frame);
  record_check("stage1: M handler stack rejects unaligned frame (fail-closed 0)",
               rejected_unaligned_sp == 0, rejected_unaligned_sp, 0);

  const uintptr_t kstack_underflow_frame = reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack) + 128u;
  const uintptr_t rejected_underflow_sp = shizuku_c6_get_m_handler_stack(test_u_sp, kstack_underflow_frame);
  record_check("stage1: M handler stack rejects frame below guard headroom (fail-closed 0)",
               rejected_underflow_sp == 0, rejected_underflow_sp, 0);

  // 11. 窓外ストアアクセスで fault
  // 11a. U store to kernel stack (cmd 7)
  volatile uint32_t *kstack_word = reinterpret_cast<volatile uint32_t *>(kstack_addr);
  *kstack_word = 0x5EA1ED00u;
  g_c6_probe_ustore_kstack_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_kstack_insn_addr);
  const auto ustore_kstack_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      7 /* cmd=7 */);
  g_c6_probe_ustore_kstack_pc = 0;
  record_check("stage1: U store to kernel stack denied (fault trapped)",
               ustore_kstack_res.error == 0 && ustore_kstack_res.value == 0xE008u && shizuku_c6_u_mode_diag[8] == 1u,
               shizuku_c6_u_mode_diag[8], 1);
  record_check("stage1: U kernel stack store exact mcause is 7 (Store/AMO Access Fault)",
               shizuku_c6_u_mode_diag[4] == 7u, shizuku_c6_u_mode_diag[4], 7u);
  record_check("stage1: U kernel stack store exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_kstack_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_kstack_insn_addr));
  record_check("stage1: U kernel stack store exact mtval is kstack address",
               shizuku_c6_u_mode_diag[6] == kstack_addr, shizuku_c6_u_mode_diag[6], kstack_addr);
  record_check("stage1: kernel stack word intact after denied U store",
               *kstack_word == 0x5EA1ED00u, *kstack_word, 0x5EA1ED00u);

  // 11b. U store to caller stack sentinel (cmd 8)
  g_c6_probe_ustore_caller_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_caller_insn_addr);
  const auto ustore_caller_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      8 /* cmd=8 */);
  g_c6_probe_ustore_caller_pc = 0;
  record_check("stage1: U store to caller stack denied (fault trapped)",
               ustore_caller_res.error == 0 && ustore_caller_res.value == 0xE009u && shizuku_c6_u_mode_diag[9] == 1u,
               shizuku_c6_u_mode_diag[9], 1);
  record_check("stage1: U caller stack store exact mcause is 7 (Store/AMO Access Fault)",
               shizuku_c6_u_mode_diag[4] == 7u, shizuku_c6_u_mode_diag[4], 7u);
  record_check("stage1: U caller stack store exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_caller_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_caller_insn_addr));
  record_check("stage1: U caller stack store exact mtval is caller sentinel address",
               shizuku_c6_u_mode_diag[6] == caller_sentinel_addr, shizuku_c6_u_mode_diag[6], caller_sentinel_addr);
  record_check("stage1: caller stack sentinel intact after denied U store",
               caller_stack_sentinel == 0xC001CAFEu, caller_stack_sentinel, 0xC001CAFEu);

  // 11c. U store into own code region (cmd 9)
  const uintptr_t u_worker_addr = reinterpret_cast<uintptr_t>(&u_mode_probe_worker);
  volatile uint32_t *code_word = reinterpret_cast<volatile uint32_t *>(u_worker_addr);
  const uint32_t code_word_before = *code_word;
  g_c6_probe_ustore_code_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_code_insn_addr);
  const auto ustore_code_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      9 /* cmd=9 */);
  g_c6_probe_ustore_code_pc = 0;
  const uint32_t code_word_after = *code_word;
  record_check("stage1: U store into own code region denied (fault trapped)",
               ustore_code_res.error == 0 && ustore_code_res.value == 0xE00Au && shizuku_c6_u_mode_diag[10] == 1u,
               shizuku_c6_u_mode_diag[10], 1);
  record_check("stage1: U code store exact mcause is 7 (Store/AMO Access Fault)",
               shizuku_c6_u_mode_diag[4] == 7u, shizuku_c6_u_mode_diag[4], 7u);
  record_check("stage1: U code store exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_code_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_code_insn_addr));
  record_check("stage1: U code store exact mtval is probe worker code address",
               shizuku_c6_u_mode_diag[6] == u_worker_addr, shizuku_c6_u_mode_diag[6], u_worker_addr);
  record_check("stage1: U code word unchanged after denied U store",
               code_word_after == code_word_before, code_word_after, code_word_before);

  // 11d. U instruction fetch from U stack (cmd 10)
  // 期待アドレスは C++ の sp 推測で作らない。handler が frame (reserved0 = U の sp) から
  // mepc == U_sp - 16 かつ ra == jalr の戻り先を厳密に確かめて回収し、観測した U の sp と窓を診断変数へ残す。
  g_c6_probe_ufetch_usp = 0;
  g_c6_probe_ufetch_win_lo = 0;
  g_c6_probe_ufetch_win_hi = 0;
  g_c6_probe_ufetch_ra = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ufetch_insn_addr) + 4u;
  const auto ufetch_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      10 /* cmd=10 */);
  g_c6_probe_ufetch_ra = 0;
  const uintptr_t ufetch_usp = g_c6_probe_ufetch_usp;
  const uintptr_t ufetch_target = ufetch_usp - 16u;
  record_check("stage1: U instruction fetch from U stack denied (fault trapped)",
               ufetch_res.error == 0 && ufetch_res.value == 0xE00Bu && shizuku_c6_u_mode_diag[11] == 1u,
               shizuku_c6_u_mode_diag[11], 1);
  record_check("stage1: U fetch exact mcause is 1 (Instruction Access Fault)",
               shizuku_c6_u_mode_diag[4] == 1u, shizuku_c6_u_mode_diag[4], 1u);
  record_check("stage1: U fetch exact mepc is fetch target (U stack)",
               shizuku_c6_u_mode_diag[5] == ufetch_target, shizuku_c6_u_mode_diag[5], ufetch_target);
  record_check("stage1: U fetch exact mtval is fetch target (U stack)",
               shizuku_c6_u_mode_diag[6] == ufetch_target, shizuku_c6_u_mode_diag[6], ufetch_target);
  // フェッチ先は callee の窓の中 [win_hi - K, win_hi) にあり、U の入場 sp は実測した窓の上端と一致する。
  record_check("stage1: U fetch target lies inside the callee stack window [win_hi-K, win_hi)",
               ufetch_usp == stage1_callee_hi && g_c6_probe_ufetch_win_hi == ufetch_usp &&
                   g_c6_probe_ufetch_win_lo == ufetch_usp - shizuku::kStackWindowStep &&
                   ufetch_target >= g_c6_probe_ufetch_win_lo && ufetch_target < g_c6_probe_ufetch_win_hi,
               ufetch_target, g_c6_probe_ufetch_win_lo);

  // 11e. U csrr pmpcfg0 (0x3A0) (cmd 11)
  g_c6_probe_upmpcfg_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_upmpcfg_insn_addr);
  const auto upmpcfg_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      11 /* cmd=11 */);
  g_c6_probe_upmpcfg_pc = 0;
  record_check("stage1: U csrr pmpcfg0 denied as illegal instruction (trapped)",
               upmpcfg_res.error == 0 && upmpcfg_res.value == 0xE00Eu && shizuku_c6_u_mode_diag[12] == 1u,
               shizuku_c6_u_mode_diag[12], 1);
  record_check("stage1: U pmpcfg0 illegal exact mcause is 2",
               shizuku_c6_u_mode_diag[4] == 2u, shizuku_c6_u_mode_diag[4], 2u);
  record_check("stage1: U pmpcfg0 illegal exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_upmpcfg_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_upmpcfg_insn_addr));

  // 12. アプリ⇄ドライバ窓分離テスト (MMIO 窓と private data 窓の分離)
  // 12a. ドライバは MMIO 窓 (0x60000008) を正常に読める (親 PROBE 経由の中継)
  const auto drv_mmio_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      18 /* cmd=18: probe call driver read mmio */);
  record_check("stage1: driver reads MMIO successfully without fault",
               drv_mmio_res.error == 0 && shizuku_c6_u_mode_diag[13] == 0u,
               drv_mmio_res.error, 0);

  // 12b. アプリは MMIO に触れると PMP Load Access Fault (mcause 5)
  g_c6_probe_app_mmio_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_app_mmio_fault_insn_addr);
  const auto app_mmio_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      12 /* cmd=12: app read mmio */);
  g_c6_probe_app_mmio_fault_pc = 0;
  record_check("stage1: app access to MMIO denied by PMP (fault trapped)",
               app_mmio_res.error == 0 && app_mmio_res.value == 0xE010u && shizuku_c6_u_mode_diag[13] == 1u,
               shizuku_c6_u_mode_diag[13], 1);
  record_check("stage1: app MMIO fault exact mcause is 5 (Load Access Fault)",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);
  record_check("stage1: app MMIO fault exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_app_mmio_fault_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_app_mmio_fault_insn_addr));
  record_check("stage1: app MMIO fault exact mtval is MMIO target address",
               shizuku_c6_u_mode_diag[6] == target_mmio_addr, shizuku_c6_u_mode_diag[6], target_mmio_addr);

  // 12c. アプリはドライバの private data pool に触れると PMP Load Access Fault
  g_c6_probe_app_driver_data_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_app_driver_data_fault_insn_addr);
  const auto app_drv_data_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      13 /* cmd=13: app read driver data */);
  g_c6_probe_app_driver_data_fault_pc = 0;
  record_check("stage1: app access to driver private data denied by PMP (fault trapped)",
               app_drv_data_res.error == 0 && app_drv_data_res.value == 0xE011u && shizuku_c6_u_mode_diag[14] == 1u,
               shizuku_c6_u_mode_diag[14], 1);
  record_check("stage1: app driver data fault exact mcause is 5",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);

  // 12d. ドライバはアプリの private data pool に触れると PMP Load Access Fault (親 PROBE 経由の中継)
  g_c6_probe_driver_app_data_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_driver_app_data_fault_insn_addr);
  const auto drv_app_data_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      19 /* cmd=19: probe call driver read app data */);
  g_c6_probe_driver_app_data_fault_pc = 0;
  record_check("stage1: driver access to app private data denied by PMP (fault trapped)",
               drv_app_data_res.error == 0 && drv_app_data_res.value == 0xE012u && shizuku_c6_u_mode_diag[15] == 1u,
               shizuku_c6_u_mode_diag[15], 1);
  record_check("stage1: driver app data fault exact mcause is 5",
               shizuku_c6_u_mode_diag[4] == 5u, shizuku_c6_u_mode_diag[4], 5u);

  // 13. M-mode PMA 境界 probe (段1)
#if defined(__riscv)
  const uintptr_t iram_stub_addr = ARCH::return_stub();
  volatile uint32_t *iram_word = reinterpret_cast<volatile uint32_t *>(iram_stub_addr);
  const uint32_t iram_word_read = *iram_word;
  const uint32_t iram_word_reread = *iram_word;
  record_check("stage1: M-mode lw from IRAM text word returns stable non-zero value (positive control)",
               iram_word_read != 0 && iram_word_read == iram_word_reread, iram_word_read, iram_word_reread);

  g_c6_probe_mstore_iram_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_mstore_iram_insn_addr);
  const uintptr_t mstore_res = shizuku_c6_m_store_probe(iram_stub_addr, iram_word_read);
  g_c6_probe_mstore_iram_pc = 0;
  record_check("stage1: M-mode store to IRAM text denied by PMA (fault trapped)",
               mstore_res == 0xE00Cu && shizuku_c6_m_pma_diag[0] == 1u,
               shizuku_c6_m_pma_diag[0], 1);
  record_check("stage1: M-mode IRAM text store exact mcause is 7 (Store/AMO Access Fault)",
               shizuku_c6_u_mode_diag[4] == 7u, shizuku_c6_u_mode_diag[4], 7u);
  record_check("stage1: M-mode IRAM text store exact mepc is probe insn",
               shizuku_c6_u_mode_diag[5] == reinterpret_cast<uintptr_t>(&c6_stage1_probe_mstore_iram_insn_addr),
               shizuku_c6_u_mode_diag[5], reinterpret_cast<uintptr_t>(&c6_stage1_probe_mstore_iram_insn_addr));
  record_check("stage1: M-mode IRAM text store exact mtval is IRAM target address",
               shizuku_c6_u_mode_diag[6] == iram_stub_addr, shizuku_c6_u_mode_diag[6], iram_stub_addr);
  record_check("stage1: IRAM text word unchanged after denied M-mode store",
               *iram_word == iram_word_read, *iram_word, iram_word_read);

  static volatile uint32_t m_mode_dram_word;
  m_mode_dram_word = 0xD0A1C0DEu;
  const uint32_t m_mode_dram_read = m_mode_dram_word;
  record_check("stage1: M-mode DRAM volatile store+load roundtrip matches (positive control)",
               m_mode_dram_read == 0xD0A1C0DEu, m_mode_dram_read, 0xD0A1C0DEu);

  static volatile uint32_t m_mode_dram_code[2] = {0x00008067u, 0x00008067u}; // ret; ret (DRAM, X 無し)
  const uintptr_t mfetch_target = reinterpret_cast<uintptr_t>(m_mode_dram_code);
  g_c6_probe_mfetch_target = mfetch_target;
  const uintptr_t mfetch_res = shizuku_c6_m_fetch_probe(mfetch_target);
  g_c6_probe_mfetch_target = 0;
  record_check("stage1: M-mode instruction fetch from DRAM denied by PMA (fault trapped)",
               mfetch_res == 0xE00Du && shizuku_c6_m_pma_diag[1] == 1u,
               shizuku_c6_m_pma_diag[1], 1);
  record_check("stage1: M-mode DRAM fetch exact mcause is 1 (Instruction Access Fault)",
               shizuku_c6_u_mode_diag[4] == 1u, shizuku_c6_u_mode_diag[4], 1u);
  record_check("stage1: M-mode DRAM fetch exact mepc is DRAM fetch target",
               shizuku_c6_u_mode_diag[5] == mfetch_target, shizuku_c6_u_mode_diag[5], mfetch_target);
  record_check("stage1: M-mode DRAM fetch exact mtval is DRAM fetch target",
               shizuku_c6_u_mode_diag[6] == mfetch_target, shizuku_c6_u_mode_diag[6], mfetch_target);

  // 14. U→U method call 連続 2 回の検証 (1回目と2回目を別々に assert)
  const auto u2u_res1 = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      14 /* cmd=14: U->U call test 1st */);
  record_check("stage1: U-to-U call 1st iteration returned 0x42",
               u2u_res1.error == 0 && u2u_res1.value == 0x42u,
               u2u_res1.value, 0x42u);

  const auto u2u_res2 = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      15 /* cmd=15: U->U call test 2nd */);
  record_check("stage1: U-to-U call 2nd iteration returned 0x42",
               u2u_res2.error == 0 && u2u_res2.value == 0x42u,
               u2u_res2.value, 0x42u);

  time_bench();
  u_cost_bench();

  // 15. 2回目の後の mscratch 健全性確認、および U callee 窓アクセス fault、caller 自窓復帰の検証
  // 実行前に diag[15] (および fault diag 4, 6) を 0 に初期化
  shizuku_c6_u_mode_diag[15] = 0;
  shizuku_c6_u_mode_diag[4] = 0;
  shizuku_c6_u_mode_diag[6] = 0;

  g_c6_probe_driver_app_data_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_driver_app_data_fault_insn_addr);
  const auto u2u_res3 = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      16 /* cmd=16: U->U fault test */);
  g_c6_probe_driver_app_data_fault_pc = 0;

  // 2回目の後に 3回目の trap が成功したこと (mscratch の健全性)
  record_check("stage1: 3rd trap after 2 consecutive U-to-U calls succeeded (mscratch sound)",
               u2u_res3.error == 0 && u2u_res3.value == 0xE012u,
               u2u_res3.value, 0xE012u);

  // callee がアクセスした直後に fault した (mcause=5, mtval が caller 窓アドレス) ことを assert
  const uintptr_t caller_window_addr = reinterpret_cast<uintptr_t>(u_mode_stage1_data_pool);
  record_check("stage1: U callee access to caller window caused fault trapped (diag[15] == 1)",
               shizuku_c6_u_mode_diag[15] == 1u,
               shizuku_c6_u_mode_diag[15], 1u);
  record_check("stage1: U callee fault exact mcause is 5 (Load Access Fault)",
               shizuku_c6_u_mode_diag[4] == 5u,
               shizuku_c6_u_mode_diag[4], 5u);
  record_check("stage1: U callee fault exact mtval matches caller data pool address",
               shizuku_c6_u_mode_diag[6] == caller_window_addr,
               shizuku_c6_u_mode_diag[6], caller_window_addr);

  // caller 復帰後の自窓アクセス健全性
  record_check("stage1: caller restored its own data window successfully",
               data_pool_words[4] == 0xBEEFCAFEu,
               data_pool_words[4], 0xBEEFCAFEu);

  // 16. U→U 通常 return レジスタ漏洩試験 (Task 2)
  // cmd 26: PROBE が DRIVER (cmd 4) を呼び、DRIVER が全レジスタを既知パターンで汚して通常 return。
  // caller が戻り直後の全レジスタ (a0-a7, t0-t6, s0-s11, ra) をキャプチャ。
  // 事前に capture 領域 (word 16..43) を 0xFF で汚しておく。
  for (size_t i = 16; i < 44; ++i) data_pool_words[i] = 0xFFFFFFFFu;
  const auto leak_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      26 /* cmd=26: leak test */);

  // (1) a0/a1 は返り値 (a0=error=0, a1=value=0x42。カーネルの exit は a0 に error、a1 に value を載せる)
  const uintptr_t cap_a0 = data_pool_words[16];
  const uintptr_t cap_a1 = data_pool_words[17];
  record_check("stage1: U-to-U return error/value in a0/a1 preserved (a0=0 error, a1=0x42 value)",
               leak_res.error == 0 && cap_a0 == 0u && cap_a1 == 0x42u,
               cap_a1, 0x42u);

  // (2) 他の全レジスタ (ra, t0-t6, a2-a7, s0-s11) が 0
  bool other_regs_zero = true;
  uintptr_t non_zero_val = 0;
  for (size_t i = 18; i < 44; ++i) {
    if (data_pool_words[i] != 0) {
      other_regs_zero = false;
      non_zero_val = data_pool_words[i];
      break;
    }
  }
  record_check("stage1: U-to-U return scrubbed all caller-visible registers (ra, t0-t6, a2-a7, s0-s11 zero)",
               other_regs_zero, non_zero_val, 0);

  // (3) t0 が kernel 領域アドレス (kernel stack 範囲・trusted stack cursor 値) でない
  const uintptr_t cap_t0 = data_pool_words[24]; // capture[8]: t0
  const uintptr_t kstack_begin = reinterpret_cast<uintptr_t>(shizuku_c6_kernel_stack);
  const uintptr_t kstack_end = kstack_begin + sizeof(shizuku_c6_kernel_stack);
  const bool t0_leaks_kstack = (cap_t0 >= kstack_begin && cap_t0 <= kstack_end);
  record_check("stage1: U-to-U return t0 does not leak kernel stack address",
               !t0_leaks_kstack && cap_t0 == 0, cap_t0, 0);

  // 段 C-1: スタック窓の契約検証 (再入・伸長・不可視・隔離)
  // (a) 再入: A→A (PROBE が自分の method を呼ぶ)
  const auto reentrant_a_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      27 /* cmd=27: reentrant A-to-A */,
      0 /* depth=0 */);
  record_check("stage1: reentrant A-to-A keeps each activation stack intact",
               reentrant_a_res.error == 0 && reentrant_a_res.value == 0,
               reentrant_a_res.error == 0 ? reentrant_a_res.value : reentrant_a_res.error, 0);

  // (a) 再入: A→B→A (PROBE → DRIVER → PROBE 戻り呼出し)
  const auto reentrant_aba_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      28 /* cmd=28: reentrant A-to-B-to-A */,
      0 /* depth=0 */);
  record_check("stage1: reentrant A-to-B-to-A keeps each activation stack intact",
               reentrant_aba_res.error == 0 && reentrant_aba_res.value == 0,
               reentrant_aba_res.error == 0 ? reentrant_aba_res.value : reentrant_aba_res.error, 0);

  // (b) 窓伸長: callee が窓の下 K を超えて (-512) へ書き正常に戻る
  const uint32_t extend_cnt_before = shizuku_c6_stack_extend_count;
  const auto extend_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      29 /* cmd=29: extend below K */);
  const uint32_t extend_cnt_after = shizuku_c6_stack_extend_count;
  record_check("stage1: callee stack window extends below K and returns normally",
               extend_res.error == 0 && extend_res.value == 0 && extend_cnt_after > extend_cnt_before,
               extend_cnt_after, extend_cnt_before + 1);

  // (b) 窓伸長: thread の stack_lo を越える書込みは genuine overflow fault になる
  g_c6_probe_below_stack_lo_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_below_stack_lo_insn_addr);
  const auto overflow_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      30 /* cmd=30: write below thread stack_lo */);
  g_c6_probe_below_stack_lo_pc = 0;
  record_check("stage1: write below thread stack_lo faults (genuine overflow)",
               overflow_res.error == 0 && overflow_res.value == 0xE00Fu && shizuku_c6_stack_overflow_fault_count > 0,
               overflow_res.value, 0xE00Fu);

  // (c) 残り値の不可視: callee が窓全体にパターンを書いて戻った後、base が [sp-256, sp) 全語 0 を確認
  const auto residue_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE,
      METHOD_STAGE1_PROBE,
      31 /* cmd=31: callee stack residue invisible */);
  record_check("stage1: callee stack residue invisible to caller (window zeroed on return)",
               residue_res.error == 0 && residue_res.value == 0,
               residue_res.value, 0);

  // (e) caller 枠不可視: callee が自分の窓の上端 (>= window top) を読む/書くと access fault
  // 先の試験が立てたカウンタを流用せず、ここで caller 枠への読み (cmd 5)・書き (cmd 8) を再発行し、
  // それぞれの fault カウンタが 1 ずつ増えたことを見る (窓の上端以上は常に fault)。
  const uint32_t e_load_before = shizuku_c6_u_mode_diag[7];
  const uint32_t e_store_before = shizuku_c6_u_mode_diag[9];
  g_c6_probe_caller_stack_fault_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_caller_stack_fault_insn_addr);
  const auto e_load_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, 5 /* cmd=5 */);
  g_c6_probe_ustore_caller_pc = reinterpret_cast<uintptr_t>(&c6_stage1_probe_ustore_caller_insn_addr);
  const auto e_store_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CALL_METHOD),
      OBJECT_STAGE1_PROBE, METHOD_STAGE1_PROBE, 8 /* cmd=8 */);
  g_c6_probe_ustore_caller_pc = 0;
  record_check("stage1: callee cannot access caller frame (>= window top)",
               e_load_res.error == 0 && e_load_res.value == 0xCAFEBABEu &&
               e_store_res.error == 0 && e_store_res.value == 0xE009u &&
               shizuku_c6_u_mode_diag[7] == e_load_before + 1u &&
               shizuku_c6_u_mode_diag[9] == e_store_before + 1u,
               (shizuku_c6_u_mode_diag[7] - e_load_before) + (shizuku_c6_u_mode_diag[9] - e_store_before), 2);
#endif

  BOARD::diag_printf("[C6_STAGE1] stage 1 verification complete: passed=%lu failed=%lu\n",
                     (unsigned long)passed, (unsigned long)failed);
}

} // namespace shizuku::selftest
