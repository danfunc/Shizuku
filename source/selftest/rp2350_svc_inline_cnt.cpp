// ===========================================================================
//  RP2350 (ARMv8-M): P->P IPC inline DWT->CYCCNT breakdown (API 4 & API 33)
// ===========================================================================
//  --config=svc_inline_cnt builds measure P->P roundtrips (depth 0->1->0) for
//  CALL_METHOD (API 4) and CALL_METHOD_DESCRIPTOR (API 33) across 1024 rounds
//  each using always_inline CYCCNT reads without breakdown hook calls.
//  All static storage (scratch + result record + histogram workspace) fits
//  within 4 KiB.

#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"

#include <cstdint>

#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

extern "C" {
__attribute__((used)) volatile shizuku_svc_inline_cnt_record_t shizuku_rp2350_svc_inline_cnt_record = {
    .magic = shizuku::svc_inline_cnt::kMagic,
    .version = shizuku::svc_inline_cnt::kVersion,
    .rounds = shizuku::svc_inline_cnt::kRounds,
    .storage_bytes = static_cast<uint32_t>(shizuku::svc_inline_cnt::kTotalStaticStorageBytes),
    .api4 = {},
    .api33 = {},
};

shizuku::svc_inline_cnt::workspace_t g_svc_inline_cnt_workspace = {};
} // extern "C"

namespace shizuku::selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;
using namespace shizuku::svc_inline_cnt;

constexpr uintptr_t OBJECT_INLINE_PARENT = object_id::cost_parent;
constexpr uintptr_t OBJECT_INLINE_CHILD = object_id::cost_child;
constexpr uintptr_t METHOD_MAIN = 0;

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

template <typename CallFn>
void measure_api(CallFn &&call_fn, volatile api_record_t &out_rec) {
  uint32_t warm_min[kIntervalCount];
  for (size_t k = 0; k < kIntervalCount; ++k) warm_min[k] = UINT32_MAX;

  bool all_ok = true;
  uint32_t deltas[kIntervalCount] = {};

  for (uint32_t i = 0; i < kWarmupRounds; ++i) {
    const auto res = call_fn(41u);
    if (res.error != static_cast<uintptr_t>(object_error::OK) || res.value != 42u) {
      all_ok = false;
    }
    const scratch_t snap = {
        g_svc_inline_cnt_scratch.svc_entry, g_svc_inline_cnt_scratch.t0,
        g_svc_inline_cnt_scratch.t1_call,   g_svc_inline_cnt_scratch.t2_in,
        g_svc_inline_cnt_scratch.t2_out,    g_svc_inline_cnt_scratch.t3,
        g_svc_inline_cnt_scratch.t4,        g_svc_inline_cnt_scratch.t1_exit,
        g_svc_inline_cnt_scratch.t5_in,     g_svc_inline_cnt_scratch.t5_out,
        g_svc_inline_cnt_scratch.t6,
    };
    if (!extract_intervals(snap, deltas)) {
      all_ok = false;
      continue;
    }
    for (size_t k = 0; k < kIntervalCount; ++k) {
      if (deltas[k] < warm_min[k]) warm_min[k] = deltas[k];
    }
  }

  for (size_t k = 0; k < kIntervalCount; ++k) {
    const uint32_t base_min = warm_min[k] == UINT32_MAX ? 0u : warm_min[k];
    hist_init(g_svc_inline_cnt_workspace.hists[k], base_min);
  }

  uint32_t valid_samples = 0;
  for (uint32_t i = 0; i < kRounds; ++i) {
    const auto res = call_fn(41u);
    if (res.error != static_cast<uintptr_t>(object_error::OK) || res.value != 42u) {
      all_ok = false;
      continue;
    }
    const scratch_t snap = {
        g_svc_inline_cnt_scratch.svc_entry, g_svc_inline_cnt_scratch.t0,
        g_svc_inline_cnt_scratch.t1_call,   g_svc_inline_cnt_scratch.t2_in,
        g_svc_inline_cnt_scratch.t2_out,    g_svc_inline_cnt_scratch.t3,
        g_svc_inline_cnt_scratch.t4,        g_svc_inline_cnt_scratch.t1_exit,
        g_svc_inline_cnt_scratch.t5_in,     g_svc_inline_cnt_scratch.t5_out,
        g_svc_inline_cnt_scratch.t6,
    };
    if (!extract_intervals(snap, deltas)) {
      all_ok = false;
      continue;
    }
    for (size_t k = 0; k < kIntervalCount; ++k) {
      hist_record(g_svc_inline_cnt_workspace.hists[k], deltas[k]);
    }
    ++valid_samples;
  }

  uint32_t exact_mask = 0;
  for (size_t k = 0; k < kIntervalCount; ++k) {
    interval_stat_t stat{};
    bool exact = false;
    hist_finalize(g_svc_inline_cnt_workspace.hists[k], valid_samples, stat, exact);
    out_rec.intervals[k].min = stat.min;
    out_rec.intervals[k].median = stat.median;
    out_rec.intervals[k].max = stat.max;
    if (exact) exact_mask |= (1u << k);
  }
  out_rec.median_exact_mask = exact_mask;
  out_rec.ok = (all_ok && valid_samples == kRounds) ? 1u : 0u;
}

uintptr_t inline_cnt_parent(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  const auto child_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CREATE_OBJECT),
      OBJECT_INLINE_CHILD, method_entry<ARCH, &inline_cnt_leaf>(), OBJECT_REPLACE);
  if (child_res.error != static_cast<uintptr_t>(object_error::OK)) {
    g_inline_cnt_setup_ok = false;
    g_inline_cnt_done = true;
    return 1;
  }

  const auto desc_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CREATE_METHOD_DESCRIPTOR),
      OBJECT_INLINE_CHILD, METHOD_MAIN);
  if (desc_res.error != static_cast<uintptr_t>(object_error::OK)) {
    g_inline_cnt_setup_ok = false;
    g_inline_cnt_done = true;
    return 2;
  }
  const uintptr_t desc_idx = desc_res.value;
  g_inline_cnt_setup_ok = true;

  measure_api([](uintptr_t a) { return op_call_api4(a); },
              shizuku_rp2350_svc_inline_cnt_record.api4);
  measure_api([desc_idx](uintptr_t a) { return op_call_api33(desc_idx, a); },
              shizuku_rp2350_svc_inline_cnt_record.api33);

  g_inline_cnt_done = true;
  return 0;
}

void emit_line(uint32_t line_idx) {
  const bool is_api33 = (line_idx >= 4u);
  const uint32_t api_num = is_api33 ? 33u : 4u;
  const volatile api_record_t &rec = is_api33
      ? shizuku_rp2350_svc_inline_cnt_record.api33
      : shizuku_rp2350_svc_inline_cnt_record.api4;
  switch (line_idx & 3u) {
  case 0:
    BOARD::diag_printf(
        "[INLINE-CNT] api=%lu N=%lu ok=%lu exact=0x%03lx mem=%luB | total=%lu/%lu/%lu\n",
        (unsigned long)api_num,
        (unsigned long)shizuku_rp2350_svc_inline_cnt_record.rounds,
        (unsigned long)rec.ok,
        (unsigned long)rec.median_exact_mask,
        (unsigned long)shizuku_rp2350_svc_inline_cnt_record.storage_bytes,
        (unsigned long)rec.intervals[kTotal].min,
        (unsigned long)rec.intervals[kTotal].median,
        (unsigned long)rec.intervals[kTotal].max);
    break;
  case 1:
    BOARD::diag_printf(
        "[INLINE-CNT] api=%lu t0->t1=%lu/%lu/%lu t1->t2i=%lu/%lu/%lu t2=%lu/%lu/%lu\n",
        (unsigned long)api_num,
        (unsigned long)rec.intervals[kT0ToT1].min,
        (unsigned long)rec.intervals[kT0ToT1].median,
        (unsigned long)rec.intervals[kT0ToT1].max,
        (unsigned long)rec.intervals[kT1ToT2In].min,
        (unsigned long)rec.intervals[kT1ToT2In].median,
        (unsigned long)rec.intervals[kT1ToT2In].max,
        (unsigned long)rec.intervals[kT2Body].min,
        (unsigned long)rec.intervals[kT2Body].median,
        (unsigned long)rec.intervals[kT2Body].max);
    break;
  case 2:
    BOARD::diag_printf(
        "[INLINE-CNT] api=%lu t2o->t3=%lu/%lu/%lu t3->t4=%lu/%lu/%lu t4->t1e=%lu/%lu/%lu\n",
        (unsigned long)api_num,
        (unsigned long)rec.intervals[kT2OutToT3].min,
        (unsigned long)rec.intervals[kT2OutToT3].median,
        (unsigned long)rec.intervals[kT2OutToT3].max,
        (unsigned long)rec.intervals[kT3ToT4].min,
        (unsigned long)rec.intervals[kT3ToT4].median,
        (unsigned long)rec.intervals[kT3ToT4].max,
        (unsigned long)rec.intervals[kT4ToT1Exit].min,
        (unsigned long)rec.intervals[kT4ToT1Exit].median,
        (unsigned long)rec.intervals[kT4ToT1Exit].max);
    break;
  default:
    BOARD::diag_printf(
        "[INLINE-CNT] api=%lu t1e->t5i=%lu/%lu/%lu t5=%lu/%lu/%lu t5o->t6=%lu/%lu/%lu\n",
        (unsigned long)api_num,
        (unsigned long)rec.intervals[kT1ExitToT5In].min,
        (unsigned long)rec.intervals[kT1ExitToT5In].median,
        (unsigned long)rec.intervals[kT1ExitToT5In].max,
        (unsigned long)rec.intervals[kT5Body].min,
        (unsigned long)rec.intervals[kT5Body].median,
        (unsigned long)rec.intervals[kT5Body].max,
        (unsigned long)rec.intervals[kT5OutToT6].min,
        (unsigned long)rec.intervals[kT5OutToT6].median,
        (unsigned long)rec.intervals[kT5OutToT6].max);
    break;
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

  g_inline_cnt_done = false;
  g_inline_cnt_setup_ok = false;

  const bool stub_ok = ARCH::register_inline_cnt_stub(
      OBJECT_INLINE_CHILD, &shizuku_svc_inline_cnt_call_entry);
  const auto parent_res = ARCH::syscall(
      static_cast<uintptr_t>(object_api::CREATE_OBJECT),
      OBJECT_INLINE_PARENT, method_entry<ARCH, &inline_cnt_parent>(), OBJECT_REPLACE);
  bool spawned_ok = false;
  if (stub_ok && parent_res.error == static_cast<uintptr_t>(object_error::OK)) {
    const auto spawn_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::SPAWN),
        OBJECT_INLINE_PARENT, METHOD_MAIN, 0);
    spawned_ok = (spawn_res.error == static_cast<uintptr_t>(object_error::OK));
    if (spawned_ok) {
      for (uint32_t spin = 0; !g_inline_cnt_done && spin < 1000000u; ++spin) {
        ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD));
      }
    }
  }
  ARCH::uninstall_object_stubs(OBJECT_INLINE_CHILD);

  const bool api4_ok = shizuku_rp2350_svc_inline_cnt_record.api4.ok == 1u;
  const bool api33_ok = shizuku_rp2350_svc_inline_cnt_record.api33.ok == 1u;
  record_check("rp2350_svc_inline_cnt: setup and spawn",
               stub_ok && spawned_ok && g_inline_cnt_done && g_inline_cnt_setup_ok,
               (stub_ok && spawned_ok && g_inline_cnt_done && g_inline_cnt_setup_ok) ? 1u : 0u,
               1u);
  record_check("rp2350_svc_inline_cnt: P->P API 4 1024 samples", api4_ok, api4_ok ? 1u : 0u, 1u);
  record_check("rp2350_svc_inline_cnt: P->P API 33 1024 samples", api33_ok, api33_ok ? 1u : 0u, 1u);

  for (uint32_t i = 0; i < 8u; ++i) {
    emit_line(i);
    if constexpr (requires { BOARD::diag_drain(); }) BOARD::diag_drain();
  }
}

void rp2350_svc_inline_cnt_replay() {
  static uint32_t cursor = 0;
  for (uint32_t n = 0; n < 2u; ++n) {
    emit_line(cursor & 7u);
    cursor = (cursor + 1u) & 7u;
  }
}

} // namespace shizuku::selftest

#else // !(SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__))

namespace shizuku::selftest {
void rp2350_svc_inline_cnt() {}
void rp2350_svc_inline_cnt_replay() {}
} // namespace shizuku::selftest

#endif
