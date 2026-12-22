#ifndef SHIZUKU_ARCH_X86_64_LAPIC_HPP_
#define SHIZUKU_ARCH_X86_64_LAPIC_HPP_

#include <stdint.h>

namespace shizuku::arch::x86_64::lapic {

inline constexpr uint8_t kTimerVector = 0x20;
inline constexpr uint8_t kSpuriousVector = 0xFF;

using TickCallback = void (*)(uint64_t ticks);

uint64_t base_phys_addr();
bool init();

/* Calibrates LAPIC timer frequency (divider=16) using legacy 8254 PIT Channel 2
 * (1,193,182 Hz) over a 10 ms gate window. Returns LAPIC ticks per 10 ms, or 0. */
uint32_t calibrate_pit_10ms();

/* Waits ~10 ms using 8254 PIT Channel 2 polling (independent of IRQs). */
bool wait_pit_10ms();

bool start_periodic(uint32_t initial_count);
void stop_timer();
void eoi();

uint64_t ticks();
void reset_ticks();
void set_tick_callback(TickCallback cb);

}  // namespace shizuku::arch::x86_64::lapic

#endif  // SHIZUKU_ARCH_X86_64_LAPIC_HPP_
