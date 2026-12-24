#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP

#include "arch/riscv/rv32.hpp"
#include "chips/esp32_c6/chip.hpp"
#include "boards/esp32_c6/esp32_c6.hpp"
#include "shizuku/concepts/arch.hpp"
#include "shizuku/concepts/board.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/memory_managers/freestanding.hpp"
#include "shizuku/templates/cpu_manager.hpp"
#include "shizuku/templates/kernel.hpp"
#include "shizuku/templates/kernel_object.hpp"

extern uint32_t shizuku_test_core;
bool task_test_has_alarm();
void task_test_alarm(uint64_t deadline_us);
void task_test_kick(uint32_t core);
bool task_test_irq_attach(uint32_t irq);
void task_test_irq(uint32_t irq, int op);  // 0 = detach, 1 = mask, 2 = unmask, 3 = clear pending
extern void (*shizuku_test_migrate)();  // 割り込みを止めずにコア番号を読んだ直後に移る
extern bool shizuku_test_masked;
extern void (*shizuku_test_unmasked)();  // 割り込みを許した直後に割り込みを入れる
inline uint32_t task_test_irq_save() {
  const bool was = shizuku_test_masked;
  shizuku_test_masked = true;
  return was;
}
inline void task_test_irq_restore(uint32_t was) {
  shizuku_test_masked = was != 0;
  if (was == 0 && shizuku_test_unmasked != nullptr)
    shizuku_test_unmasked();
}
namespace shizuku {
using ARCH = shizuku::archs::rv32<16, 4, shizuku::chips::esp32_c6::plic_vector_mode>;
using CHIP = shizuku::chips::esp32_c6::chip;
namespace stream {
template <typename REC>
using handle = basic_handle<REC, ::shizuku::ARCH>;
}
// アラームを持ち、試験が「今のコア」を差し替えられる板。SHIZUKU_TASK_SMP なら 2 コアに見せる。
#if defined(SHIZUKU_TASK_SMP)
struct task_smp_board : shizuku::boards::esp32_c6 {
  static constexpr uint32_t CORE_COUNT = 2;
  static bool has_task_alarm() { return ::task_test_has_alarm(); }
  static void task_alarm(uint64_t deadline_us) { ::task_test_alarm(deadline_us); }
  static void task_kick(uint32_t core) { ::task_test_kick(core); }
  static constexpr uint32_t IRQ_COUNT = 8;
  static uint32_t irq_save() { return ::task_test_irq_save(); }
  static void irq_restore(uint32_t was) { ::task_test_irq_restore(was); }
  static bool irq_attach(uint32_t irq) { return ::task_test_irq_attach(irq); }
  static void irq_detach(uint32_t irq) { ::task_test_irq(irq, 0); }
  static void irq_mask(uint32_t irq) { ::task_test_irq(irq, 1); }
  static void irq_unmask(uint32_t irq) { ::task_test_irq(irq, 2); }
  static void irq_clear_pending(uint32_t irq) { ::task_test_irq(irq, 3); }
  static uint32_t core_num() {
    const uint32_t core = ::shizuku_test_core;
    if (::shizuku_test_migrate != nullptr && !::shizuku_test_masked) {
      auto *const migrate = ::shizuku_test_migrate;
      ::shizuku_test_migrate = nullptr;
      migrate();
    }
    return core;
  }
  // もう一方のコアは走らないので、猶予期間は常に済み。
  static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::DOORBELL;
  static bool quiesce() { return true; }
  static uint32_t quiesce_request() { return 0; }
  static bool quiesce_done(uint32_t) { return true; }
  static bool quiesce_wait(uint32_t) { return true; }
};
#else
struct task_smp_board : shizuku::boards::esp32_c6 {
  static bool has_task_alarm() { return ::task_test_has_alarm(); }
  static void task_alarm(uint64_t deadline_us) { ::task_test_alarm(deadline_us); }
  static constexpr uint32_t IRQ_COUNT = 8;
  static uint32_t irq_save() { return ::task_test_irq_save(); }
  static void irq_restore(uint32_t was) { ::task_test_irq_restore(was); }
  static bool irq_attach(uint32_t irq) { return ::task_test_irq_attach(irq); }
  static void irq_detach(uint32_t irq) { ::task_test_irq(irq, 0); }
  static void irq_mask(uint32_t irq) { ::task_test_irq(irq, 1); }
  static void irq_unmask(uint32_t irq) { ::task_test_irq(irq, 2); }
  static void irq_clear_pending(uint32_t irq) { ::task_test_irq(irq, 3); }
};
#endif
using BOARD = task_smp_board;
using CPU_MANAGER = shizuku::templates::cpu_manager<ARCH, CHIP, BOARD, BOARD::CORE_COUNT>;
using MEMORY_MANAGER = shizuku::memory_managers::freestanding;
using KERNEL = shizuku::templates::kernel<CPU_MANAGER, MEMORY_MANAGER>;
using KERNEL_OBJECT = shizuku::templates::kernel_object<KERNEL, 72, 16, 32, 32>;
inline constexpr bool xip_cost_probe_enabled = false;
inline constexpr bool route_cost_probe_enabled = false;
inline constexpr unsigned layout_pad_bytes = 0;
inline constexpr decltype(sizeof(0)) BOOKKEEPING_BYTES = 65536;
inline constexpr decltype(sizeof(0)) OBJECT_ARENA_BYTES = 131072;
inline constexpr decltype(sizeof(0)) THREAD_STACK_BYTES = 4096;
inline constexpr decltype(sizeof(0)) BOOT_STACK_BYTES = 8192;
inline constexpr decltype(sizeof(0)) BOOT_STACK_ALIGN = 8;
#if defined(SHIZUKU_C6_UMODE)
inline constexpr bool OBJECT_PROTECTION_REQUIRED = true;
#else
inline constexpr bool OBJECT_PROTECTION_REQUIRED = false;
#endif
}  // namespace shizuku

template struct shizuku::protection_check<shizuku::ARCH, shizuku::OBJECT_PROTECTION_REQUIRED>;

#endif  // SHIZUKU_CONFIG_HPP
