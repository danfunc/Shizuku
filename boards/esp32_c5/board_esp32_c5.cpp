#include <cstdint>
#include "boards/esp32_c5/esp32_c5.hpp"
#include "boards/esp32_rv32/rv32_board.hpp"
#include "chips/esp32_c5/systimer.hpp"
#include "chips/esp32_c5/trap_api.hpp"
// trap/timer の SoC 側 API は chips/esp32_c5/trap_api.hpp。
namespace c5 = shizuku::ports::c5;

namespace {
// 共通の処理 (boards/esp32_rv32) へ渡す、この SoC の宣言。
struct c5_soc {
  static void install_traps() { shizuku::chips::esp32_c5::install_traps(); }
  static void interrupt_init() { shizuku::chips::esp32_c5::interrupt_init(); }
  [[noreturn, gnu::always_inline]] static void stop(uint32_t status) { shizuku::chips::esp32_c5::stop(status); }
  static uint64_t systimer_now() { return shizuku::chips::esp32_c5::systimer_now(); }
  static uint64_t us_from_ticks(uint64_t ticks) { return c5::us_from_ticks(ticks); }
  static constexpr uint32_t TICKS_PER_US = c5::TICKS_PER_US;
  static constexpr uint32_t TIMER_OP = c5::SYSTIMER_UNIT0_OP;
  static constexpr uint32_t TIMER_OP_UPDATE = c5::UNIT0_OP_UPDATE;
  static constexpr uint32_t TIMER_OP_VALUE_VALID = c5::UNIT0_OP_VALUE_VALID;
  static constexpr uint32_t TIMER_VALUE_LO = c5::SYSTIMER_UNIT0_VALUE_LO;
  static constexpr uint32_t TIMER_VALUE_HI = c5::SYSTIMER_UNIT0_VALUE_HI;
};
} // namespace

namespace shizuku::boards {
void esp32_c5::init(uint32_t core) { rv32_board::init<c5_soc>(core); }
uint64_t esp32_c5::time_us() { return rv32_board::time_us<c5_soc>(); }
bool esp32_c5::try_time_us(uint64_t &out) { return rv32_board::try_time_us<c5_soc>(out); }
uint32_t esp32_c5::cycles_per_us() { return c5_soc::TICKS_PER_US; }
uintptr_t esp32_c5::unprivileged_floor() { return rv32_board::unprivileged_floor(); }
[[noreturn]] void esp32_c5::panic(const char *) { c5_soc::stop(rv32_board::kPanicStatus); }
} // namespace shizuku::boards
