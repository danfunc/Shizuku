/* Stage D6: what the board declares after the task layer came in. TASK_COUNT is
 * 1, so the task API is refused out loud, and irq_guard has real save/restore
 * functions to call. Every line is "[D6] PASS/FAIL <name>";
 * tests/x86_64/boot_test.sh pins the number of PASS lines. */
#include <cstdint>

#include "arch/x86_64/cpu.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/object_api.hpp"

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
using shizuku::object_api;
using shizuku::object_error;
namespace cpu = shizuku::arch::x86_64::cpu;

static_assert(BOARD::TASK_COUNT == 1,
              "with tasks, replace the refusal checks by the real task tests");

bool g_ok = true;

void expect(const char* name, uint64_t got, uint64_t want) {
  if (got == want) {
    BOARD::diag_printf("[D6] PASS %s\n", name);
    return;
  }
  BOARD::diag_printf("[D6] FAIL %s got=0x%lx want=0x%lx\n", name,
                     static_cast<unsigned long>(got),
                     static_cast<unsigned long>(want));
  g_ok = false;
}

void expect_no_task_api(const char* name, object_api number) {
  const auto result = ARCH::syscall(static_cast<uintptr_t>(number), 0, 0, 0);
  expect(name, result.error, static_cast<uintptr_t>(object_error::UNKNOWN_API));
}

uint64_t interrupt_flag() { return cpu::read_rflags() & ARCH::kRflagsIf; }

void check_irq_sections() {
  /* Sample first and print later: nothing else runs inside the sections. */
  const uint64_t before = interrupt_flag();
  const uint32_t outer = ARCH::irq_save();
  const uint64_t in_outer = interrupt_flag();
  const uint32_t inner = ARCH::irq_save();
  ARCH::irq_restore(inner);
  const uint64_t after_inner = interrupt_flag();
  ARCH::irq_restore(outer);
  const uint64_t after_outer = interrupt_flag();

  expect("irq_enabled_before_section", before, ARCH::kRflagsIf);
  expect("irq_save_masks", in_outer, 0);
  expect("irq_inner_restore_stays_masked", after_inner, 0);
  expect("irq_outer_restore_unmasks", after_outer, ARCH::kRflagsIf);
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d6_selftests() {
  expect_no_task_api("task_create_refused", object_api::TASK_CREATE);
  expect_no_task_api("register_irq_refused", object_api::REGISTER_IRQ);
  expect_no_task_api("unregister_irq_refused", object_api::UNREGISTER_IRQ);
  expect_no_task_api("notify_refused", object_api::NOTIFY);
  expect_no_task_api("donate_refused", object_api::DONATE);
  check_irq_sections();
  return g_ok;
}
