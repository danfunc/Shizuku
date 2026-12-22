#include <cstdint>

#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/selftest.hpp"

extern "C" {
/* Mirrors header words of descriptor_test_record_t in call_ladder.cpp:
 *   [0]=magic (0x44535452), [1]=version, [2]=executed_count,
 *   [3]=completed, [4]=passed_count, [5]=failed_count. */
extern volatile uint32_t shizuku_descriptor_test_record[];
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

}  // namespace

extern "C" bool shizuku_x86_64_run_kernel_selftests() {
  using BOARD = shizuku::boards::x86_64_qemu;

  shizuku::selftest::passed = 0;
  shizuku::selftest::failed = 0;

  shizuku::selftest::call_ladder();
  shizuku::selftest::handler_binding_probe();
  shizuku::selftest::memory_ladder();
  shizuku::selftest::stream_ladder();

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
         desc_ok;
}
