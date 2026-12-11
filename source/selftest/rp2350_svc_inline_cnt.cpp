// ===========================================================================
//  RP2350 (ARMv8-M): P->P, U->P and U->U IPC cycle breakdown (API 4 & 33)
// ===========================================================================
//  --config=svc_inline_cnt measures the common handler window for all three
//  modes. The P caller also timestamps both thread-side boundaries.

#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"
#include "shizuku/svc_direct.hpp"
#include "shizuku/u_cost_sram_window.hpp"

#include <cstddef>
#include <cstdint>

#ifndef SHIZUKU_RP2350_SVC_INLINE_LOOP
#define SHIZUKU_RP2350_SVC_INLINE_LOOP 0
#endif

#if (SHIZUKU_RP2350_SVC_INLINE_CNT || SHIZUKU_RP2350_SVC_INLINE_LOOP) && defined(__ARM_ARCH_8M_MAIN__)

#if SHIZUKU_RP2350_SVC_INLINE_CNT
extern "C" {
__attribute__((used)) volatile shizuku_svc_inline_cnt_record_t shizuku_rp2350_svc_inline_cnt_record = {
    .magic = shizuku::svc_inline_cnt::kMagic,
    .version = shizuku::svc_inline_cnt::kVersion,
    .rounds = shizuku::svc_inline_cnt::kRounds,
    .storage_bytes = static_cast<uint32_t>(shizuku::svc_inline_cnt::kTotalStaticStorageBytes),
    .conditions = {},
};

shizuku::svc_inline_cnt::workspace_t g_svc_inline_cnt_workspace = {};
} // extern "C"
#endif

extern uint8_t u_cost_p_data_pool[256];
extern uint8_t u_cost_c_data_pool[256];

namespace shizuku::selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;
using namespace shizuku::svc_inline_cnt;

constexpr uintptr_t OBJECT_INLINE_PARENT = object_id::cost_parent;
constexpr uintptr_t OBJECT_INLINE_CHILD = object_id::cost_child;
constexpr uintptr_t OBJECT_INLINE_U_PARENT = object_id::cost_u_parent;
constexpr uintptr_t OBJECT_INLINE_U_CHILD = object_id::cost_u_child;
constexpr uintptr_t METHOD_MAIN = 0;
constexpr uintptr_t kApi2 = static_cast<uintptr_t>(object_api::EXIT_METHOD);
constexpr uintptr_t kApi4 = static_cast<uintptr_t>(object_api::CALL_METHOD);
constexpr uintptr_t kApi33 = static_cast<uintptr_t>(object_api::CALL_METHOD_DESCRIPTOR);
constexpr uintptr_t kApiCreateDesc = static_cast<uintptr_t>(object_api::CREATE_METHOD_DESCRIPTOR);
constexpr uintptr_t kOk = static_cast<uintptr_t>(object_error::OK);
constexpr uintptr_t kSampleArg = 41u;
constexpr uintptr_t kSampleReply = 42u;
constexpr uint32_t kControlUnset = UINT32_MAX;
constexpr size_t kWindowCount = kExitResumeWindow + 1u;

enum mode_index : size_t { kPP, kUP, kUU, kModeCount };
constexpr size_t kApisPerMode = 2;
constexpr size_t kConditionCount = kModeCount * kApisPerMode;
#if SHIZUKU_RP2350_SVC_INLINE_CNT
static_assert(sizeof(record_t::conditions) / sizeof(api_record_t) == kConditionCount);
#endif

// Commands and u_cost_p_data_pool slots for inline_cnt_loop_parent_worker.
constexpr uintptr_t kCmdCreateDescriptor = 1u;
constexpr uintptr_t kCmdSingleApi4 = 2u;
constexpr uintptr_t kCmdSingleApi33 = 3u;
constexpr uintptr_t kCmdEmptyApi4 = 4u;
constexpr uintptr_t kCmdCallApi4 = 5u;
constexpr uintptr_t kCmdEmptyApi33 = 6u;
constexpr uintptr_t kCmdCallApi33 = 7u;

constexpr size_t kSlotChild = 0u;
constexpr size_t kSlotDesc = 1u;
constexpr size_t kSlotRounds = 2u;
constexpr size_t kSlotSingle4Val = 4u;
constexpr size_t kSlotSingle4Err = 5u;
constexpr size_t kSlotSingle33Val = 6u;
constexpr size_t kSlotSingle33Err = 7u;
constexpr size_t kSlotLoopVal = 8u;
constexpr size_t kSlotLoopErr = 9u;
constexpr size_t kSlotLoopRounds = 10u;
constexpr size_t kSlotLoopCtrlBefore = 11u;
constexpr size_t kSlotLoopCtrlAfter = 12u;

volatile bool g_inline_cnt_done = false;
volatile bool g_inline_cnt_setup_ok = false;

SHIZUKU_HOT uintptr_t inline_cnt_leaf(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  return arg + 1u;
}

#define SHIZUKU_INLINE_CNT_U_CODE \
  __attribute__((section(".time_critical.svc_inline_cnt_u"), used, noinline, no_reorder))

extern "C" {
void inline_cnt_u_code_begin();
void inline_cnt_u_code_end_pad();
extern const char inline_cnt_u_code_end[];
extern unsigned char inline_cnt_stub_pool_begin[];
extern unsigned char inline_cnt_stub_pool_end[];
}

SHIZUKU_INLINE_CNT_U_CODE __attribute__((naked, aligned(32))) void inline_cnt_u_code_begin() {
  asm volatile(".syntax unified\n.thumb\nnop\n");
}

SHIZUKU_INLINE_CNT_U_CODE __attribute__((naked)) uintptr_t inline_cnt_u_child_worker(
    uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  asm volatile(
      ".syntax unified\n"
      ".thumb\n"
      "adds r0, r0, #1\n"
      "bx   lr\n");
}

template <bool Empty, bool Descriptor>
[[gnu::always_inline]] inline void run_loop_body_impl(
    uintptr_t rounds, uintptr_t target, uintptr_t &out_value, uintptr_t &out_error) {
  using shizuku::armv8m_abi::syscall;
  constexpr uintptr_t number = Descriptor ? kApi33 : kApi4;
  uintptr_t value = 0;
  uintptr_t error = 0;
  for (uintptr_t i = 0; i < rounds; ++i) {
    if constexpr (Empty) {
      ++value;
      asm volatile("" : "+r"(value), "+r"(error) : "r"(number), "r"(target) : "memory");
    } else {
      const auto res = Descriptor
          ? syscall(number, target, value)
          : syscall(number, target, 0, value);
      value = res.value;
      error |= res.error;
    }
  }
  out_value = value;
  out_error = error;
}

SHIZUKU_INLINE_CNT_U_CODE void inline_cnt_loop_empty_api4(
    uintptr_t rounds, uintptr_t target, uintptr_t &out_value, uintptr_t &out_error) {
  run_loop_body_impl<true, false>(rounds, target, out_value, out_error);
}

SHIZUKU_INLINE_CNT_U_CODE void inline_cnt_loop_call_api4(
    uintptr_t rounds, uintptr_t target, uintptr_t &out_value, uintptr_t &out_error) {
  run_loop_body_impl<false, false>(rounds, target, out_value, out_error);
}

SHIZUKU_INLINE_CNT_U_CODE void inline_cnt_loop_empty_api33(
    uintptr_t rounds, uintptr_t target, uintptr_t &out_value, uintptr_t &out_error) {
  run_loop_body_impl<true, true>(rounds, target, out_value, out_error);
}

SHIZUKU_INLINE_CNT_U_CODE void inline_cnt_loop_call_api33(
    uintptr_t rounds, uintptr_t target, uintptr_t &out_value, uintptr_t &out_error) {
  run_loop_body_impl<false, true>(rounds, target, out_value, out_error);
}

SHIZUKU_INLINE_CNT_U_CODE uintptr_t inline_cnt_loop_parent_worker(
    uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t) {
  using shizuku::armv8m_abi::syscall;
  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  const uintptr_t child = data[kSlotChild];
  if (cmd == kCmdCreateDescriptor) {
    const auto res = syscall(kApiCreateDesc, child);
    data[kSlotDesc] = res.value;
    return res.error;
  }
  if (cmd == kCmdSingleApi4) {
    const auto res = syscall(kApi4, child, 0, kSampleArg);
    data[kSlotSingle4Val] = res.value;
    data[kSlotSingle4Err] = res.error;
    return 1u;
  }
  if (cmd == kCmdSingleApi33) {
    const auto res = syscall(kApi33, data[kSlotDesc], kSampleArg);
    data[kSlotSingle33Val] = res.value;
    data[kSlotSingle33Err] = res.error;
    return 1u;
  }
  if (cmd < kCmdEmptyApi4 || cmd > kCmdCallApi33) return 0u;

  uint32_t ctrl_before = 0;
  asm volatile("mrs %0, control" : "=r"(ctrl_before));
  const uintptr_t rounds = data[kSlotRounds];
  const uintptr_t desc = data[kSlotDesc];
  uintptr_t val = 0;
  uintptr_t err = 0;
  if (cmd == kCmdEmptyApi4) {
    inline_cnt_loop_empty_api4(rounds, child, val, err);
  } else if (cmd == kCmdCallApi4) {
    inline_cnt_loop_call_api4(rounds, child, val, err);
  } else if (cmd == kCmdEmptyApi33) {
    inline_cnt_loop_empty_api33(rounds, desc, val, err);
  } else {
    inline_cnt_loop_call_api33(rounds, desc, val, err);
  }
  uint32_t ctrl_after = 0;
  asm volatile("mrs %0, control" : "=r"(ctrl_after));
  data[kSlotLoopVal] = val;
  data[kSlotLoopErr] = err;
  data[kSlotLoopRounds] = rounds;
  data[kSlotLoopCtrlBefore] = ctrl_before;
  data[kSlotLoopCtrlAfter] = ctrl_after;
  return rounds;
}

#if !SHIZUKU_RP2350_SVC_INLINE_CNT
SHIZUKU_INLINE_CNT_U_CODE __attribute__((naked)) uintptr_t inline_cnt_u_priv_probe(
    uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  asm volatile(
      ".syntax unified\n"
      ".thumb\n"
      "mrs r0, control\n"
      "bx  lr\n");
}
#endif

SHIZUKU_INLINE_CNT_U_CODE __attribute__((naked)) void inline_cnt_stub_pool_holder() {
  asm volatile(
      ".syntax unified\n.thumb\n"
      ".ltorg\n"
      ".balign 32\n"
      ".global inline_cnt_stub_pool_begin\n"
      "inline_cnt_stub_pool_begin:\n"
      ".space 512, 0\n"
      ".global inline_cnt_stub_pool_end\n"
      "inline_cnt_stub_pool_end:\n");
}

SHIZUKU_INLINE_CNT_U_CODE __attribute__((naked)) void inline_cnt_u_code_end_pad() {
  asm volatile(".ltorg\n.balign 32\n.global inline_cnt_u_code_end\ninline_cnt_u_code_end:\n");
}

void record_check(const char *name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    ++passed;
  } else {
    ++failed;
    record_fail(name, got, want);
  }
  BOARD::diag_printf("[INLINE-CNT] %s %s (got=%lu want=%lu)\n",
                     ok ? "PASS" : "FAIL", name, got, want);
  if constexpr (requires { BOARD::diag_drain(); }) BOARD::diag_drain();
}

} // namespace

#if SHIZUKU_RP2350_SVC_INLINE_CNT

namespace {

extern "C" __attribute__((naked, used)) void shizuku_svc_inline_cnt_call_entry() {
  asm volatile(
      ".syntax unified\n"
      ".thumb\n"
      "ldr r1, .Licnt_cyccnt\n"
      "ldr r1, [r1]\n"
      "ldr r2, .Licnt_scratch\n"
      "str r1, [r2, #20]\n"
      "sub sp, sp, #8\n"
      "str r12, [sp]\n"
      "mov r12, lr\n"
      "adr.w lr, .Licnt_return_stub + 1\n"
      "bx r12\n"
      ".balign 2\n"
      ".Licnt_return_stub:\n"
      "mov r2, r0\n"
      "mrs r3, control\n"
      "tst r3, #4\n"
      "beq .Licnt_no_fp\n"
      "movs r3, #0\n"
      "vmov s0, r3\n"  "vmov s1, r3\n"
      "vmov s2, r3\n"  "vmov s3, r3\n"
      "vmov s4, r3\n"  "vmov s5, r3\n"
      "vmov s6, r3\n"  "vmov s7, r3\n"
      "vmov s8, r3\n"  "vmov s9, r3\n"
      "vmov s10, r3\n" "vmov s11, r3\n"
      "vmov s12, r3\n" "vmov s13, r3\n"
      "vmov s14, r3\n" "vmov s15, r3\n"
      "vmsr fpscr, r3\n"
      ".Licnt_no_fp:\n"
      "mov r3, sp\n"
      "bic r3, r3, #31\n"
      "mov sp, r3\n"
      "sub sp, sp, #96\n"
      "movs r1, #1\n"
      "movw r12, #0xA55A\n"
      "ldr r0, .Licnt_cyccnt\n"
      "ldr r0, [r0]\n"
      "ldr lr, .Licnt_scratch\n"
      "str r0, [lr, #24]\n"
      "movs r3, #0\n"
      "movs r0, #2\n"
      "svc 0\n"
      "ldr r2, .Licnt_failed\n"
      "bx r2\n"
      ".balign 4\n"
      ".Licnt_cyccnt:\n"
      ".word 0xE0001004\n"
      ".Licnt_scratch:\n"
      ".word g_svc_inline_cnt_scratch\n"
      ".Licnt_failed:\n"
      ".word shizuku_return_stub_failed\n"
      ".ltorg\n"
  );
}

[[gnu::always_inline]] inline shizuku::armv8m_abi::result inline_cnt_syscall(
    uintptr_t number, uintptr_t a1, uintptr_t a2, uintptr_t a3) {
  register uintptr_t r0 asm("r0") = number;
  register uintptr_t r1 asm("r1") = a1;
  register uintptr_t r2 asm("r2") = a2;
  register uintptr_t r3 asm("r3") = a3;
  register uintptr_t r12 asm("r12") = 0;
  asm volatile(
      "mov r4, sp\n"
      "mov r6, r7\n"
      "mrs r5, control\n"
      "tst r5, #4\n"
      "beq .Licnt_no_fp_save_%=\n"
      "vpush {s16-s31}\n"
      ".Licnt_no_fp_save_%=:\n"
      "mov lr, sp\n"
      "bic lr, lr, #31\n"
      "sub lr, lr, %[trap_frame]\n"
      "mov sp, lr\n"
      "str r4, [sp, #0]\n"
      "str r5, [sp, #4]\n"
      "str r6, [sp, #12]\n"
      "tst r5, #4\n"
      "beq .Licnt_no_fp_clear_%=\n"
      "movs r4, #0\n"
      "vmov s0, r4\n"  "vmov s1, r4\n"
      "vmov s2, r4\n"  "vmov s3, r4\n"
      "vmov s4, r4\n"  "vmov s5, r4\n"
      "vmov s6, r4\n"  "vmov s7, r4\n"
      "vmov s8, r4\n"  "vmov s9, r4\n"
      "vmov s10, r4\n" "vmov s11, r4\n"
      "vmov s12, r4\n" "vmov s13, r4\n"
      "vmov s14, r4\n" "vmov s15, r4\n"
      "vmov s16, r4\n" "vmov s17, r4\n"
      "vmov s18, r4\n" "vmov s19, r4\n"
      "vmov s20, r4\n" "vmov s21, r4\n"
      "vmov s22, r4\n" "vmov s23, r4\n"
      "vmov s24, r4\n" "vmov s25, r4\n"
      "vmov s26, r4\n" "vmov s27, r4\n"
      "vmov s28, r4\n" "vmov s29, r4\n"
      "vmov s30, r4\n" "vmov s31, r4\n"
      "vmsr fpscr, r4\n"
      ".Licnt_no_fp_clear_%=:\n"
      "movs r4, #0\n"
      "movs r6, #0\n"
      "movs r7, #0\n"
      "mov r8, r4\n"
      "mov r9, r4\n"
      "mov r10, r4\n"
      "mov r11, r4\n"
      "mov lr, r4\n"
      "ldr r4, =0xE0001004\n"
      "ldr r5, =g_svc_inline_cnt_scratch\n"
      "ldr r4, [r4]\n"
      "str r4, [r5, #4]\n"
      "movs r4, #0\n"
      "movs r5, #0\n"
      "svc 0\n"
      "ldr r4, =0xE0001004\n"
      "ldr r4, [r4]\n"
      "ldr r5, =g_svc_inline_cnt_scratch\n"
      "str r4, [r5, #40]\n"
      "ldr r2, [sp, #0]\n"
      "ldr r3, [sp, #4]\n"
      "ldr r7, [sp, #12]\n"
      "tst r3, #4\n"
      "beq .Licnt_no_fp_restore_%=\n"
      "sub r12, r2, #64\n"
      "mov sp, r12\n"
      "vpop {s16-s31}\n"
      "b .Licnt_done_%=\n"
      ".Licnt_no_fp_restore_%=:\n"
      "mov sp, r2\n"
      ".Licnt_done_%=:\n"
      : "+r"(r0), "+r"(r1), "+r"(r2), "+r"(r3), "+r"(r12)
      : [trap_frame] "i" (shizuku::armv8m_abi::trap_frame_bytes)
      : "r4", "r5", "r6", "r8", "r9", "r10", "r11", "lr",
        "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7",
        "s8", "s9", "s10", "s11", "s12", "s13", "s14", "s15",
        "vfpcc", "cc", "memory");
  return {r0, r1};
}

SHIZUKU_HOT __attribute__((noinline)) shizuku::armv8m_abi::result op_call_api4(uintptr_t arg) {
  return inline_cnt_syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                            OBJECT_INLINE_CHILD, METHOD_MAIN, arg);
}

SHIZUKU_HOT __attribute__((noinline)) shizuku::armv8m_abi::result op_call_api33(uintptr_t desc_idx,
                                                                              uintptr_t arg) {
  return inline_cnt_syscall(static_cast<uintptr_t>(object_api::CALL_METHOD_DESCRIPTOR),
                            desc_idx, arg, 0);
}

struct measurement_target {
  uint32_t parent;
  uint32_t child;
  uint32_t api;
  bool u_caller;
  bool u_callee;
};

void arm_sample(const measurement_target &target) {
  auto &s = g_svc_inline_cnt_scratch;
  s.phase = kDisarmed;
  s.expected_parent = target.parent;
  s.expected_child = target.child;
  s.expected_api = target.api;
  s.call_control = kControlUnset;
  s.exit_control = kControlUnset;
  s.svc_entry = 0;
  s.t0 = 0;
  s.t1_call = 0;
  s.t2_in = 0;
  s.t2_out = 0;
  s.t3 = 0;
  s.t4 = 0;
  s.t1_exit = 0;
  s.t5_in = 0;
  s.t5_out = 0;
  s.t6 = 0;
  s.active_window = 0;
  for (auto &window : s.windows) {
    window.cycles = 0;
    window.writes = 0;
    window.dsb = 0;
  }
  s.batch_direct_calls = 0;
  s.generic_hits = 0;
  s.batch_privilege_ok = 1u;
  s.expected_u_caller = target.u_caller ? 1u : 0u;
  s.expected_u_callee = target.u_callee ? 1u : 0u;
  s.phase = kArmed;
}

void arm_batch(const measurement_target &target) {
  auto &s = g_svc_inline_cnt_scratch;
  s.phase = kDisarmed;
  s.expected_parent = target.parent;
  s.expected_child = target.child;
  s.expected_api = target.api;
  s.call_control = kControlUnset;
  s.exit_control = kControlUnset;
  s.active_window = 0;
  for (auto &window : s.windows) {
    window.cycles = 0;
    window.writes = 0;
    window.dsb = 0;
  }
  s.batch_direct_calls = 0;
  s.generic_hits = 0;
  s.batch_privilege_ok = 1u;
  s.expected_u_caller = target.u_caller ? 1u : 0u;
  s.expected_u_callee = target.u_callee ? 1u : 0u;
  s.phase = kBatchArmed;
}

scratch_t stop_and_snapshot() {
  auto &s = g_svc_inline_cnt_scratch;
  const uint32_t phase = s.phase;
  s.phase = kDisarmed;
  scratch_t snap{
      .svc_entry = s.svc_entry,
      .t0 = s.t0,
      .t1_call = s.t1_call,
      .t2_in = s.t2_in,
      .t2_out = s.t2_out,
      .t3 = s.t3,
      .t4 = s.t4,
      .t1_exit = s.t1_exit,
      .t5_in = s.t5_in,
      .t5_out = s.t5_out,
      .t6 = s.t6,
      .expected_parent = s.expected_parent,
      .expected_child = s.expected_child,
      .expected_api = s.expected_api,
      .phase = phase,
      .call_control = s.call_control,
      .exit_control = s.exit_control,
      .windows = {},
      .active_window = s.active_window,
      .batch_direct_calls = s.batch_direct_calls,
      .generic_hits = s.generic_hits,
      .batch_privilege_ok = s.batch_privilege_ok,
      .expected_u_caller = s.expected_u_caller,
      .expected_u_callee = s.expected_u_callee,
  };
  for (size_t i = 0; i < kWindowCount; ++i) {
    snap.windows[i] = {s.windows[i].cycles, s.windows[i].writes, s.windows[i].dsb};
  }
  return snap;
}

scratch_t stop_batch() {
  auto &s = g_svc_inline_cnt_scratch;
  const uint32_t phase = s.phase;
  s.phase = kDisarmed;
  scratch_t snap{};
  snap.phase = phase;
  snap.active_window = s.active_window;
  snap.batch_direct_calls = s.batch_direct_calls;
  snap.generic_hits = s.generic_hits;
  snap.batch_privilege_ok = s.batch_privilege_ok;
  for (size_t i = 0; i < kWindowCount; ++i) {
    snap.windows[i] = {s.windows[i].cycles, s.windows[i].writes, s.windows[i].dsb};
  }
  return snap;
}

bool interval_available(const measurement_target &target, size_t index) {
  if (target.u_caller && (index == kT0ToT1 || index == kT5OutToT6 ||
                          index == kFullRoundtrip)) return false;
  if (target.u_callee && (index == kT3ToT4 || index == kT4ToT1Exit)) return false;
  return true;
}

// Consecutive-call periods. Each block runs back-to-back rounds with only the loop between
// two calls: arm_sample, call, stop_and_snapshot, and a store of t1_call and a validity flag.
// Block 0 is warm-up. The block is reduced after its last call, so the extraction and the
// histogram work stay out of the periods. The loop body is the same for every condition, so
// period(t1_call[i+1] - t1_call[i]) = call + return + loop term. For U conditions call() also
// holds the controller's outer call_parent SVC, which P conditions do not; only P's
// period - measured_rtt(t0->t6) is a loop term that can be read off the report.
template <typename CallFn>
void measure_periods(const measurement_target &target, CallFn &call, uint32_t &periods) {
  uint32_t t1[kPeriodBlockLen];
  bool good[kPeriodBlockLen];
  uint32_t warm_min = UINT32_MAX;
  periods = 0;
  for (uint32_t b = 0; b < kPeriodBlocks; ++b) {
    for (uint32_t j = 0; j < kPeriodBlockLen; ++j) {
      arm_sample(target);
      const bool call_ok = call();
      const scratch_t snap = stop_and_snapshot();
      good[j] = call_ok && snap.phase == kExitCaptured && snap.generic_hits == 0u &&
                snap.call_control != kControlUnset && snap.exit_control != kControlUnset &&
                (snap.call_control & 1u) == target.u_caller &&
                (snap.exit_control & 1u) == target.u_callee;
      t1[j] = snap.t1_call;
    }
    if (b == 0) {
      collect_block_periods(t1, good, [&](uint32_t period) {
        if (period < warm_min) warm_min = period;
      });
    } else {
      periods += collect_block_periods(t1, good, [](uint32_t period) {
        hist_record(g_svc_inline_cnt_workspace.hists[0], period);
      });
    }
    if (b == 0) {
      hist_init(g_svc_inline_cnt_workspace.hists[0],
                warm_min == UINT32_MAX ? 0u : warm_min);
    }
  }
}

template <typename CallFn>
void measure_api(const measurement_target &target, CallFn call, volatile api_record_t &out) {
  uint32_t warm_min[kPeriod];
  for (auto &value : warm_min) value = UINT32_MAX;

  uint32_t deltas[kIntervalCount] = {};
  uint32_t valid = 0, direct = 0, privilege = 0;
  uint32_t writes[kWindowCount] = {}, dsb[kWindowCount] = {};
  bool warmup_ok = true;

  for (uint32_t i = 0; i < kWarmupRounds + kRounds; ++i) {
    const bool warmup = i < kWarmupRounds;
    if (i == kWarmupRounds) {
      for (size_t k = 0; k < kPeriod; ++k) {
        hist_init(g_svc_inline_cnt_workspace.hists[k],
                  warm_min[k] == UINT32_MAX ? 0u : warm_min[k]);
      }
    }

    arm_sample(target);
    const bool call_ok = call();
    const scratch_t snap = stop_and_snapshot();
    const bool direct_ok = snap.phase == kExitCaptured && snap.generic_hits == 0u;
    const bool privilege_ok = snap.call_control != kControlUnset &&
                              snap.exit_control != kControlUnset &&
                              (snap.call_control & 1u) == target.u_caller &&
                              (snap.exit_control & 1u) == target.u_callee;
    if (!warmup) {
      direct += direct_ok;
      privilege += privilege_ok;
    }
    if (!call_ok || !direct_ok || !privilege_ok ||
        !extract_sample(snap, target.u_caller, target.u_callee, deltas)) {
      if (warmup) warmup_ok = false;
      continue;
    }

    if (warmup) {
      // kPeriod is not an interval of this round: it comes from measure_periods.
      for (size_t k = 0; k < kPeriod; ++k) {
        if (deltas[k] < warm_min[k]) warm_min[k] = deltas[k];
      }
      continue;
    }

    for (size_t k = 0; k < kPeriod; ++k) {
      if (interval_available(target, k)) hist_record(g_svc_inline_cnt_workspace.hists[k], deltas[k]);
    }
    for (size_t k = 0; k < kWindowCount; ++k) {
      writes[k] += snap.windows[k].writes;
      dsb[k] += snap.windows[k].dsb;
    }
    ++valid;
  }

  uint32_t exact_mask = 0;
  for (size_t k = 0; k < kPeriod; ++k) {
    interval_stat_t stat{};
    bool exact = false;
    hist_finalize(g_svc_inline_cnt_workspace.hists[k], valid, stat, exact);
    // Warmup-based underflow estimates can land above every measured sample.
    if (!exact && stat.median > stat.max) stat.median = stat.max;
    out.intervals[k].min = stat.min;
    out.intervals[k].median = stat.median;
    out.intervals[k].max = stat.max;
    if (exact) exact_mask |= (1u << k);
  }

  uint32_t periods = 0;
  measure_periods(target, call, periods);
  {
    interval_stat_t stat{};
    bool exact = false;
    hist_finalize(g_svc_inline_cnt_workspace.hists[0], periods, stat, exact);
    if (!exact && stat.median > stat.max) stat.median = stat.max;
    out.intervals[kPeriod].min = stat.min;
    out.intervals[kPeriod].median = stat.median;
    out.intervals[kPeriod].max = stat.max;
    if (exact) exact_mask |= (1u << kPeriod);
  }
  for (size_t k = 0; k < kWindowCount; ++k) {
    out.writes[k] = writes[k];
    out.dsb[k] = dsb[k];
  }
  out.valid = valid;
  out.periods = periods;
  out.direct = direct;
  out.privilege = privilege;
  out.median_exact_mask = exact_mask;
  out.ok = warmup_ok && valid == kRounds;
}

void measure_loop(const measurement_target &target, uintptr_t empty_cmd, uintptr_t call_cmd,
                  volatile uint32_t *data, volatile api_record_t &out) {
  const auto call_parent = [&](uintptr_t cmd) {
    return ARCH::syscall(kApi4, target.parent, METHOD_MAIN, cmd);
  };
  data[kSlotRounds] = kRounds;
  // Warm up instruction/branch state and MPU shadow before taking the kLoopSamples minima.
  (void)call_parent(empty_cmd);
  (void)call_parent(call_cmd);

  uint32_t min_empty_cyc = UINT32_MAX;
  uint32_t min_empty_writes = 0;
  uint32_t min_empty_dsb = 0;
  uint32_t min_call_cyc = UINT32_MAX;
  uint32_t min_call_writes = 0;
  uint32_t min_call_dsb = 0;
  uint32_t win_direct_calls = 0;
  uint32_t win_executed_calls = 0;
  uint32_t total_generic_hits = 0;
  uint32_t pair_valid = 0;
  bool all_ok = true;
  bool all_priv_ok = true;

  for (uint32_t rep = 0; rep < kLoopSamples; ++rep) {
    // 1. Empty loop (identical outer call_parent, privilege, SRAM worker, no inner call).
    data[kSlotLoopVal] = 0u;
    data[kSlotLoopErr] = UINT32_MAX;
    data[kSlotLoopRounds] = 0u;
    data[kSlotLoopCtrlBefore] = kControlUnset;
    data[kSlotLoopCtrlAfter] = kControlUnset;
    arm_batch(target);
    const uint32_t e0 = read_cyccnt();
    const auto e_outer = call_parent(empty_cmd);
    const uint32_t e1 = read_cyccnt();
    const scratch_t e_snap = stop_batch();
    const uint32_t e_val = data[kSlotLoopVal];
    const uint32_t e_err = data[kSlotLoopErr];
    const uint32_t e_rounds = data[kSlotLoopRounds];
    const uint32_t e_ctrl_b = data[kSlotLoopCtrlBefore];
    const uint32_t e_ctrl_a = data[kSlotLoopCtrlAfter];
    const bool e_priv = e_ctrl_b != kControlUnset && e_ctrl_a != kControlUnset &&
                        (e_ctrl_b & 1u) == target.u_caller &&
                        (e_ctrl_a & 1u) == target.u_caller;
    const bool e_ok = delta_valid(e0, e1) && e_outer.error == kOk && e_outer.value == kRounds &&
                      e_val == kRounds && e_err == kOk && e_rounds == kRounds && e_priv &&
                      e_snap.phase == kBatchArmed && e_snap.active_window == 0u &&
                      e_snap.batch_direct_calls == 0u && e_snap.generic_hits == 0u;

    // 2. N-call loop.
    data[kSlotLoopVal] = 0u;
    data[kSlotLoopErr] = UINT32_MAX;
    data[kSlotLoopRounds] = 0u;
    data[kSlotLoopCtrlBefore] = kControlUnset;
    data[kSlotLoopCtrlAfter] = kControlUnset;
    arm_batch(target);
    const uint32_t c0 = read_cyccnt();
    const auto c_outer = call_parent(call_cmd);
    const uint32_t c1 = read_cyccnt();
    const scratch_t c_snap = stop_batch();
    const uint32_t c_val = data[kSlotLoopVal];
    const uint32_t c_err = data[kSlotLoopErr];
    const uint32_t c_rounds = data[kSlotLoopRounds];
    const uint32_t c_ctrl_b = data[kSlotLoopCtrlBefore];
    const uint32_t c_ctrl_a = data[kSlotLoopCtrlAfter];
    const bool c_priv = c_ctrl_b != kControlUnset && c_ctrl_a != kControlUnset &&
                        (c_ctrl_b & 1u) == target.u_caller &&
                        (c_ctrl_a & 1u) == target.u_caller &&
                        c_snap.batch_privilege_ok != 0u;
    const bool c_ok = delta_valid(c0, c1) && c_outer.error == kOk && c_outer.value == kRounds &&
                      c_val == kRounds && c_err == kOk && c_rounds == kRounds && c_priv &&
                      c_snap.phase == kBatchArmed && c_snap.active_window == 0u &&
                      c_snap.batch_direct_calls == kRounds && c_snap.generic_hits == 0u;

    total_generic_hits += e_snap.generic_hits + c_snap.generic_hits;
    if (!e_priv || !c_priv) all_priv_ok = false;

    if (e_ok && c_ok) {
      ++pair_valid;
      const uint32_t e_cyc = e1 - e0;
      const uint32_t c_cyc = c1 - c0;
      if (e_cyc < min_empty_cyc) {
        min_empty_cyc = e_cyc;
        uint32_t ew = 0, ed = 0;
        for (size_t k = 0; k < kWindowCount; ++k) {
          ew += e_snap.windows[k].writes;
          ed += e_snap.windows[k].dsb;
        }
        min_empty_writes = ew;
        min_empty_dsb = ed;
      }
      if (c_cyc < min_call_cyc) {
        min_call_cyc = c_cyc;
        uint32_t cw = 0, cd = 0;
        for (size_t k = 0; k < kWindowCount; ++k) {
          cw += c_snap.windows[k].writes;
          cd += c_snap.windows[k].dsb;
        }
        min_call_writes = cw;
        min_call_dsb = cd;
        win_direct_calls = c_snap.batch_direct_calls;
        win_executed_calls = c_val;
      }
    } else {
      all_ok = false;
      if (win_executed_calls == 0u) {
        win_direct_calls = c_snap.batch_direct_calls;
        win_executed_calls = c_val;
      }
    }
  }

  const bool samples_ok = all_ok && pair_valid == kLoopSamples;
  const loop_net_stat_t net = samples_ok
      ? compute_loop_net(min_call_cyc, min_empty_cyc, kRounds,
                         min_call_writes, min_empty_writes,
                         min_call_dsb, min_empty_dsb)
      : loop_net_stat_t{};

  out.loop.call_cycles = samples_ok ? min_call_cyc : 0u;
  out.loop.empty_cycles = samples_ok ? min_empty_cyc : 0u;
  out.loop.call_writes = saturating_u16(min_call_writes);
  out.loop.empty_writes = saturating_u16(min_empty_writes);
  out.loop.call_dsb = saturating_u16(min_call_dsb);
  out.loop.empty_dsb = saturating_u16(min_empty_dsb);
  out.loop.direct_calls = saturating_u16(win_direct_calls);
  out.loop.executed_calls = saturating_u16(win_executed_calls);
  out.loop.generic_hits = saturating_u16(total_generic_hits);
  out.loop.valid_samples = static_cast<uint8_t>(pair_valid);
  uint8_t flags = 0u;
  if (samples_ok) flags |= kLoopFlagOk;
  if (all_priv_ok) flags |= kLoopFlagPrivilegeOk;
  if (net.valid) flags |= kLoopFlagNetValid;
  out.loop.flags = flags;
}

bool sample_ok(armv8m_abi::result res) {
  return res.error == kOk && res.value == kSampleReply;
}

uintptr_t inline_cnt_parent(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  const auto child = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
      OBJECT_INLINE_CHILD, method_entry<ARCH, &inline_cnt_leaf>(), OBJECT_REPLACE);
  const auto desc = child.error == kOk
      ? ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_METHOD_DESCRIPTOR),
                      OBJECT_INLINE_CHILD, METHOD_MAIN)
      : child;
  if (desc.error == kOk) {
    auto &record = shizuku_rp2350_svc_inline_cnt_record;
    measure_api({OBJECT_INLINE_PARENT, OBJECT_INLINE_CHILD, kApi4, false, false},
                [] { return sample_ok(op_call_api4(kSampleArg)); }, record.conditions[0]);
    measure_api({OBJECT_INLINE_PARENT, OBJECT_INLINE_CHILD, kApi33, false, false},
                [index = desc.value] { return sample_ok(op_call_api33(index, kSampleArg)); },
                record.conditions[1]);
    g_inline_cnt_setup_ok = true;
  }
  g_inline_cnt_done = true;
  return 0;
}

bool run_pp(bool &timed_out) {
  g_inline_cnt_done = false;
  g_inline_cnt_setup_ok = false;
  const bool stub_ok = ARCH::register_inline_cnt_stub(
      OBJECT_INLINE_CHILD, &shizuku_svc_inline_cnt_call_entry);
  const auto parent = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
      OBJECT_INLINE_PARENT, method_entry<ARCH, &inline_cnt_parent>(), OBJECT_REPLACE);
  if (stub_ok && parent.error == kOk) {
    const auto spawn = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN),
                                   OBJECT_INLINE_PARENT, METHOD_MAIN, 0);
    if (spawn.error == kOk) {
      for (uint32_t spin = 0; !g_inline_cnt_done && spin < 1000000u; ++spin) {
        ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD));
      }
      if (!g_inline_cnt_done) {
        timed_out = true;
        return false;
      }
    }
  }
  ARCH::uninstall_object_stubs(OBJECT_INLINE_CHILD);
  return stub_ok && g_inline_cnt_done && g_inline_cnt_setup_ok;
}

uintptr_t inline_cnt_setup(uintptr_t packed, uintptr_t, uintptr_t, uintptr_t) {
  const uintptr_t child_id = packed >> 1;
  const bool u_callee = (packed & 1u) != 0u;
  const uintptr_t entry = u_callee ? reinterpret_cast<uintptr_t>(&inline_cnt_u_child_worker)
                                   : method_entry<ARCH, &inline_cnt_leaf>();
  const uintptr_t flags = OBJECT_REPLACE | (u_callee ? OBJECT_UNPRIVILEGED : 0u);
  return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                       child_id, entry, flags).error;
}

bool run_mode_worker(mode_index mode, const void *parent_stub, const void *child_stub,
                     volatile uint32_t *data, bool run_single_sample) {
  const bool u_caller = mode != kPP;
  const bool u_callee = mode == kUU;
  const uintptr_t parent_id = u_caller ? OBJECT_INLINE_U_PARENT : OBJECT_INLINE_PARENT;
  const uintptr_t child_id = u_caller ? OBJECT_INLINE_U_CHILD : OBJECT_INLINE_CHILD;
  data[kSlotChild] = child_id;
  data[kSlotDesc] = 0u;
  data[kSlotRounds] = kRounds;

  const auto create_parent = [&](uintptr_t entry, uintptr_t flags) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                         parent_id, entry, flags | OBJECT_REPLACE);
  };
  const auto call_parent = [&](uintptr_t command) {
    return ARCH::syscall(kApi4, parent_id, METHOD_MAIN, command);
  };

  // Set up the child under the parent's identity. Replacing the parent retains
  // that creator relationship while switching privilege/entry.
  if (create_parent(method_entry<ARCH, &inline_cnt_setup>(), 0).error != kOk) return false;
  const auto child = call_parent((child_id << 1) | (u_callee ? 1u : 0u));
  if (child.error != kOk || child.value != kOk) return false;
  if (create_parent(reinterpret_cast<uintptr_t>(&inline_cnt_loop_parent_worker),
                    u_caller ? OBJECT_UNPRIVILEGED : 0u).error != kOk) return false;

  const bool parent_stub_ok = ARCH::register_object_stubs(parent_id, parent_stub);
  bool child_stub_ok = u_callee
      ? ARCH::register_object_stubs(child_id, child_stub)
      : (run_single_sample
             ? ARCH::register_inline_cnt_stub(child_id, &shizuku_svc_inline_cnt_call_entry)
             : ARCH::register_object_stubs(child_id, child_stub));
  bool setup_ok = false;
  if (parent_stub_ok && child_stub_ok) {
    const auto desc = call_parent(kCmdCreateDescriptor);
    setup_ok = desc.error == kOk && desc.value == kOk;
    if (setup_ok) {
      if (run_single_sample) {
        for (size_t api_index = 0; api_index < kApisPerMode; ++api_index) {
          const bool descriptor = api_index == 1;
          const uintptr_t api = descriptor ? kApi33 : kApi4;
          const uintptr_t command = descriptor ? kCmdSingleApi33 : kCmdSingleApi4;
          const size_t value_slot = descriptor ? kSlotSingle33Val : kSlotSingle4Val;
          auto &out = shizuku_rp2350_svc_inline_cnt_record.conditions[mode * kApisPerMode + api_index];
          measure_api({static_cast<uint32_t>(parent_id), static_cast<uint32_t>(child_id),
                       static_cast<uint32_t>(api), u_caller, u_callee},
                      [=] {
                        const auto outer = call_parent(command);
                        return outer.error == kOk && outer.value == 1u &&
                               data[value_slot] == kSampleReply && data[value_slot + 1] == kOk;
                      }, out);
        }
        // Switch U->P child to the clean SRAM stub before the N=1024 loop so all three
        // conditions run without per-call t3/t4 CYCCNT stub instrumentation.
        if (!u_callee) child_stub_ok = ARCH::register_object_stubs(child_id, child_stub);
      }
      if (child_stub_ok) {
        for (size_t api_index = 0; api_index < kApisPerMode; ++api_index) {
          const bool descriptor = api_index == 1;
          const uintptr_t api = descriptor ? kApi33 : kApi4;
          const uintptr_t empty_cmd = descriptor ? kCmdEmptyApi33 : kCmdEmptyApi4;
          const uintptr_t call_cmd = descriptor ? kCmdCallApi33 : kCmdCallApi4;
          auto &out = shizuku_rp2350_svc_inline_cnt_record.conditions[mode * kApisPerMode + api_index];
          measure_loop({static_cast<uint32_t>(parent_id), static_cast<uint32_t>(child_id),
                        static_cast<uint32_t>(api), u_caller, u_callee},
                       empty_cmd, call_cmd, data, out);
        }
      }
    }
  }
  ARCH::uninstall_object_stubs(parent_id);
  ARCH::uninstall_object_stubs(child_id);
  return setup_ok && child_stub_ok;
}

void run_loop_and_u_modes(bool &pp_loop_ok, bool &up_ok, bool &uu_ok) {
  const u_cost_sram::range code{
      u_cost_sram::code_address(reinterpret_cast<uintptr_t>(&inline_cnt_u_code_begin)),
      reinterpret_cast<uintptr_t>(inline_cnt_u_code_end)};
  const u_cost_sram::range pool{reinterpret_cast<uintptr_t>(inline_cnt_stub_pool_begin),
                               reinterpret_cast<uintptr_t>(inline_cnt_stub_pool_end)};
  const size_t image_bytes = ARCH::stub_image_bytes();
  const size_t granule = u_cost_sram::granule;
  const size_t stride = (image_bytes + granule - 1u) & ~(granule - 1u);
  if (!u_cost_sram::covers(code, pool) || !u_cost_sram::aligned(pool) ||
      image_bytes == 0u || stride > (pool.end - pool.begin) / 2u) return;
  auto *const parent_stub = reinterpret_cast<void *>(pool.begin);
  auto *const child_stub = reinterpret_cast<void *>(pool.begin + stride);

  const uintptr_t entries[] = {
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_parent_worker),
      reinterpret_cast<uintptr_t>(&inline_cnt_u_child_worker),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_empty_api4),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_call_api4),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_empty_api33),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_call_api33),
      reinterpret_cast<uintptr_t>(parent_stub),
      reinterpret_cast<uintptr_t>(child_stub),
  };
  const uintptr_t p_data = reinterpret_cast<uintptr_t>(u_cost_p_data_pool);
  const uintptr_t c_data = reinterpret_cast<uintptr_t>(u_cost_c_data_pool);
  const uintptr_t scratch = reinterpret_cast<uintptr_t>(&g_svc_inline_cnt_scratch);
  const uintptr_t workspace = reinterpret_cast<uintptr_t>(&g_svc_inline_cnt_workspace);
  const uintptr_t record = reinterpret_cast<uintptr_t>(&shizuku_rp2350_svc_inline_cnt_record);
  const u_cost_sram::range protected_ranges[] = {
      {p_data, p_data + sizeof(u_cost_p_data_pool)},
      {c_data, c_data + sizeof(u_cost_c_data_pool)},
      {scratch, scratch + sizeof(scratch_t)},
      {workspace, workspace + sizeof(workspace_t)},
      {record, record + sizeof(record_t)},
  };
  if (u_cost_sram::check_code_window(code, {CHIP::kSramBase, CHIP::kSramEnd},
                                   entries, protected_ranges) != u_cost_sram::verdict::ok ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_PARENT, p_data, p_data + sizeof(u_cost_p_data_pool), 0, 0) ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_CHILD, c_data, c_data + sizeof(u_cost_c_data_pool), 0, 0) ||
      !ARCH::copy_stub_image(parent_stub, image_bytes) ||
      !ARCH::copy_stub_image(child_stub, image_bytes)) return;

  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  for (size_t i = 0; i < sizeof(u_cost_p_data_pool) / sizeof(uint32_t); ++i) {
    data[i] = 0u;
  }

  // P->P loop uses the same SRAM worker, SRAM stub images, and outer call_parent SVC.
  pp_loop_ok = run_mode_worker(kPP, parent_stub, child_stub, data, false);

  const auto sync_mpu = [] { asm volatile("dsb\nisb" ::: "memory"); };
  u_cost_sram::scoped_code_window<ARCH, decltype(sync_mpu)> code_scope(code, sync_mpu);
  up_ok = run_mode_worker(kUP, parent_stub, child_stub, data, true);
  uu_ok = run_mode_worker(kUU, parent_stub, child_stub, data, true);
}

constexpr uint32_t kLinesPerCondition = 8;
constexpr uint32_t kReportLines = kConditionCount * kLinesPerCondition;
constexpr size_t kMpuBenchCaseCount = 13u;
constexpr uint32_t kMpuBenchWarmup = 16u;
constexpr uint32_t kMpuBenchReportLines = kMpuBenchCaseCount + 1u;
constexpr uint32_t kTotalReportLines = kReportLines + kMpuBenchReportLines;

// Separate SRAM section from .time_critical.svc_inline_cnt_u so privileged MPU microbench
// code is never exposed inside the U-mode RO+X window while still avoiding XIP/flash jitter.
#define SHIZUKU_INLINE_CNT_MPU_BENCH_CODE \
  __attribute__((section(".time_critical.svc_inline_cnt_mpu_bench"), used, noinline))

static_assert(offsetof(archs::ppb::mpu_t, type) == 0x00u);
static_assert(offsetof(archs::ppb::mpu_t, ctrl) == 0x04u);
static_assert(offsetof(archs::ppb::mpu_t, rnr) == 0x08u);
static_assert(offsetof(archs::ppb::mpu_t, region_alias) == 0x0Cu);
static_assert(sizeof(archs::ppb::mpu_t) == 0x2Cu);

// ARMv8-M PMSAv8 MPU register map (base 0xE000ED90):
//   +0x08 RNR, +0x0C RBAR, +0x10 RLAR,
//   +0x14 RBAR_A1, +0x18 RLAR_A1,
//   +0x1C RBAR_A2 (0xE000EDAC), +0x20 RLAR_A2 (0xE000EDB0),
//   +0x24 RBAR_A3 (0xE000EDB4), +0x28 RLAR_A3 (0xE000EDB8).
// Note: 0xE000EDB4 is RBAR_A3; RLAR_A3 is 0xE000EDB8 (+0x28).
constexpr uintptr_t kMpuBaseAddr = 0xE000ED90u;
constexpr uintptr_t kMpuRnrAddr = kMpuBaseAddr + offsetof(archs::ppb::mpu_t, rnr);
constexpr uintptr_t kMpuRbarAddr = kMpuBaseAddr + 0x0Cu;
constexpr uintptr_t kMpuRlarAddr = kMpuBaseAddr + 0x10u;
constexpr uintptr_t kMpuRbarA1Addr = kMpuBaseAddr + 0x14u;
constexpr uintptr_t kMpuRlarA1Addr = kMpuBaseAddr + 0x18u;

struct mpu_bench_case_result_t {
  const char *name;
  mpu_bench_stat_t stat;
};

uint32_t g_mpu_bench_warmup[kMpuBenchWarmup] = {};
uint32_t g_mpu_bench_samples[kMpuBenchSamples] = {};
mpu_bench_case_result_t g_mpu_bench_results[kMpuBenchCaseCount] = {};
bool g_mpu_bench_ran = false;
bool g_mpu_bench_restored = false;

[[gnu::always_inline]] inline uint32_t read_cyccnt_ordered(uintptr_t cyccnt_addr) {
  uint32_t val = 0;
  asm volatile("ldr %0, [%1]" : "=r"(val) : "r"(cyccnt_addr) : "memory");
  return val;
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_empty(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr)
        : "memory");
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_str1(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, uintptr_t reg_addr, uint32_t val) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "str %4, [%3]\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr), "r"(reg_addr), "r"(val)
        : "memory");
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_str3(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, uintptr_t mpu_base,
    uint32_t rnr_val, uint32_t rbar_val, uint32_t rlar_val) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "str %4, [%3, #8]\n"
        "str %5, [%3, #12]\n"
        "str %6, [%3, #16]\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr), "r"(mpu_base), "r"(rnr_val), "r"(rbar_val), "r"(rlar_val)
        : "memory");
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_str3_dsb(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, uintptr_t mpu_base,
    uint32_t rnr_val, uint32_t rbar_val, uint32_t rlar_val) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "str %4, [%3, #8]\n"
        "str %5, [%3, #12]\n"
        "str %6, [%3, #16]\n"
        "dsb\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr), "r"(mpu_base), "r"(rnr_val), "r"(rbar_val), "r"(rlar_val)
        : "memory");
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_dsb(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "dsb\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr)
        : "memory");
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_dsb_isb(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t t0 = 0, t1 = 0;
    asm volatile(
        "ldr %0, [%2]\n"
        "dsb\n"
        "isb\n"
        "ldr %1, [%2]\n"
        : "=&r"(t0), "=r"(t1)
        : "r"(cyccnt_addr)
        : "memory");
    out[i] = t1 - t0;
  }
}

// Note: ARCH::region_program internally calls svc_inline_cnt::count_mpu_writes(core, 1u)
// three times (once per RNR, RBAR, RLAR store when rlar != 0), so this case measures the
// actual in-tree region_program cost including the active counting hook.
SHIZUKU_INLINE_CNT_MPU_BENCH_CODE __attribute__((flatten, optimize("O2"))) void mpu_bench_region_program_diff(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, ARCH::core_num core,
    uint32_t rbar_a, uint32_t rlar_a, uint32_t rbar_b, uint32_t rlar_b) {
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t next_rbar = (i & 1u) == 0u ? rbar_b : rbar_a;
    uint32_t next_rlar = (i & 1u) == 0u ? rlar_b : rlar_a;
    asm volatile("" : "+r"(next_rbar), "+r"(next_rlar));
    const uint32_t t0 = read_cyccnt_ordered(cyccnt_addr);
    const bool changed = ARCH::region_program(core, ARCH::REGION_DATA, next_rbar, next_rlar);
    const uint32_t t1 = read_cyccnt_ordered(cyccnt_addr);
    asm volatile("" :: "r"(changed));
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE __attribute__((flatten, optimize("O2"))) void mpu_bench_region_program_same(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, ARCH::core_num core,
    uint32_t rbar_a, uint32_t rlar_a) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t t0 = read_cyccnt_ordered(cyccnt_addr);
    const bool changed = ARCH::region_program(core, ARCH::REGION_DATA, rbar_a, rlar_a);
    const uint32_t t1 = read_cyccnt_ordered(cyccnt_addr);
    asm volatile("" :: "r"(changed));
    out[i] = t1 - t0;
  }
}

SHIZUKU_INLINE_CNT_MPU_BENCH_CODE void mpu_bench_count_mpu_writes(
    uint32_t *out, uint32_t count, uintptr_t cyccnt_addr, uint32_t core_idx) {
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t t0 = read_cyccnt_ordered(cyccnt_addr);
    svc_inline_cnt::count_mpu_writes(core_idx, 1u);
    const uint32_t t1 = read_cyccnt_ordered(cyccnt_addr);
    out[i] = t1 - t0;
  }
}

void run_mpu_microbench() {
  g_mpu_bench_ran = true;
  g_mpu_bench_restored = false;
  if (!ARCH::current_priv()) return;

  const ARCH::core_num core;
  const uint32_t core_idx = core.index();
  if (core_idx >= 2u || reinterpret_cast<uintptr_t>(archs::ppb::mpu) != kMpuBaseAddr) return;

  uint32_t primask = 0;
  asm volatile("mrs %0, primask\ncpsid i" : "=r"(primask) :: "memory");

  const uint32_t saved_rnr = archs::ppb::mpu->rnr;
  uint32_t saved_stack_rbar = 0, saved_stack_rlar = 0;
  ARCH::region_get(ARCH::REGION_STACK, saved_stack_rbar, saved_stack_rlar);
  uint32_t saved_data_rbar = 0, saved_data_rlar = 0;
  ARCH::region_get(ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  const auto saved_shadow_stack = ARCH::s_programmed_region[core_idx][ARCH::REGION_STACK];
  const auto saved_shadow_data = ARCH::s_programmed_region[core_idx][ARCH::REGION_DATA];
  const bool saved_dirty = ARCH::s_programmed_region[core_idx].mpu_dirty;
  const uint32_t saved_phase = g_svc_inline_cnt_scratch.phase;
  const uint32_t saved_active_window = g_svc_inline_cnt_scratch.active_window;
  const uint32_t saved_w0_writes = g_svc_inline_cnt_scratch.windows[0].writes;
  const uint32_t saved_w0_dsb = g_svc_inline_cnt_scratch.windows[0].dsb;

  const uintptr_t cyccnt = ARCH::DWT_CYCCNT_ADDRESS;
  size_t idx = 0u;
  uint32_t empty_min = 0u;
  uint32_t empty_med = 0u;

  // (a) empty
  mpu_bench_empty(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt);
  mpu_bench_empty(g_mpu_bench_samples, kMpuBenchSamples, cyccnt);
  {
    const auto stat = summarize_mpu_bench(g_mpu_bench_samples, 0u, 0u);
    empty_min = stat.min;
    empty_med = stat.median;
    g_mpu_bench_results[idx++] = {"empty", compute_mpu_bench_stat(empty_min, empty_med, empty_min, empty_med)};
  }

  // (b) STR RNR (REGION_STACK)
  mpu_bench_str1(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuRnrAddr, ARCH::REGION_STACK);
  mpu_bench_str1(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuRnrAddr, ARCH::REGION_STACK);
  g_mpu_bench_results[idx++] = {"str_rnr", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (c) STR RBAR (same value for REGION_DATA)
  archs::ppb::mpu->rnr = ARCH::REGION_DATA;
  asm volatile("dsb\nisb" ::: "memory");
  mpu_bench_str1(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuRbarAddr, saved_data_rbar);
  mpu_bench_str1(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuRbarAddr, saved_data_rbar);
  g_mpu_bench_results[idx++] = {"str_rbar", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (d) STR RLAR (same value for REGION_DATA)
  archs::ppb::mpu->rnr = ARCH::REGION_DATA;
  asm volatile("dsb\nisb" ::: "memory");
  mpu_bench_str1(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuRlarAddr, saved_data_rlar);
  mpu_bench_str1(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuRlarAddr, saved_data_rlar);
  g_mpu_bench_results[idx++] = {"str_rlar", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (e) STR RBAR_A1 (0xE000EDA4): RNR = DYNAMIC_REGION_BASE selects REGION_DATA, write saved_data_rbar
  archs::ppb::mpu->rnr = ARCH::DYNAMIC_REGION_BASE;
  asm volatile("dsb\nisb" ::: "memory");
  mpu_bench_str1(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuRbarA1Addr, saved_data_rbar);
  mpu_bench_str1(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuRbarA1Addr, saved_data_rbar);
  g_mpu_bench_results[idx++] = {"str_rbar_a1", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (f) STR RLAR_A1 (0xE000EDA8): RNR = DYNAMIC_REGION_BASE selects REGION_DATA, write saved_data_rlar
  mpu_bench_str1(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuRlarA1Addr, saved_data_rlar);
  mpu_bench_str1(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuRlarA1Addr, saved_data_rlar);
  g_mpu_bench_results[idx++] = {"str_rlar_a1", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (g) RNR + RBAR + RLAR (REGION_DATA, same value)
  asm volatile("dsb\nisb" ::: "memory");
  mpu_bench_str3(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuBaseAddr,
                 ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  mpu_bench_str3(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuBaseAddr,
                 ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  g_mpu_bench_results[idx++] = {"rnr_rbar_rlar", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (h) RNR + RBAR + RLAR + DSB
  mpu_bench_str3_dsb(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, kMpuBaseAddr,
                     ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  mpu_bench_str3_dsb(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, kMpuBaseAddr,
                     ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  g_mpu_bench_results[idx++] = {"rnr_rbar_rlar_dsb", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (i) DSB alone
  mpu_bench_dsb(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt);
  mpu_bench_dsb(g_mpu_bench_samples, kMpuBenchSamples, cyccnt);
  g_mpu_bench_results[idx++] = {"dsb", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (j) DSB + ISB
  mpu_bench_dsb_isb(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt);
  mpu_bench_dsb_isb(g_mpu_bench_samples, kMpuBenchSamples, cyccnt);
  g_mpu_bench_results[idx++] = {"dsb_isb", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // For (k) and (l), use u_cost_p_data_pool (256B, 32B-aligned in .bss.u_cost_data, disjoint
  // from Region 0/6/stack/code) and alternate between full 256B and LIMIT-32B (224B) windows
  // on REGION_DATA. Why LIMIT-32B instead of {0, 0}:
  //   1. Both windows stay inside u_cost_p_data_pool so neither overlaps any active region
  //      (PMSAv8 faults even in privileged mode if two enabled regions overlap).
  //   2. Both windows have rlar != 0, so every iteration executes the full 3-store path
  //      (RNR, RBAR, RLAR) + 3 count_mpu_writes calls matching U->U IPC, rather than alternating
  //      between 2-store (rlar==0) and 3-store paths.
  const uintptr_t p_data = reinterpret_cast<uintptr_t>(u_cost_p_data_pool);
  const auto win_a = ARCH::encode_data_window(p_data, p_data + sizeof(u_cost_p_data_pool));
  const auto win_b = ARCH::encode_data_window(p_data, p_data + sizeof(u_cost_p_data_pool) - 32u);

  ARCH::s_programmed_region[core_idx][ARCH::REGION_DATA] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  ARCH::region_program(core, ARCH::REGION_DATA, win_a.rbar, win_a.rlar);
  asm volatile("dsb\nisb" ::: "memory");
  g_svc_inline_cnt_scratch.active_window = 1u;
  g_svc_inline_cnt_scratch.windows[0].writes = 0u;

  // (k) region_program when shadow differs (includes internal count_mpu_writes hooks)
  mpu_bench_region_program_diff(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, core,
                                win_a.rbar, win_a.rlar, win_b.rbar, win_b.rlar);
  mpu_bench_region_program_diff(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, core,
                                win_a.rbar, win_a.rlar, win_b.rbar, win_b.rlar);
  g_mpu_bench_results[idx++] = {"region_program_diff", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (l) region_program when shadow matches (immediate return, zero stores)
  ARCH::region_program(core, ARCH::REGION_DATA, win_a.rbar, win_a.rlar);
  asm volatile("dsb\nisb" ::: "memory");
  mpu_bench_region_program_same(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, core,
                                win_a.rbar, win_a.rlar);
  mpu_bench_region_program_same(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, core,
                                win_a.rbar, win_a.rlar);
  g_mpu_bench_results[idx++] = {"region_program_same", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // (m) count_mpu_writes hook alone (active_window = 1 so the counting branch executes)
  g_svc_inline_cnt_scratch.active_window = 1u;
  g_svc_inline_cnt_scratch.windows[0].writes = 0u;
  mpu_bench_count_mpu_writes(g_mpu_bench_warmup, kMpuBenchWarmup, cyccnt, core_idx);
  mpu_bench_count_mpu_writes(g_mpu_bench_samples, kMpuBenchSamples, cyccnt, core_idx);
  g_mpu_bench_results[idx++] = {"count_mpu_writes", summarize_mpu_bench(g_mpu_bench_samples, empty_min, empty_med)};

  // Restore MPU hardware registers, shadow, dirty flag, and inline-cnt scratch counters.
  ARCH::region_restore(ARCH::REGION_STACK, saved_stack_rbar, saved_stack_rlar);
  ARCH::region_restore(ARCH::REGION_DATA, saved_data_rbar, saved_data_rlar);
  archs::ppb::mpu->rnr = saved_rnr;
  ARCH::s_programmed_region[core_idx][ARCH::REGION_STACK] = saved_shadow_stack;
  ARCH::s_programmed_region[core_idx][ARCH::REGION_DATA] = saved_shadow_data;
  ARCH::s_programmed_region[core_idx].mpu_dirty = saved_dirty;
  g_svc_inline_cnt_scratch.phase = saved_phase;
  g_svc_inline_cnt_scratch.active_window = saved_active_window;
  g_svc_inline_cnt_scratch.windows[0].writes = saved_w0_writes;
  g_svc_inline_cnt_scratch.windows[0].dsb = saved_w0_dsb;
  asm volatile("dsb\nisb" ::: "memory");

  const uint32_t check_rnr_before = archs::ppb::mpu->rnr;
  uint32_t check_stack_rbar = 0, check_stack_rlar = 0;
  ARCH::region_get(ARCH::REGION_STACK, check_stack_rbar, check_stack_rlar);
  uint32_t check_data_rbar = 0, check_data_rlar = 0;
  ARCH::region_get(ARCH::REGION_DATA, check_data_rbar, check_data_rlar);
  archs::ppb::mpu->rnr = saved_rnr;
  asm volatile("dsb\nisb" ::: "memory");
  const uint32_t check_rnr_after = archs::ppb::mpu->rnr;

  g_mpu_bench_restored =
      idx == kMpuBenchCaseCount &&
      check_rnr_before == saved_rnr &&
      check_rnr_after == saved_rnr &&
      check_stack_rbar == saved_stack_rbar && check_stack_rlar == saved_stack_rlar &&
      check_data_rbar == saved_data_rbar && check_data_rlar == saved_data_rlar &&
      ARCH::s_programmed_region[core_idx][ARCH::REGION_STACK].rbar == saved_shadow_stack.rbar &&
      ARCH::s_programmed_region[core_idx][ARCH::REGION_STACK].rlar == saved_shadow_stack.rlar &&
      ARCH::s_programmed_region[core_idx][ARCH::REGION_DATA].rbar == saved_shadow_data.rbar &&
      ARCH::s_programmed_region[core_idx][ARCH::REGION_DATA].rlar == saved_shadow_data.rlar &&
      ARCH::s_programmed_region[core_idx].mpu_dirty == saved_dirty;

  asm volatile("msr primask, %0" :: "r"(primask) : "memory");
}

void emit_mpu_bench_line(uint32_t line) {
  if (!g_mpu_bench_ran) return;
  if (line < kMpuBenchCaseCount) {
    const auto &res = g_mpu_bench_results[line];
    if (res.name == nullptr) return;
    BOARD::diag_printf(
        "[MPU-BENCH] case=%s N=%lu min=%lu med=%lu net_min=%lu net_med=%lu\n",
        res.name, (unsigned long)kMpuBenchSamples,
        (unsigned long)res.stat.min, (unsigned long)res.stat.median,
        (unsigned long)res.stat.net_min, (unsigned long)res.stat.net_median);
    return;
  }
  if (line == kMpuBenchCaseCount) {
    BOARD::diag_printf("[MPU-BENCH] restored=%lu\n",
                       g_mpu_bench_restored ? 1ul : 0ul);
  }
}

void emit_line(uint32_t line) {
  const size_t condition = line / kLinesPerCondition;
  const size_t mode = condition / kApisPerMode;
  const size_t api_index = condition % kApisPerMode;
  const char *const mode_name[] = {"P->P", "U->P", "U->U"};
  const char *const name = mode_name[mode];
  const unsigned long api = api_index == 0 ? kApi4 : kApi33;
  const auto &record = shizuku_rp2350_svc_inline_cnt_record;
  const auto &rec = record.conditions[condition];
  const auto &stats = rec.intervals;
  const auto &common = stats[kTotal];
  const uint32_t part = line % kLinesPerCondition;

  if (part == 0) {
    BOARD::diag_printf(
        "[INLINE-CNT] mode=%s api=%lu valid=%lu/%lu direct=%lu privilege=%lu ok=%lu "
        "exact=0x%04lx mem=%luB | common(t1_call->t5_out)=%lu/%lu/%lu min/median/max cyc\n",
        name, api, (unsigned long)rec.valid, (unsigned long)record.rounds,
        (unsigned long)rec.direct, (unsigned long)rec.privilege, (unsigned long)rec.ok,
        (unsigned long)rec.median_exact_mask, (unsigned long)record.storage_bytes,
        (unsigned long)common.min, (unsigned long)common.median, (unsigned long)common.max);
    return;
  }
  if (part != 7 && rec.valid == 0) return;

  switch (part) {
  case 1:
    if (mode == kPP) {
      const auto &rtt = stats[kFullRoundtrip];
      const auto &start = stats[kT0ToT1];
      const auto &end = stats[kT5OutToT6];
      BOARD::diag_printf(
          "[INLINE-CNT] mode=%s api=%lu measured_rtt(t0->t6)=%lu/%lu/%lu "
          "t0->t1_call=%lu/%lu/%lu t5_out->t6=%lu/%lu/%lu\n",
          name, api, (unsigned long)rtt.min, (unsigned long)rtt.median, (unsigned long)rtt.max,
          (unsigned long)start.min, (unsigned long)start.median, (unsigned long)start.max,
          (unsigned long)end.min, (unsigned long)end.median, (unsigned long)end.max);
    } else {
      // U caller: t0 and t6 are outside what an unprivileged caller can stamp (CYCCNT is not
      // readable from U). Nothing is estimated from the P->P edges; the measured common span
      // (t1_call->t5_out, printed on the header line) is the only U-side round-trip figure.
      BOARD::diag_printf("[INLINE-CNT] mode=%s api=%lu measured_rtt(t0->t6)=n/a "
                         "(U caller: CYCCNT not readable unprivileged) "
                         "t0->t1_call=n/a t5_out->t6=n/a\n", name, api);
    }
    break;

  case 2: {
    const auto &call_dispatch = stats[kT1ToT2In];
    const auto &call_body = stats[kT2Body];
    const auto &exit_dispatch = stats[kT1ExitToT5In];
    const auto &exit_body = stats[kT5Body];
    BOARD::diag_printf(
        "[INLINE-CNT] mode=%s api=%lu t1_call->t2_in=%lu/%lu/%lu t2_in->t2_out=%lu/%lu/%lu "
        "t1_exit->t5_in=%lu/%lu/%lu t5_in->t5_out=%lu/%lu/%lu\n",
        name, api, (unsigned long)call_dispatch.min, (unsigned long)call_dispatch.median,
        (unsigned long)call_dispatch.max, (unsigned long)call_body.min,
        (unsigned long)call_body.median, (unsigned long)call_body.max,
        (unsigned long)exit_dispatch.min, (unsigned long)exit_dispatch.median,
        (unsigned long)exit_dispatch.max, (unsigned long)exit_body.min,
        (unsigned long)exit_body.median, (unsigned long)exit_body.max);
    break;
  }

  case 3: {
    const auto &callee_entry = stats[kT2OutToT3];
    if (mode == kUU) {
      BOARD::diag_printf("[INLINE-CNT] mode=%s api=%lu merged(t2_out->t1_exit)=%lu/%lu/%lu "
                         "t3=n/a t4=n/a\n",
          name, api, (unsigned long)callee_entry.min, (unsigned long)callee_entry.median,
          (unsigned long)callee_entry.max);
    } else {
      const auto &callee = stats[kT3ToT4];
      const auto &callee_trap = stats[kT4ToT1Exit];
      BOARD::diag_printf(
          "[INLINE-CNT] mode=%s api=%lu t2_out->t3=%lu/%lu/%lu t3->t4=%lu/%lu/%lu "
          "t4->t1_exit=%lu/%lu/%lu\n",
          name, api, (unsigned long)callee_entry.min, (unsigned long)callee_entry.median,
          (unsigned long)callee_entry.max, (unsigned long)callee.min,
          (unsigned long)callee.median, (unsigned long)callee.max,
          (unsigned long)callee_trap.min, (unsigned long)callee_trap.median,
          (unsigned long)callee_trap.max);
    }
    break;
  }

  case 6: {
    // Consecutive-call period (t1_call[i+1] - t1_call[i]). It is the round trip plus the loop
    // term of measure_periods; the difference is not computed here. Same loop body for all
    // conditions; the U conditions also include the controller's outer call_parent SVC.
    const auto &period = stats[kPeriod];
    BOARD::diag_printf(
        "[INLINE-CNT] mode=%s api=%lu period(t1_call->next t1_call)=%lu/%lu/%lu cyc "
        "periods=%lu/%lu (block=%lu, blocks=%lu, loop=round-trip+loop-term) %s\n",
        name, api, (unsigned long)period.min, (unsigned long)period.median,
        (unsigned long)period.max, (unsigned long)rec.periods, (unsigned long)kPeriodExpected,
        (unsigned long)kPeriodBlockLen, (unsigned long)kPeriodBlocks,
        (rec.median_exact_mask & (1u << kPeriod)) ? "exact-median" : "coarse-median");
    break;
  }

  case 7: {
    const auto &lr = rec.loop;
    const auto net = svc_inline_cnt::compute_loop_net(
        lr.call_cycles, lr.empty_cycles, record.rounds,
        lr.call_writes, lr.empty_writes, lr.call_dsb, lr.empty_dsb);
    const unsigned long loop_priv = (lr.flags & kLoopFlagPrivilegeOk) != 0u ? 1ul : 0ul;
    const unsigned long loop_ok = ((lr.flags & kLoopFlagOk) != 0u && net.valid) ? 1ul : 0ul;
    if (mode == kPP) {
      const auto &rtt = stats[kFullRoundtrip];
      BOARD::diag_printf(
          "[INLINE-CNT] mode=%s api=%lu loop N=%lu total=%lu empty=%lu net=%lu "
          "per_rt=%lu.%lu (%lu+%lu/%lu) cyc mpu_writes/rt=%lu.%lu (call=%lu empty=%lu) "
          "dsb/rt=%lu.%lu (call=%lu empty=%lu) direct=%lu/%lu generic=%lu priv=%lu ok=%lu "
          "| t0->t6=%lu/%lu/%lu cyc\n",
          name, api, (unsigned long)record.rounds,
          (unsigned long)lr.call_cycles, (unsigned long)lr.empty_cycles,
          (unsigned long)net.net_cycles,
          (unsigned long)net.per_call_int, (unsigned long)net.per_call_frac,
          (unsigned long)net.per_call_whole, (unsigned long)net.per_call_rem,
          (unsigned long)record.rounds,
          (unsigned long)net.writes_int, (unsigned long)net.writes_frac,
          (unsigned long)lr.call_writes, (unsigned long)lr.empty_writes,
          (unsigned long)net.dsb_int, (unsigned long)net.dsb_frac,
          (unsigned long)lr.call_dsb, (unsigned long)lr.empty_dsb,
          (unsigned long)lr.direct_calls, (unsigned long)lr.executed_calls,
          (unsigned long)lr.generic_hits, loop_priv, loop_ok,
          (unsigned long)rtt.min, (unsigned long)rtt.median, (unsigned long)rtt.max);
    } else {
      BOARD::diag_printf(
          "[INLINE-CNT] mode=%s api=%lu loop N=%lu total=%lu empty=%lu net=%lu "
          "per_rt=%lu.%lu (%lu+%lu/%lu) cyc mpu_writes/rt=%lu.%lu (call=%lu empty=%lu) "
          "dsb/rt=%lu.%lu (call=%lu empty=%lu) direct=%lu/%lu generic=%lu priv=%lu ok=%lu\n",
          name, api, (unsigned long)record.rounds,
          (unsigned long)lr.call_cycles, (unsigned long)lr.empty_cycles,
          (unsigned long)net.net_cycles,
          (unsigned long)net.per_call_int, (unsigned long)net.per_call_frac,
          (unsigned long)net.per_call_whole, (unsigned long)net.per_call_rem,
          (unsigned long)record.rounds,
          (unsigned long)net.writes_int, (unsigned long)net.writes_frac,
          (unsigned long)lr.call_writes, (unsigned long)lr.empty_writes,
          (unsigned long)net.dsb_int, (unsigned long)net.dsb_frac,
          (unsigned long)lr.call_dsb, (unsigned long)lr.empty_dsb,
          (unsigned long)lr.direct_calls, (unsigned long)lr.executed_calls,
          (unsigned long)lr.generic_hits, loop_priv, loop_ok);
    }
    break;
  }

  default: {
    const bool call = part == 4;
    const size_t native = call ? kCallNativeWindow : kExitNativeWindow;
    const size_t resume = native + 1u;
    const auto &native_stat = stats[kCallNative + native];
    const auto &resume_stat = stats[kCallNative + resume];
    // Per round trip: every MPU window (call native/resume and exit native/resume) summed,
    // divided by the measured rounds. Counts come from the stores executed in region_program.
    const uint32_t rt_writes = svc_inline_cnt::round_trip_writes(rec);
    const uint32_t rt_dsb = svc_inline_cnt::round_trip_dsb(rec);
    BOARD::diag_printf(
        "[INLINE-CNT] mode=%s api=%lu MPU %s_native=%lu/%lu/%lu writes_total=%lu dsb_total=%lu "
        "%s_resume=%lu/%lu/%lu writes_total=%lu dsb_total=%lu writes_per_rt=%lu dsb_per_rt=%lu\n",
        name, api, call ? "call" : "exit",
        (unsigned long)native_stat.min, (unsigned long)native_stat.median,
        (unsigned long)native_stat.max, (unsigned long)rec.writes[native], (unsigned long)rec.dsb[native],
        call ? "call" : "exit", (unsigned long)resume_stat.min, (unsigned long)resume_stat.median,
        (unsigned long)resume_stat.max, (unsigned long)rec.writes[resume], (unsigned long)rec.dsb[resume],
        (unsigned long)(rt_writes / rec.valid), (unsigned long)(rt_dsb / rec.valid));
    break;
  }
  }
}

} // namespace

void rp2350_svc_inline_cnt() {
  if (BOARD::core_num() != 0) return;
  if (!ARCH::cycle_counter_enable()) {
    record_check("rp2350_svc_inline_cnt: DWT cycle counter enabled", false, 0, 1);
    return;
  }

  bool pp_timed_out = false;
  const bool pp_ok = run_pp(pp_timed_out);
  bool pp_loop_ok = false, up_ok = false, uu_ok = false;
  // A still-live P controller owns the shared scratch and histogram workspace.
  if (!pp_timed_out) run_loop_and_u_modes(pp_loop_ok, up_ok, uu_ok);
  run_mpu_microbench();
  record_check("rp2350_svc_inline_cnt: P->P setup and spawn", pp_ok && pp_loop_ok, pp_ok && pp_loop_ok, 1u);
  record_check("rp2350_svc_inline_cnt: U->P setup", up_ok, up_ok, 1u);
  record_check("rp2350_svc_inline_cnt: U->U setup", uu_ok, uu_ok, 1u);
  record_check("rp2350_svc_inline_cnt: mpu bench restored", g_mpu_bench_restored,
               g_mpu_bench_restored ? 1u : 0u, 1u);

  const char *const names[] = {
      "rp2350_svc_inline_cnt: P->P API 4 samples",
      "rp2350_svc_inline_cnt: P->P API 33 samples",
      "rp2350_svc_inline_cnt: U->P API 4 samples",
      "rp2350_svc_inline_cnt: U->P API 33 samples",
      "rp2350_svc_inline_cnt: U->U API 4 samples",
      "rp2350_svc_inline_cnt: U->U API 33 samples",
  };
  const char *const loop_names[] = {
      "rp2350_svc_inline_cnt: P->P API 4 loop",
      "rp2350_svc_inline_cnt: P->P API 33 loop",
      "rp2350_svc_inline_cnt: U->P API 4 loop",
      "rp2350_svc_inline_cnt: U->P API 33 loop",
      "rp2350_svc_inline_cnt: U->U API 4 loop",
      "rp2350_svc_inline_cnt: U->U API 33 loop",
  };
  const auto &record = shizuku_rp2350_svc_inline_cnt_record;
  for (size_t i = 0; i < kConditionCount; ++i) {
    const auto &rec = record.conditions[i];
    // Every measured round must have gone through the direct path (exit captured) with the
    // caller and callee privilege as expected; otherwise the condition fails.
    const bool direct_path = rec.direct == kRounds && rec.privilege == kRounds;
    record_check(names[i], rec.ok != 0 && direct_path, rec.valid, kRounds);

    const auto &lr = rec.loop;
    const bool loop_ok = (lr.flags & kLoopFlagOk) != 0u &&
                         (lr.flags & kLoopFlagPrivilegeOk) != 0u &&
                         (lr.flags & kLoopFlagNetValid) != 0u &&
                         lr.valid_samples == kLoopSamples &&
                         lr.direct_calls == kRounds &&
                         lr.generic_hits == 0u &&
                         lr.executed_calls == kRounds;
    record_check(loop_names[i], loop_ok, lr.executed_calls, kRounds);
  }

  for (uint32_t i = 0; i < kTotalReportLines; ++i) {
    if (i < kReportLines) {
      emit_line(i);
    } else {
      emit_mpu_bench_line(i - kReportLines);
    }
    if constexpr (requires { BOARD::diag_drain(); }) BOARD::diag_drain();
  }
}

void rp2350_svc_inline_cnt_replay() {
  static uint32_t cursor = 0;
  for (uint32_t n = 0; n < 2u; ++n) {
    if (cursor < kReportLines) {
      emit_line(cursor);
    } else {
      emit_mpu_bench_line(cursor - kReportLines);
    }
    cursor = (cursor + 1u) % kTotalReportLines;
  }
}

#else // SHIZUKU_RP2350_SVC_INLINE_LOOP (hook-free loop-only measurement)

namespace {

struct loop_condition_record_t {
  uint32_t call_cycles;
  uint32_t empty_cycles;
  uint16_t executed_calls;
  uint8_t valid_samples;
  uint8_t flags; // bit0: ok, bit1: privilege_ok, bit2: net_valid
  uint8_t route_precheck_ok;
  uint8_t callee_priv_ok;
  uint8_t reserved[2];
};

struct loop_only_record_t {
  uint32_t magic;
  uint32_t version;
  uint32_t rounds;
  uint32_t storage_bytes;
  loop_condition_record_t conditions[kConditionCount];
};

inline constexpr uint32_t kLoopMagic = 0x53494E4Cu; // "SINL"
inline constexpr uint32_t kLoopVersion = 1u;
static_assert(sizeof(loop_only_record_t) <= kMaxStorageBytes,
              "svc_inline_loop static storage must fit within 4 KiB");

__attribute__((used)) volatile loop_only_record_t g_svc_inline_loop_record = {
    .magic = kLoopMagic,
    .version = kLoopVersion,
    .rounds = kRounds,
    .storage_bytes = static_cast<uint32_t>(sizeof(loop_only_record_t)),
    .conditions = {},
};

[[gnu::always_inline]] inline uint32_t loop_read_cyccnt() {
  return *reinterpret_cast<volatile uint32_t *>(kDwtCyccntAddress);
}

SHIZUKU_HOT uintptr_t inline_cnt_p_priv_probe(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  uint32_t control = 0;
  asm volatile("mrs %0, control" : "=r"(control));
  return control;
}

uintptr_t inline_cnt_loop_setup(uintptr_t packed, uintptr_t, uintptr_t, uintptr_t) {
  const uintptr_t child_id = packed >> 2;
  const bool u_callee = (packed & 1u) != 0u;
  const bool priv_probe = (packed & 2u) != 0u;
  const uintptr_t entry = priv_probe
      ? (u_callee ? reinterpret_cast<uintptr_t>(&inline_cnt_u_priv_probe)
                  : method_entry<ARCH, &inline_cnt_p_priv_probe>())
      : (u_callee ? reinterpret_cast<uintptr_t>(&inline_cnt_u_child_worker)
                  : method_entry<ARCH, &inline_cnt_leaf>());
  const uintptr_t flags = OBJECT_REPLACE | (u_callee ? OBJECT_UNPRIVILEGED : 0u);
  return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                       child_id, entry, flags).error;
}

bool verify_direct_route_preconditions(uintptr_t parent_id, uintptr_t child_id,
                                       uint32_t desc_index, bool u_caller, bool u_callee,
                                       const void *parent_stub, const void *child_stub) {
  if (svc_direct_of(kApi4) != svc_direct_kind::CALL_METHOD ||
      svc_direct_of(kApi33) != svc_direct_kind::CALL_DESCRIPTOR ||
      svc_direct_of(kApi2) != svc_direct_kind::EXIT_METHOD) {
    return false;
  }
  const uint32_t kobj_id = static_cast<uint32_t>(KERNEL_OBJECT::KERNEL_OBJECT_ID);
  if (kernel_instance.svc_handler_object() != kobj_id ||
      !kernel_instance.svc_native_route()) {
    return false;
  }
  if (kernel_object_instance.object_parent_handler(static_cast<uint32_t>(parent_id)) != kobj_id ||
      kernel_object_instance.object_parent_handler(static_cast<uint32_t>(child_id)) != kobj_id) {
    return false;
  }
  const uintptr_t h_entry = kernel_instance.object_handler_entry();
  if (!kernel_instance.is_native_activation(static_cast<uint32_t>(object_kind::PLAIN),
                                            static_cast<uint32_t>(parent_id), kobj_id, h_entry) ||
      !kernel_instance.is_native_activation(static_cast<uint32_t>(object_kind::PLAIN),
                                            static_cast<uint32_t>(child_id), kobj_id, h_entry)) {
    return false;
  }
  if (kernel_object_instance.object_protection(parent_id) !=
          (u_caller ? shizuku::PROTECTION_UNPRIVILEGED
                    : shizuku::PROTECTION_PRIVILEGED) ||
      kernel_object_instance.object_protection(child_id) !=
          (u_callee ? shizuku::PROTECTION_UNPRIVILEGED
                    : shizuku::PROTECTION_PRIVILEGED)) {
    return false;
  }
  const uintptr_t expect_parent_stub =
      (reinterpret_cast<uintptr_t>(parent_stub) + ARCH::stub_image_call_entry_offset()) | 1u;
  const uintptr_t expect_child_stub =
      (reinterpret_cast<uintptr_t>(child_stub) + ARCH::stub_image_call_entry_offset()) | 1u;
  if (ARCH::object_call_entry(static_cast<uint32_t>(parent_id)) != expect_parent_stub ||
      ARCH::object_call_entry(static_cast<uint32_t>(child_id)) != expect_child_stub) {
    return false;
  }
  KERNEL_OBJECT::descriptor_snapshot desc;
  return kernel_object_instance.snapshot_descriptor(static_cast<uint32_t>(parent_id),
                                                    desc_index, desc) == object_error::OK &&
         desc.view.id == child_id && desc.view.native_route &&
         desc.view.parent_handler_object == kobj_id && desc.view.privileged == !u_callee;
}

void measure_loop_hookfree(uintptr_t parent_id, bool u_caller, bool route_ok,
                           bool callee_priv_ok, uintptr_t empty_cmd, uintptr_t call_cmd,
                           volatile uint32_t *data, volatile loop_condition_record_t &out) {
  const auto call_parent = [&](uintptr_t cmd) {
    return ARCH::syscall(kApi4, parent_id, METHOD_MAIN, cmd);
  };
  data[kSlotRounds] = kRounds;
  // Warm up instruction/branch state and MPU shadow before taking the kLoopSamples minima.
  (void)call_parent(empty_cmd);
  (void)call_parent(call_cmd);

  uint32_t min_empty_cyc = UINT32_MAX;
  uint32_t min_call_cyc = UINT32_MAX;
  uint32_t win_executed_calls = 0u;
  uint32_t pair_valid = 0u;
  bool all_ok = true;
  bool all_priv_ok = callee_priv_ok;

  for (uint32_t rep = 0; rep < kLoopSamples; ++rep) {
    data[kSlotLoopVal] = 0u;
    data[kSlotLoopErr] = UINT32_MAX;
    data[kSlotLoopRounds] = 0u;
    data[kSlotLoopCtrlBefore] = kControlUnset;
    data[kSlotLoopCtrlAfter] = kControlUnset;
    const uint32_t e0 = loop_read_cyccnt();
    const auto e_outer = call_parent(empty_cmd);
    const uint32_t e1 = loop_read_cyccnt();
    const uint32_t e_val = data[kSlotLoopVal];
    const uint32_t e_err = data[kSlotLoopErr];
    const uint32_t e_rounds = data[kSlotLoopRounds];
    const uint32_t e_ctrl_b = data[kSlotLoopCtrlBefore];
    const uint32_t e_ctrl_a = data[kSlotLoopCtrlAfter];
    const bool e_priv = e_ctrl_b != kControlUnset && e_ctrl_a != kControlUnset &&
                        (e_ctrl_b & 1u) == u_caller &&
                        (e_ctrl_a & 1u) == u_caller;
    const bool e_ok = delta_valid(e0, e1) && e_outer.error == kOk && e_outer.value == kRounds &&
                      e_val == kRounds && e_err == kOk && e_rounds == kRounds && e_priv;

    data[kSlotLoopVal] = 0u;
    data[kSlotLoopErr] = UINT32_MAX;
    data[kSlotLoopRounds] = 0u;
    data[kSlotLoopCtrlBefore] = kControlUnset;
    data[kSlotLoopCtrlAfter] = kControlUnset;
    const uint32_t c0 = loop_read_cyccnt();
    const auto c_outer = call_parent(call_cmd);
    const uint32_t c1 = loop_read_cyccnt();
    const uint32_t c_val = data[kSlotLoopVal];
    const uint32_t c_err = data[kSlotLoopErr];
    const uint32_t c_rounds = data[kSlotLoopRounds];
    const uint32_t c_ctrl_b = data[kSlotLoopCtrlBefore];
    const uint32_t c_ctrl_a = data[kSlotLoopCtrlAfter];
    const bool c_priv = c_ctrl_b != kControlUnset && c_ctrl_a != kControlUnset &&
                        (c_ctrl_b & 1u) == u_caller &&
                        (c_ctrl_a & 1u) == u_caller;
    const bool c_ok = delta_valid(c0, c1) && c_outer.error == kOk && c_outer.value == kRounds &&
                      c_val == kRounds && c_err == kOk && c_rounds == kRounds && c_priv;

    if (!e_priv || !c_priv) all_priv_ok = false;
    if (e_ok && c_ok) {
      ++pair_valid;
      const uint32_t e_cyc = e1 - e0;
      const uint32_t c_cyc = c1 - c0;
      if (e_cyc < min_empty_cyc) min_empty_cyc = e_cyc;
      if (c_cyc < min_call_cyc) {
        min_call_cyc = c_cyc;
        win_executed_calls = c_val;
      }
    } else {
      all_ok = false;
      if (win_executed_calls == 0u) win_executed_calls = c_val;
    }
  }

  const bool samples_ok = all_ok && pair_valid == kLoopSamples;
  const loop_net_stat_t net = samples_ok
      ? compute_loop_net(min_call_cyc, min_empty_cyc, kRounds)
      : loop_net_stat_t{};

  out.call_cycles = samples_ok ? min_call_cyc : 0u;
  out.empty_cycles = samples_ok ? min_empty_cyc : 0u;
  out.executed_calls = saturating_u16(win_executed_calls);
  out.valid_samples = static_cast<uint8_t>(pair_valid);
  uint8_t flags = 0u;
  if (samples_ok) flags |= kLoopFlagOk;
  if (all_priv_ok) flags |= kLoopFlagPrivilegeOk;
  if (net.valid) flags |= kLoopFlagNetValid;
  out.flags = flags;
  out.route_precheck_ok = route_ok ? 1u : 0u;
  out.callee_priv_ok = callee_priv_ok ? 1u : 0u;
}

bool run_mode_worker_loop(mode_index mode, const void *parent_stub, const void *child_stub,
                          volatile uint32_t *data) {
  const bool u_caller = mode != kPP;
  const bool u_callee = mode == kUU;
  const uintptr_t parent_id = u_caller ? OBJECT_INLINE_U_PARENT : OBJECT_INLINE_PARENT;
  const uintptr_t child_id = u_caller ? OBJECT_INLINE_U_CHILD : OBJECT_INLINE_CHILD;
  data[kSlotChild] = child_id;
  data[kSlotDesc] = 0u;
  data[kSlotRounds] = kRounds;

  const auto create_parent = [&](uintptr_t entry, uintptr_t flags) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                         parent_id, entry, flags | OBJECT_REPLACE);
  };
  const auto call_parent = [&](uintptr_t command) {
    return ARCH::syscall(kApi4, parent_id, METHOD_MAIN, command);
  };

  // Phase 1 (outside timed loop): verify callee privilege for both API 4 and API 33.
  if (create_parent(method_entry<ARCH, &inline_cnt_loop_setup>(), 0).error != kOk) return false;
  const auto probe_child = call_parent((child_id << 2) | (u_callee ? 1u : 0u) | 2u);
  if (probe_child.error != kOk || probe_child.value != kOk) return false;
  if (create_parent(reinterpret_cast<uintptr_t>(&inline_cnt_loop_parent_worker),
                    u_caller ? OBJECT_UNPRIVILEGED : 0u).error != kOk) return false;

  const bool parent_stub_ok = ARCH::register_object_stubs(parent_id, parent_stub);
  const bool child_stub_ok = ARCH::register_object_stubs(child_id, child_stub);
  if (!parent_stub_ok || !child_stub_ok) {
    ARCH::uninstall_object_stubs(parent_id);
    ARCH::uninstall_object_stubs(child_id);
    return false;
  }

  const auto probe_desc = call_parent(kCmdCreateDescriptor);
  bool callee_priv_4_ok = false;
  bool callee_priv_33_ok = false;
  if (probe_desc.error == kOk && probe_desc.value == kOk &&
      verify_direct_route_preconditions(parent_id, child_id, data[kSlotDesc],
                                        u_caller, u_callee, parent_stub, child_stub)) {
    data[kSlotSingle4Val] = kControlUnset;
    data[kSlotSingle4Err] = UINT32_MAX;
    const auto s4 = call_parent(kCmdSingleApi4);
    callee_priv_4_ok = s4.error == kOk && s4.value == 1u &&
                       data[kSlotSingle4Err] == kOk &&
                       data[kSlotSingle4Val] != kControlUnset &&
                       (data[kSlotSingle4Val] & 1u) == (u_callee ? 1u : 0u);

    data[kSlotSingle33Val] = kControlUnset;
    data[kSlotSingle33Err] = UINT32_MAX;
    const auto s33 = call_parent(kCmdSingleApi33);
    callee_priv_33_ok = s33.error == kOk && s33.value == 1u &&
                        data[kSlotSingle33Err] == kOk &&
                        data[kSlotSingle33Val] != kControlUnset &&
                        (data[kSlotSingle33Val] & 1u) == (u_callee ? 1u : 0u);
  }

  // Phase 2: replace child with the clean 2-instruction timed worker and re-verify route.
  bool setup_ok = false;
  if (create_parent(method_entry<ARCH, &inline_cnt_loop_setup>(), 0).error == kOk) {
    const auto child = call_parent((child_id << 2) | (u_callee ? 1u : 0u));
    if (child.error == kOk && child.value == kOk &&
        create_parent(reinterpret_cast<uintptr_t>(&inline_cnt_loop_parent_worker),
                      u_caller ? OBJECT_UNPRIVILEGED : 0u).error == kOk) {
      const auto desc = call_parent(kCmdCreateDescriptor);
      setup_ok = desc.error == kOk && desc.value == kOk;
      if (setup_ok) {
        const bool route_ok = verify_direct_route_preconditions(
            parent_id, child_id, data[kSlotDesc], u_caller, u_callee, parent_stub, child_stub);
        const bool priv_ok[kApisPerMode] = {callee_priv_4_ok, callee_priv_33_ok};
        for (size_t api_index = 0; api_index < kApisPerMode; ++api_index) {
          const bool descriptor = api_index == 1;
          const uintptr_t empty_cmd = descriptor ? kCmdEmptyApi33 : kCmdEmptyApi4;
          const uintptr_t call_cmd = descriptor ? kCmdCallApi33 : kCmdCallApi4;
          auto &out = g_svc_inline_loop_record.conditions[mode * kApisPerMode + api_index];
          measure_loop_hookfree(parent_id, u_caller, route_ok, priv_ok[api_index],
                                empty_cmd, call_cmd, data, out);
        }
      }
    }
  }

  ARCH::uninstall_object_stubs(parent_id);
  ARCH::uninstall_object_stubs(child_id);
  return setup_ok;
}

void run_loop_only_modes(bool &pp_loop_ok, bool &up_ok, bool &uu_ok) {
  const u_cost_sram::range code{
      u_cost_sram::code_address(reinterpret_cast<uintptr_t>(&inline_cnt_u_code_begin)),
      reinterpret_cast<uintptr_t>(inline_cnt_u_code_end)};
  const u_cost_sram::range pool{reinterpret_cast<uintptr_t>(inline_cnt_stub_pool_begin),
                               reinterpret_cast<uintptr_t>(inline_cnt_stub_pool_end)};
  const size_t image_bytes = ARCH::stub_image_bytes();
  const size_t granule = u_cost_sram::granule;
  const size_t stride = (image_bytes + granule - 1u) & ~(granule - 1u);
  if (!u_cost_sram::covers(code, pool) || !u_cost_sram::aligned(pool) ||
      image_bytes == 0u || stride > (pool.end - pool.begin) / 2u) return;
  auto *const parent_stub = reinterpret_cast<void *>(pool.begin);
  auto *const child_stub = reinterpret_cast<void *>(pool.begin + stride);

  const uintptr_t entries[] = {
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_parent_worker),
      reinterpret_cast<uintptr_t>(&inline_cnt_u_child_worker),
      reinterpret_cast<uintptr_t>(&inline_cnt_u_priv_probe),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_empty_api4),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_call_api4),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_empty_api33),
      reinterpret_cast<uintptr_t>(&inline_cnt_loop_call_api33),
      reinterpret_cast<uintptr_t>(parent_stub),
      reinterpret_cast<uintptr_t>(child_stub),
  };
  const uintptr_t p_data = reinterpret_cast<uintptr_t>(u_cost_p_data_pool);
  const uintptr_t c_data = reinterpret_cast<uintptr_t>(u_cost_c_data_pool);
  const uintptr_t record = reinterpret_cast<uintptr_t>(&g_svc_inline_loop_record);
  const u_cost_sram::range protected_ranges[] = {
      {p_data, p_data + sizeof(u_cost_p_data_pool)},
      {c_data, c_data + sizeof(u_cost_c_data_pool)},
      {record, record + sizeof(loop_only_record_t)},
  };
  if (u_cost_sram::check_code_window(code, {CHIP::kSramBase, CHIP::kSramEnd},
                                   entries, protected_ranges) != u_cost_sram::verdict::ok ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_PARENT, p_data, p_data + sizeof(u_cost_p_data_pool), 0, 0) ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_CHILD, c_data, c_data + sizeof(u_cost_c_data_pool), 0, 0) ||
      !ARCH::copy_stub_image(parent_stub, image_bytes) ||
      !ARCH::copy_stub_image(child_stub, image_bytes)) return;

  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  for (size_t i = 0; i < sizeof(u_cost_p_data_pool) / sizeof(uint32_t); ++i) {
    data[i] = 0u;
  }

  pp_loop_ok = run_mode_worker_loop(kPP, parent_stub, child_stub, data);

  const auto sync_mpu = [] { asm volatile("dsb\nisb" ::: "memory"); };
  u_cost_sram::scoped_code_window<ARCH, decltype(sync_mpu)> code_scope(code, sync_mpu);
  up_ok = run_mode_worker_loop(kUP, parent_stub, child_stub, data);
  uu_ok = run_mode_worker_loop(kUU, parent_stub, child_stub, data);
}

void emit_loop_line(size_t condition) {
  const size_t mode = condition / kApisPerMode;
  const size_t api_index = condition % kApisPerMode;
  const char *const mode_name[] = {"P->P", "U->P", "U->U"};
  const char *const name = mode_name[mode];
  const unsigned long api = api_index == 0 ? kApi4 : kApi33;
  const auto &record = g_svc_inline_loop_record;
  const auto &rec = record.conditions[condition];
  const auto net = svc_inline_cnt::compute_loop_net(rec.call_cycles, rec.empty_cycles, record.rounds);
  const unsigned long loop_priv =
      ((rec.flags & kLoopFlagPrivilegeOk) != 0u && rec.callee_priv_ok != 0u) ? 1ul : 0ul;
  const unsigned long loop_ok =
      ((rec.flags & kLoopFlagOk) != 0u && net.valid && rec.route_precheck_ok != 0u) ? 1ul : 0ul;
  BOARD::diag_printf(
      "[INLINE-CNT] mode=%s api=%lu loop N=%lu total=%lu empty=%lu net=%lu "
      "per_rt=%lu.%lu (%lu+%lu/%lu) cyc executed=%lu/%lu route_precheck=%lu "
      "callee_priv=%lu priv=%lu ok=%lu mem=%luB (hookfree=1)\n",
      name, api, (unsigned long)record.rounds,
      (unsigned long)rec.call_cycles, (unsigned long)rec.empty_cycles,
      (unsigned long)net.net_cycles,
      (unsigned long)net.per_call_int, (unsigned long)net.per_call_frac,
      (unsigned long)net.per_call_whole, (unsigned long)net.per_call_rem,
      (unsigned long)record.rounds,
      (unsigned long)rec.executed_calls, (unsigned long)record.rounds,
      (unsigned long)rec.route_precheck_ok, (unsigned long)rec.callee_priv_ok,
      loop_priv, loop_ok, (unsigned long)record.storage_bytes);
}

} // namespace

void rp2350_svc_inline_cnt() {
  if (BOARD::core_num() != 0) return;
  if (!ARCH::cycle_counter_enable()) {
    record_check("rp2350_svc_inline_loop: DWT cycle counter enabled", false, 0, 1);
    return;
  }

  bool pp_loop_ok = false, up_ok = false, uu_ok = false;
  run_loop_only_modes(pp_loop_ok, up_ok, uu_ok);
  record_check("rp2350_svc_inline_loop: P->P setup", pp_loop_ok, pp_loop_ok, 1u);
  record_check("rp2350_svc_inline_loop: U->P setup", up_ok, up_ok, 1u);
  record_check("rp2350_svc_inline_loop: U->U setup", uu_ok, uu_ok, 1u);

  const char *const loop_names[] = {
      "rp2350_svc_inline_loop: P->P API 4 loop",
      "rp2350_svc_inline_loop: P->P API 33 loop",
      "rp2350_svc_inline_loop: U->P API 4 loop",
      "rp2350_svc_inline_loop: U->P API 33 loop",
      "rp2350_svc_inline_loop: U->U API 4 loop",
      "rp2350_svc_inline_loop: U->U API 33 loop",
  };
  const auto &record = g_svc_inline_loop_record;
  for (size_t i = 0; i < kConditionCount; ++i) {
    const auto &rec = record.conditions[i];
    const bool loop_ok = (rec.flags & kLoopFlagOk) != 0u &&
                         (rec.flags & kLoopFlagPrivilegeOk) != 0u &&
                         (rec.flags & kLoopFlagNetValid) != 0u &&
                         rec.route_precheck_ok != 0u &&
                         rec.callee_priv_ok != 0u &&
                         rec.valid_samples == kLoopSamples &&
                         rec.executed_calls == kRounds;
    record_check(loop_names[i], loop_ok, rec.executed_calls, kRounds);
  }

  for (size_t i = 0; i < kConditionCount; ++i) {
    emit_loop_line(i);
    if constexpr (requires { BOARD::diag_drain(); }) BOARD::diag_drain();
  }
}

void rp2350_svc_inline_cnt_replay() {
  static uint32_t cursor = 0;
  for (uint32_t n = 0; n < 2u; ++n) {
    emit_loop_line(cursor);
    cursor = (cursor + 1u) % kConditionCount;
  }
}

#endif // SHIZUKU_RP2350_SVC_INLINE_CNT

} // namespace shizuku::selftest

#else // !((SHIZUKU_RP2350_SVC_INLINE_CNT || SHIZUKU_RP2350_SVC_INLINE_LOOP) && defined(__ARM_ARCH_8M_MAIN__))

namespace shizuku::selftest {
void rp2350_svc_inline_cnt() {}
void rp2350_svc_inline_cnt_replay() {}
} // namespace shizuku::selftest

#endif
