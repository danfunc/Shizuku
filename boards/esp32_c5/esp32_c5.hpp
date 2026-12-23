#ifndef SHIZUKU_BOARDS_ESP32_C5_HPP
#define SHIZUKU_BOARDS_ESP32_C5_HPP

#include <cstdint>
#include "chips/esp32_c5/chip.hpp"
#include "shizuku/concepts/board.hpp"

// ===========================================================================
//  ESP32-C5 (単核 SoC) 用 board 骨格 (未完成・fail-closed)
// ===========================================================================
//  ★現在の到達点:
//    - 単核 (CORE_COUNT = 1) の定義
//    - launch_core / park_other_cores 等の他コア操作は欺瞞的 no-op を禁止し、
//      panic / 未実装として宣言
//    - M-only vectored mtvec 初期化は実装。SYSTIMER・interrupt matrix は未実装
//    - SHIZUKU_C5_SKELETON_PERMITTED が定義されていない本番ビルドでは
//      明示的にコンパイルを拒否する (fail-closed)。

#if !defined(SHIZUKU_C5_SKELETON_PERMITTED)
#error "ESP32-C5 board backend is incomplete (SYSTIMER, UART/USB, and interrupt matrix are under exploration). Build refused (fail-closed)."
#endif

namespace shizuku {
namespace boards {

class esp32_c5 {
public:
  static constexpr uint32_t CORE_COUNT = shizuku::chips::esp32_c5::chip::kCoreCount;
  static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::SINGLE_CORE;
  // DRAM に余裕が無く task のアラームも未実装なので、優先度 0 の task だけを持つ。
  static constexpr uint32_t TASK_COUNT = 1;

  static void init(uint32_t core);

  // 単核環境でのマルチコア操作: 欺瞞的 no-op 成功を置かず、
  // 呼ばれた場合は不変条件破れとして panic を発生させる契約とする。
  static void launch_core(void (*entry)());
  static void park_other_cores();
  static void resume_other_cores();

  static void diag_mute(bool quiet);
  static int dma_claim();
  static void dma_copy(int channel, const void *from, void *to, uint32_t bytes);
  static bool dma_busy(int channel);
  static void dma_release(int channel);

  static uint32_t core_num() { return 0; }
  static uint64_t time_us();
  static bool try_time_us(uint64_t &out);
  static uint32_t cycles_per_us();
  static uintptr_t unprivileged_floor();

  static void diag_printf(const char *format, ...)
      __attribute__((format(printf, 1, 2)));

  [[noreturn]] static void panic(const char *message);
};

static_assert(shizuku::concepts::board_requires<esp32_c5>,
              "esp32_c5 must satisfy the board concept");

} // namespace boards
} // namespace shizuku

#endif // SHIZUKU_BOARDS_ESP32_C5_HPP
