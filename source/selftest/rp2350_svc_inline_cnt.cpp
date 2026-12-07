// ===========================================================================
//  RP2350 (ARMv8-M): P->P, U->P and U->U IPC cycle breakdown (API 4 & 33)
// ===========================================================================
//  --config=svc_inline_cnt measures the common handler window for all three
//  modes. The P caller also timestamps both thread-side boundaries.

#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"
#include "shizuku/u_cost_sram_window.hpp"

#include <cstdint>

#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

extern "C" {
__attribute__((used)) volatile shizuku_svc_inline_cnt_record_t shizuku_rp2350_svc_inline_cnt_record = {
    .magic = shizuku::svc_inline_cnt::kMagic,
    .version = shizuku::svc_inline_cnt::kVersion,
    .rounds = shizuku::svc_inline_cnt::kRounds,
    .storage_bytes = static_cast<uint32_t>(shizuku::svc_inline_cnt::kTotalStaticStorageBytes),
    .conditions = {},
};

shizuku::svc_inline_cnt::workspace_t g_svc_inline_cnt_workspace = {};

// The boot selftest runs rp2350_u_cost before this fixture. Its code and stub
// pool are idle here, and its per-object data windows belong to the same IDs.
uintptr_t u_cost_parent_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
uintptr_t u_cost_child_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
void u_cost_code_begin();
extern const char u_cost_code_end[];
extern unsigned char u_cost_stub_pool_begin[];
extern unsigned char u_cost_stub_pool_end[];
} // extern "C"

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
constexpr uintptr_t kApi4 = static_cast<uintptr_t>(object_api::CALL_METHOD);
constexpr uintptr_t kApi33 = static_cast<uintptr_t>(object_api::CALL_METHOD_DESCRIPTOR);
constexpr uintptr_t kOk = static_cast<uintptr_t>(object_error::OK);
constexpr uintptr_t kSampleArg = 41u;
constexpr uintptr_t kSampleReply = 42u;
constexpr uint32_t kControlUnset = UINT32_MAX;
constexpr size_t kWindowCount = kExitResumeWindow + 1u;

enum mode_index : size_t { kPP, kUP, kUU, kModeCount };
constexpr size_t kApisPerMode = 2;
constexpr size_t kConditionCount = kModeCount * kApisPerMode;
static_assert(sizeof(record_t::conditions) / sizeof(api_record_t) == kConditionCount);

// Single-call commands and the child-id slot from u_cost_parent_worker.
constexpr uintptr_t kUCreateDescriptor = 4u;
constexpr uintptr_t kUCallApi4 = 14u;
constexpr uintptr_t kUCallApi33 = 17u;
constexpr size_t kUChildSlot = 0u;
constexpr size_t kUApi4ValueSlot = 10u;
constexpr size_t kUApi33ValueSlot = 15u;

volatile bool g_inline_cnt_done = false;
volatile bool g_inline_cnt_setup_ok = false;

SHIZUKU_HOT uintptr_t inline_cnt_leaf(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  return arg + 1u;
}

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
      "sub sp, sp, #64\n"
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
      "sub lr, lr, #64\n"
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
      :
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
  s.phase = kArmed;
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
  };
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
      good[j] = call_ok && snap.phase == kExitCaptured &&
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
        hist_record(g_svc_inline_cnt_workspace.hists[kPeriod], period);
      });
    }
    if (b == 0) {
      hist_init(g_svc_inline_cnt_workspace.hists[kPeriod],
                warm_min == UINT32_MAX ? 0u : warm_min);
    }
  }
}

template <typename CallFn>
void measure_api(const measurement_target &target, CallFn call, volatile api_record_t &out) {
  uint32_t warm_min[kIntervalCount];
  for (auto &value : warm_min) value = UINT32_MAX;

  uint32_t deltas[kIntervalCount] = {};
  uint32_t valid = 0, direct = 0, privilege = 0;
  uint32_t writes[kWindowCount] = {}, dsb[kWindowCount] = {};
  bool warmup_ok = true;

  for (uint32_t i = 0; i < kWarmupRounds + kRounds; ++i) {
    const bool warmup = i < kWarmupRounds;
    if (i == kWarmupRounds) {
      for (size_t k = 0; k < kIntervalCount; ++k) {
        hist_init(g_svc_inline_cnt_workspace.hists[k],
                  warm_min[k] == UINT32_MAX ? 0u : warm_min[k]);
      }
    }

    arm_sample(target);
    const bool call_ok = call();
    const scratch_t snap = stop_and_snapshot();
    const bool direct_ok = snap.phase == kExitCaptured;
    const bool privilege_ok = snap.call_control != kControlUnset &&
                              snap.exit_control != kControlUnset &&
                              (snap.call_control & 1u) == target.u_caller &&
                              (snap.exit_control & 1u) == target.u_callee;
    if (!warmup) {
      direct += direct_ok;
      privilege += privilege_ok;
    }
    if (!call_ok || !privilege_ok || !extract_sample(snap, target.u_caller, target.u_callee, deltas)) {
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

  uint32_t periods = 0;
  measure_periods(target, call, periods);
  uint32_t exact_mask = 0;
  for (size_t k = 0; k < kIntervalCount; ++k) {
    interval_stat_t stat{};
    bool exact = false;
    hist_finalize(g_svc_inline_cnt_workspace.hists[k], k == kPeriod ? periods : valid, stat, exact);
    // Warmup-based underflow estimates can land above every measured sample.
    if (!exact && stat.median > stat.max) stat.median = stat.max;
    out.intervals[k].min = stat.min;
    out.intervals[k].median = stat.median;
    out.intervals[k].max = stat.max;
    if (exact) exact_mask |= (1u << k);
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

uintptr_t inline_cnt_u_setup(uintptr_t u_callee, uintptr_t, uintptr_t, uintptr_t) {
  const uintptr_t entry = u_callee ? reinterpret_cast<uintptr_t>(&u_cost_child_worker)
                                   : method_entry<ARCH, &inline_cnt_leaf>();
  const uintptr_t flags = OBJECT_REPLACE | (u_callee ? OBJECT_UNPRIVILEGED : 0u);
  return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                       OBJECT_INLINE_U_CHILD, entry, flags).error;
}

bool run_u_mode(mode_index mode, const void *parent_stub, const void *child_stub,
                volatile uint32_t *data) {
  const bool u_callee = mode == kUU;
  const auto create_parent = [](uintptr_t entry, uintptr_t flags) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT),
                         OBJECT_INLINE_U_PARENT, entry, flags | OBJECT_REPLACE);
  };
  const auto call_parent = [](uintptr_t command) {
    return ARCH::syscall(kApi4, OBJECT_INLINE_U_PARENT, METHOD_MAIN, command);
  };

  // Set up the child under the future U caller's identity. The creator check
  // uses the parent ID, and replacing the caller retains that relationship.
  if (create_parent(method_entry<ARCH, &inline_cnt_u_setup>(), 0).error != kOk) return false;
  const auto child = call_parent(u_callee);
  if (child.error != kOk || child.value != kOk) return false;
  if (create_parent(reinterpret_cast<uintptr_t>(&u_cost_parent_worker),
                    OBJECT_UNPRIVILEGED).error != kOk) return false;

  const bool parent_stub_ok = ARCH::register_object_stubs(OBJECT_INLINE_U_PARENT, parent_stub);
  const bool child_stub_ok = u_callee
      ? ARCH::register_object_stubs(OBJECT_INLINE_U_CHILD, child_stub)
      : ARCH::register_inline_cnt_stub(OBJECT_INLINE_U_CHILD, &shizuku_svc_inline_cnt_call_entry);
  bool setup_ok = false;
  if (parent_stub_ok && child_stub_ok) {
    // The descriptor belongs to this U object generation and is kept in its
    // own table. The boot controller only requests setup and single calls.
    const auto desc = call_parent(kUCreateDescriptor);
    setup_ok = desc.error == kOk && desc.value == kOk;
    if (setup_ok) {
      for (size_t api_index = 0; api_index < kApisPerMode; ++api_index) {
        const bool descriptor = api_index == 1;
        const uintptr_t api = descriptor ? kApi33 : kApi4;
        const uintptr_t command = descriptor ? kUCallApi33 : kUCallApi4;
        const size_t value_slot = descriptor ? kUApi33ValueSlot : kUApi4ValueSlot;
        auto &out = shizuku_rp2350_svc_inline_cnt_record.conditions[mode * kApisPerMode + api_index];
        measure_api({OBJECT_INLINE_U_PARENT, OBJECT_INLINE_U_CHILD, api, true, u_callee},
                    [=] {
                      const auto outer = call_parent(command);
                      return outer.error == kOk && outer.value == 1u &&
                             data[value_slot] == kSampleReply && data[value_slot + 1] == kOk;
                    }, out);
      }
    }
  }
  ARCH::uninstall_object_stubs(OBJECT_INLINE_U_PARENT);
  ARCH::uninstall_object_stubs(OBJECT_INLINE_U_CHILD);
  return setup_ok;
}

void run_u_modes(bool &up_ok, bool &uu_ok) {
  const u_cost_sram::range code{
      u_cost_sram::code_address(reinterpret_cast<uintptr_t>(&u_cost_code_begin)),
      reinterpret_cast<uintptr_t>(u_cost_code_end)};
  const u_cost_sram::range pool{reinterpret_cast<uintptr_t>(u_cost_stub_pool_begin),
                               reinterpret_cast<uintptr_t>(u_cost_stub_pool_end)};
  const size_t image_bytes = ARCH::stub_image_bytes();
  const size_t granule = u_cost_sram::granule;
  const size_t stride = (image_bytes + granule - 1u) & ~(granule - 1u);
  if (!u_cost_sram::covers(code, pool) || !u_cost_sram::aligned(pool) ||
      image_bytes == 0u || stride > (pool.end - pool.begin) / 2u) return;
  auto *const parent_stub = reinterpret_cast<void *>(pool.begin);
  auto *const child_stub = reinterpret_cast<void *>(pool.begin + stride);

  const uintptr_t entries[] = {reinterpret_cast<uintptr_t>(&u_cost_parent_worker),
                               reinterpret_cast<uintptr_t>(&u_cost_child_worker)};
  const uintptr_t p_data = reinterpret_cast<uintptr_t>(u_cost_p_data_pool);
  const uintptr_t c_data = reinterpret_cast<uintptr_t>(u_cost_c_data_pool);
  const uintptr_t scratch = reinterpret_cast<uintptr_t>(&g_svc_inline_cnt_scratch);
  const u_cost_sram::range protected_ranges[] = {
      {p_data, p_data + sizeof(u_cost_p_data_pool)},
      {c_data, c_data + sizeof(u_cost_c_data_pool)},
      {scratch, scratch + sizeof(scratch_t)},
  };
  if (u_cost_sram::check_code_window(code, {CHIP::kSramBase, CHIP::kSramEnd},
                                   entries, protected_ranges) != u_cost_sram::verdict::ok ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_PARENT, p_data, p_data + sizeof(u_cost_p_data_pool), 0, 0) ||
      !ARCH::set_object_bounds(OBJECT_INLINE_U_CHILD, c_data, c_data + sizeof(u_cost_c_data_pool), 0, 0) ||
      !ARCH::copy_stub_image(parent_stub, image_bytes) ||
      !ARCH::copy_stub_image(child_stub, image_bytes)) return;

  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  data[kUChildSlot] = OBJECT_INLINE_U_CHILD;
  const auto sync_mpu = [] { asm volatile("dsb\nisb" ::: "memory"); };
  u_cost_sram::scoped_code_window<ARCH, decltype(sync_mpu)> code_scope(code, sync_mpu);
  up_ok = run_u_mode(kUP, parent_stub, child_stub, data);
  uu_ok = run_u_mode(kUU, parent_stub, child_stub, data);
}

constexpr uint32_t kLinesPerCondition = 7;
constexpr uint32_t kReportLines = kConditionCount * kLinesPerCondition;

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
  if (rec.valid == 0) return;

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

void rp2350_svc_inline_cnt() {
  if (BOARD::core_num() != 0) return;
  if (!ARCH::cycle_counter_enable()) {
    record_check("rp2350_svc_inline_cnt: DWT cycle counter enabled", false, 0, 1);
    return;
  }

  bool pp_timed_out = false;
  const bool pp_ok = run_pp(pp_timed_out);
  bool up_ok = false, uu_ok = false;
  // A still-live P controller owns the shared scratch and histogram workspace.
  if (!pp_timed_out) run_u_modes(up_ok, uu_ok);
  record_check("rp2350_svc_inline_cnt: P->P setup and spawn", pp_ok, pp_ok, 1u);
  record_check("rp2350_svc_inline_cnt: U->P setup", up_ok, up_ok, 1u);
  record_check("rp2350_svc_inline_cnt: U->U setup", uu_ok, uu_ok, 1u);

  const char *const names[] = {
      "rp2350_svc_inline_cnt: P->P API 4 samples",
      "rp2350_svc_inline_cnt: P->P API 33 samples",
      "rp2350_svc_inline_cnt: U->P API 4 samples",
      "rp2350_svc_inline_cnt: U->P API 33 samples",
      "rp2350_svc_inline_cnt: U->U API 4 samples",
      "rp2350_svc_inline_cnt: U->U API 33 samples",
  };
  const auto &record = shizuku_rp2350_svc_inline_cnt_record;
  for (size_t i = 0; i < kConditionCount; ++i) {
    const auto &rec = record.conditions[i];
    // Every measured round must have gone through the direct path (exit captured) with the
    // caller and callee privilege as expected; otherwise the condition fails.
    const bool direct_path = rec.direct == kRounds && rec.privilege == kRounds;
    record_check(names[i], rec.ok != 0 && direct_path, rec.valid, kRounds);
  }

  for (uint32_t i = 0; i < kReportLines; ++i) {
    emit_line(i);
    if constexpr (requires { BOARD::diag_drain(); }) BOARD::diag_drain();
  }
}

void rp2350_svc_inline_cnt_replay() {
  static uint32_t cursor = 0;
  for (uint32_t n = 0; n < 2u; ++n) {
    emit_line(cursor);
    cursor = (cursor + 1u) % kReportLines;
  }
}

} // namespace shizuku::selftest

#else // !(SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__))

namespace shizuku::selftest {
void rp2350_svc_inline_cnt() {}
void rp2350_svc_inline_cnt_replay() {}
} // namespace shizuku::selftest

#endif
