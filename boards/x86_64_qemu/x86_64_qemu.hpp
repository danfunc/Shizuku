#ifndef SHIZUKU_BOARDS_X86_64_QEMU_HPP_
#define SHIZUKU_BOARDS_X86_64_QEMU_HPP_

#include <cstdint>

#include "boards/x86_64_qemu/chip.hpp"
#include "shizuku/concepts/board.hpp"

namespace shizuku::boards {

class x86_64_qemu {
public:
  static constexpr uint32_t CORE_COUNT =
      shizuku::chips::x86_64_qemu::chip::kCoreCount;

  static void init(uint32_t core);
  static void init_clock(uint32_t lapic_ticks_per_10ms,
                         uint64_t tsc_ticks_per_10ms);

  static void launch_core(void (*entry)());
  static void park_other_cores();
  static void resume_other_cores();

  static void diag_mute(bool quiet);
  static int dma_claim();
  static void dma_copy(int channel, const void* from, void* to, uint32_t bytes);
  static bool dma_busy(int channel);
  static void dma_release(int channel);

  static uint32_t core_num() { return 0; }
  static uint64_t time_us();
  static bool try_time_us(uint64_t& out);
  static uint32_t cycles_per_us();
  static uintptr_t unprivileged_floor();

  static void diag_printf(const char* format, ...)
      __attribute__((format(printf, 1, 2)));

  [[noreturn]] static void panic(const char* message);
};

static_assert(shizuku::concepts::board_requires<x86_64_qemu>,
              "x86_64_qemu must satisfy the board concept");

}  // namespace shizuku::boards

#endif  // SHIZUKU_BOARDS_X86_64_QEMU_HPP_
