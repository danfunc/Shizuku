#ifndef SHIZUKU_BOARDS_RP2040_PICO_W_HPP
#define SHIZUKU_BOARDS_RP2040_PICO_W_HPP
#include <cstdint>
#include "chips/rp2040/chip.hpp"
#include "shizuku/concepts/board.hpp"
namespace shizuku::boards {
class rp2040_pico_w {
public:
  static constexpr uint32_t CORE_COUNT=shizuku::chips::rp2040::chip::kCoreCount;
  // 2 コアだが doorbell が無く、SIO FIFO は lockout が使う。版照合の経路を残す。
  static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::NONE;
  static void init(uint32_t); static void protection_init(); static void launch_core(void(*)());
  static void park_other_cores(); static void resume_other_cores(); static void diag_mute(bool);
  static int dma_claim(); static void dma_copy(int,const void*,void*,uint32_t); static bool dma_busy(int); static void dma_release(int);
  static uint32_t core_num(){return shizuku::chips::rp2040::chip::core_id();} static uint64_t time_us(); static bool try_time_us(uint64_t&);
  static uint32_t cycles_per_us(); static uintptr_t unprivileged_floor();
  static void diag_printf(const char*,...) __attribute__((format(printf,1,2)));
  // task の眠りと補充のアラーム (TIMER の alarm 0 / 1 をコアごとに 1 本) と、別コアへの知らせ。
  // RP2040 には doorbell が無く SIO FIFO は lockout が使うので、相手コアのアラーム割り込みを INTF で立てる。
  static constexpr bool has_task_alarm() { return true; }
  static void task_alarm(uint64_t deadline_us);
  static void task_kick(uint32_t core);
  // task の受付に回す IRQ。NVIC は 32 本。割り込みは呼んだコアの NVIC だけで有効にする。
  static constexpr uint32_t IRQ_COUNT = 32;
  static bool irq_attach(uint32_t irq); // 持ち主のある IRQ は断る
  static void irq_detach(uint32_t irq);
  static void irq_mask(uint32_t irq);
  static void irq_unmask(uint32_t irq);
  static void irq_clear_pending(uint32_t irq);
#if defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  static void boot_trace_stage(uint32_t);
#endif
  [[noreturn]] static void panic(const char*);
};
static_assert(shizuku::concepts::board_requires<rp2040_pico_w>);
}
#endif
