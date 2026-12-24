#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"

#include "boards/x86_64_qemu/isa_debug_exit.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"

extern "C" bool shizuku_x86_64_run_kernel_selftests();

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::BOARD;
using KERNEL_OBJECT = shizuku::KERNEL_OBJECT;

uintptr_t x86_64_combined_handler(uintptr_t a0,
                                  uintptr_t a1,
                                  uintptr_t a2,
                                  uintptr_t a3,
                                  uintptr_t unwind_floor) {
  return shizuku::kernel_object_instance.handle(a0, a1, a2, a3, unwind_floor);
}

[[noreturn]] void thread0() {
  bool ok = true;

  const auto cur = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::GET_CURRENT_OBJECT));
  const bool cur_ok =
      cur.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      cur.value == KERNEL_OBJECT::ROOT_OBJECT;
  BOARD::diag_printf("[C3] %s get_current_object err=%lu val=%lu\n",
                     cur_ok ? "PASS" : "FAIL",
                     static_cast<unsigned long>(cur.error),
                     static_cast<unsigned long>(cur.value));
  ok = ok && cur_ok;

  const auto caller = ARCH::syscall(
      static_cast<uintptr_t>(shizuku::object_api::GET_CALLER_OBJECT));
  const bool caller_ok =
      caller.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      caller.value == KERNEL_OBJECT::NO_OBJECT;
  BOARD::diag_printf("[C3] %s get_caller_object err=%lu val=%lu\n",
                     caller_ok ? "PASS" : "FAIL",
                     static_cast<unsigned long>(caller.error),
                     static_cast<unsigned long>(caller.value));
  ok = ok && caller_ok;

  const auto t0 = ARCH::get_time_us();
  const auto t1 = ARCH::get_time_us();
  const uint64_t v0 =
      (static_cast<uint64_t>(static_cast<uint32_t>(t0.value_high)) << 32) |
      static_cast<uint32_t>(t0.value);
  const uint64_t v1 =
      (static_cast<uint64_t>(static_cast<uint32_t>(t1.value_high)) << 32) |
      static_cast<uint32_t>(t1.value);
  const bool time_ok =
      t0.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      t1.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      v1 >= v0;
  BOARD::diag_printf("[C3] %s get_time_us err=%lu t0=%lu t1=%lu\n",
                     time_ok ? "PASS" : "FAIL",
                     static_cast<unsigned long>(t0.error),
                     static_cast<unsigned long>(v0),
                     static_cast<unsigned long>(v1));
  ok = ok && time_ok;

  const bool priv_ok = ARCH::current_priv();
  BOARD::diag_printf("[C3] %s current_priv val=%u\n",
                     priv_ok ? "PASS" : "FAIL",
                     priv_ok ? 1u : 0u);
  ok = ok && priv_ok;

  const bool kst_ok = shizuku_x86_64_run_kernel_selftests();
  if (ok && kst_ok) {
    BOARD::diag_printf("SHIZUKU_STAGE_C_PASS\n");
    shizuku::boards::qemu_exit::exit_qemu(
        shizuku::boards::qemu_exit::kQemuExitSuccessCode);
  }
  BOARD::diag_printf("SHIZUKU_STAGE_C_FAIL\n");
  shizuku::boards::qemu_exit::exit_qemu(
      shizuku::boards::qemu_exit::kQemuExitFailureCode);
}

}  // namespace

extern "C" [[noreturn]] void shizuku_x86_64_early_boot() {
  auto& kernel = shizuku::kernel_instance;
  kernel.init();
  shizuku::kernel_object_instance.init();
  kernel.set_object_handler(
      shizuku::method_entry<ARCH, &x86_64_combined_handler>(), 0);
  const auto boot = shizuku::kernel_object_instance.lend_boot_stack();
  kernel.bootstrap(thread0, boot.base, boot.bytes, boot.ledger,
                   boot.ledger_capacity);
  __builtin_unreachable();
}
