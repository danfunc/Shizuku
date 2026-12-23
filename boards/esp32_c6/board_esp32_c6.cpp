#include <cstdint>
#include "boards/esp32_c6/esp32_c6.hpp"
#include "boards/esp32_rv32/rv32_board.hpp"
#include "chips/esp32_c6/systimer.hpp"
#include "chips/esp32_c6/trap_api.hpp"
// trap/timer の SoC 側 API は chips/esp32_c6/trap_api.hpp。
namespace c6 = shizuku::ports::c6;

// ユーザー LED の点滅は board に置かない。特権スレッド (led_blink) が SLEEP_US で周期を作り、
// LED の GPIO は boards/esp32_c6/led_object.hpp が触る (起動時の組立は early_boot.cpp)。

namespace {
// 共通の処理 (boards/esp32_rv32) へ渡す、この SoC の宣言。
struct c6_soc {
  static void install_traps() { shizuku::chips::esp32_c6::install_traps(); }
  static void interrupt_init() { shizuku::chips::esp32_c6::interrupt_init(); }
  [[noreturn, gnu::always_inline]] static void stop(uint32_t status) { shizuku::chips::esp32_c6::stop(status); }
  static uint64_t systimer_now() { return shizuku::chips::esp32_c6::systimer_now(); }
  static uint64_t us_from_ticks(uint64_t ticks) { return c6::us_from_ticks(ticks); }
  static constexpr uint32_t TICKS_PER_US = c6::TICKS_PER_US;
  static constexpr uint32_t TIMER_OP = c6::SYSTIMER_UNIT0_OP;
  static constexpr uint32_t TIMER_OP_UPDATE = c6::UNIT0_OP_UPDATE;
  static constexpr uint32_t TIMER_OP_VALUE_VALID = c6::UNIT0_OP_VALUE_VALID;
  static constexpr uint32_t TIMER_VALUE_LO = c6::SYSTIMER_UNIT0_VALUE_LO;
  static constexpr uint32_t TIMER_VALUE_HI = c6::SYSTIMER_UNIT0_VALUE_HI;
};
} // namespace

namespace shizuku::boards {
void esp32_c6::init(uint32_t core) { rv32_board::init<c6_soc>(core); }
uint64_t esp32_c6::time_us() { return rv32_board::time_us<c6_soc>(); }
bool esp32_c6::try_time_us(uint64_t &out) { return rv32_board::try_time_us<c6_soc>(out); }
uint32_t esp32_c6::cycles_per_us() { return c6_soc::TICKS_PER_US; }
uintptr_t esp32_c6::unprivileged_floor() { return rv32_board::unprivileged_floor(); }
#if defined(__riscv)
void esp32_c6::task_alarm(uint64_t deadline_us) { shizuku::chips::esp32_c6::task_alarm(deadline_us); }
bool esp32_c6::irq_attach(uint32_t source) { return shizuku::chips::esp32_c6::task_irq_attach(source); }
void esp32_c6::irq_detach(uint32_t source) { shizuku::chips::esp32_c6::task_irq_detach(source); }
void esp32_c6::irq_mask(uint32_t source) { shizuku::chips::esp32_c6::task_irq_mask(source); }
void esp32_c6::irq_unmask(uint32_t source) { shizuku::chips::esp32_c6::task_irq_unmask(source); }
void esp32_c6::irq_clear_pending(uint32_t source) {
  shizuku::chips::esp32_c6::task_irq_clear_pending(source);
}
#endif
[[noreturn]] void esp32_c6::panic(const char *) { c6_soc::stop(rv32_board::kPanicStatus); }
} // namespace shizuku::boards
