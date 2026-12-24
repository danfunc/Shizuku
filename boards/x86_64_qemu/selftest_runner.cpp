#include <cstdint>

#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"

extern "C" {
/* Mirrors header words of descriptor_test_record_t in call_ladder.cpp:
 *   [0]=magic (0x44535452), [1]=version, [2]=executed_count,
 *   [3]=completed, [4]=passed_count, [5]=failed_count. */
extern volatile uint32_t shizuku_descriptor_test_record[];
uint64_t shizuku_x86_64_preempt_callee_probe(volatile uint32_t* state);
bool shizuku_x86_64_run_d1_selftests();
bool shizuku_x86_64_run_d2_selftests();
bool shizuku_x86_64_run_d3_selftests();
bool shizuku_x86_64_run_d4_selftests();
bool shizuku_x86_64_run_d5_selftests();
}

namespace shizuku::selftest {

void record_fail(const char* name, unsigned long got, unsigned long want) {
  shizuku::boards::x86_64_qemu::diag_printf(
      "[KST-FAIL] %s got=%lu want=%lu\n",
      name != nullptr ? name : "(null)", got, want);
}

}  // namespace shizuku::selftest

namespace {

constexpr const char* kSkippedArmMpuChecks[] = {
    "stack ledger: probed call returns OK",
    "stack ledger: probe ran in the callee",
    "stack ledger: top record exists",
    "stack ledger: record is a descriptor-call step",
    "stack ledger: record depth equals the kernel's depth",
    "stack ledger: record names the callee",
    "stack ledger: chain is consistent before tampering",
    "stack ledger: the window a U callee gets ends at ret_sp, 32 bytes below the record",
    "stack ledger: a privileged callee leaves the stack window (region 2) unprogrammed",
    "stack ledger: a rewritten depth is detected by the kernel's head/depth check",
    "stack ledger: chain is consistent again after the record is restored",
};

volatile uint32_t g_preempt_state[2] = {};
volatile uint64_t g_preempt_mismatch = UINT64_MAX;

uintptr_t preempt_probe_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  g_preempt_mismatch = shizuku_x86_64_preempt_callee_probe(g_preempt_state);
  return 0;
}

bool run_preempt_callee_saved_check() {
  using ARCH = shizuku::ARCH;
  using BOARD = shizuku::boards::x86_64_qemu;

  g_preempt_state[0] = 0;
  g_preempt_state[1] = 0;
  g_preempt_mismatch = UINT64_MAX;

  const auto created = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::CREATE_OBJECT),
      shizuku::object_id::worker,
      shizuku::method_entry<ARCH, &preempt_probe_worker>(),
      shizuku::OBJECT_REPLACE);
  if (created.error != static_cast<uintptr_t>(shizuku::object_error::OK)) {
    BOARD::diag_printf(
        "[C8] FAIL preempt_callee_saved create_err=%lu\n",
        static_cast<unsigned long>(created.error));
    return false;
  }

  const auto spawned = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::SPAWN),
      shizuku::object_id::worker, 0, 0);
  if (spawned.error != static_cast<uintptr_t>(shizuku::object_error::OK)) {
    BOARD::diag_printf(
        "[C8] FAIL preempt_callee_saved spawn_err=%lu\n",
        static_cast<unsigned long>(spawned.error));
    return false;
  }

  const uint32_t lend_2ms = 2000u * BOARD::cycles_per_us();
  const auto g1 = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::RUN_FOR),
      spawned.value, lend_2ms);
  const bool entered_and_expired =
      g1.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      g1.value == 0 && g_preempt_state[0] == 1;

  g_preempt_state[1] = 1;
  const uint32_t lend_10ms = 10000u * BOARD::cycles_per_us();
  const auto g2 = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::RUN_FOR),
      spawned.value, lend_10ms);
  const bool resumed_and_clean =
      g2.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      g2.value == 1 && g_preempt_mismatch == 0;

  const bool ok = entered_and_expired && resumed_and_clean;
  if (ok) {
    BOARD::diag_printf("[C8] PASS preempt_callee_saved mismatch=0\n");
  } else {
    BOARD::diag_printf(
        "[C8] FAIL preempt_callee_saved g1_err=%lu g1_val=%lu entered=%u "
        "g2_err=%lu g2_val=%lu mismatch=0x%lx\n",
        static_cast<unsigned long>(g1.error),
        static_cast<unsigned long>(g1.value),
        static_cast<unsigned>(g_preempt_state[0]),
        static_cast<unsigned long>(g2.error),
        static_cast<unsigned long>(g2.value),
        static_cast<unsigned long>(g_preempt_mismatch));
  }
  return ok;
}

}  // namespace

extern "C" bool shizuku_x86_64_run_kernel_selftests() {
  using BOARD = shizuku::boards::x86_64_qemu;

  shizuku::selftest::passed = 0;
  shizuku::selftest::failed = 0;

  shizuku::selftest::call_ladder();
  shizuku::selftest::handler_binding_probe();
  shizuku::selftest::memory_ladder();
  shizuku::selftest::stream_ladder();
  shizuku::selftest::thread_ladder();
  shizuku::selftest::mailbox_switch();
  const bool preempt_ok = run_preempt_callee_saved_check();
  const bool d1_ok = shizuku_x86_64_run_d1_selftests();
  shizuku::selftest::unprivileged_probe();
  const bool d2_ok = shizuku_x86_64_run_d2_selftests();
  const bool d3_ok = shizuku_x86_64_run_d3_selftests();
  const bool d4_ok = shizuku_x86_64_run_d4_selftests();
  const bool d5_ok = shizuku_x86_64_run_d5_selftests();

  uint32_t skipped = 0;
  for (const char* name : kSkippedArmMpuChecks) {
    BOARD::diag_printf("[SKIP] %s ARMv8-M PPB MPU registers absent on x86_64\n",
                       name);
    ++skipped;
  }

  const uint32_t desc_magic = shizuku_descriptor_test_record[0];
  const uint32_t desc_completed = shizuku_descriptor_test_record[3];
  const uint32_t desc_failed = shizuku_descriptor_test_record[5];
  const bool desc_ok =
      desc_magic == 0x44535452u && desc_completed == 1u && desc_failed == 0u;
  if (!desc_ok) {
    BOARD::diag_printf(
        "[KST-FAIL] descriptor_record magic=0x%x completed=%u failed=%u\n",
        static_cast<unsigned>(desc_magic),
        static_cast<unsigned>(desc_completed),
        static_cast<unsigned>(desc_failed));
  }

  BOARD::diag_printf("[KST] passed=%lu failed=%lu skipped=%lu\n",
                     static_cast<unsigned long>(shizuku::selftest::passed),
                     static_cast<unsigned long>(shizuku::selftest::failed),
                     static_cast<unsigned long>(skipped));

  return shizuku::selftest::passed > 0 && shizuku::selftest::failed == 0 &&
         desc_ok && preempt_ok && d1_ok && d2_ok && d3_ok && d4_ok && d5_ok;
}
