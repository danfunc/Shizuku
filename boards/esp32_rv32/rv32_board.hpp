#ifndef SHIZUKU_BOARDS_ESP32_RV32_BOARD_HPP
#define SHIZUKU_BOARDS_ESP32_RV32_BOARD_HPP

#include <concepts>
#include <cstdarg>
#include <cstddef>
#include <cstdint>

// ESP32 の RV32 単核 board (C5 / C6) に共通の処理。SoC ごとの差は Soc の宣言で渡す。
// 欠いた Soc は下の concept で拒否する。

extern "C" {
extern char _bss_end;
}

namespace shizuku::boards::rv32_board {

template <class S>
concept soc = requires(uint32_t status, uint64_t ticks) {
  S::install_traps();   // trap の入口の設定
  S::interrupt_init();  // timer と割込みの初期化
  S::stop(status);      // 戻らない
  { S::systimer_now() } -> std::same_as<uint64_t>;
  { S::us_from_ticks(ticks) } -> std::same_as<uint64_t>;
  { S::TICKS_PER_US } -> std::convertible_to<uint32_t>;
  { S::TIMER_OP } -> std::convertible_to<uint32_t>;           // 値の取り込みを要求するレジスタ
  { S::TIMER_OP_UPDATE } -> std::convertible_to<uint32_t>;
  { S::TIMER_OP_VALUE_VALID } -> std::convertible_to<uint32_t>;
  { S::TIMER_VALUE_LO } -> std::convertible_to<uint32_t>;
  { S::TIMER_VALUE_HI } -> std::convertible_to<uint32_t>;
};

struct volatile_mmio {
  static uint32_t read(uint32_t address) { return *reinterpret_cast<volatile uint32_t *>(address); }
  static void write(uint32_t address, uint32_t value) {
    *reinterpret_cast<volatile uint32_t *>(address) = value;
  }
};

inline constexpr uint32_t kBadCoreStatus = 0xE007;
inline constexpr uint32_t kPanicStatus = 0xE008;
inline constexpr unsigned kTimerAttempts = 64;

template <soc S> void init(uint32_t core) {
  if (core != 0) S::stop(kBadCoreStatus);
  S::install_traps();
  S::interrupt_init();
}

template <soc S> uint64_t time_us() { return S::us_from_ticks(S::systimer_now()); }

// 有界の回数で値が有効にならなければ false (out は触らない)。
template <soc S, class Mmio = volatile_mmio> bool try_time_us(uint64_t &out) {
  Mmio::write(S::TIMER_OP, S::TIMER_OP_UPDATE);
  for (unsigned attempt = 0; attempt < kTimerAttempts; ++attempt) {
    if (Mmio::read(S::TIMER_OP) & S::TIMER_OP_VALUE_VALID) {
      const uint32_t lo = Mmio::read(S::TIMER_VALUE_LO);
      const uint32_t hi = Mmio::read(S::TIMER_VALUE_HI);
      out = S::us_from_ticks((static_cast<uint64_t>(hi) << 32) | lo);
      return true;
    }
  }
  return false;
}

// Stage-2 privileged-only pilot: BSS bookkeeping is below this boundary.
// This is not a PMP security boundary. U-mode return is refused above.
inline uintptr_t unprivileged_floor() { return reinterpret_cast<uintptr_t>(&_bss_end); }

[[noreturn]] inline void unimplemented() {
  for (;;) {
    __builtin_trap();
  }
}

// JTAG/OpenOCD sysbus read から読取可能な有界 RAM 診断リングバッファ
// ハードウェア UART/USB CDC 出力は未実装のため、物理ピン出力は未達。
// 代替として RAM 上に直近の診断文字列を保持し、panic 時の死後解析を可能とする。
inline constexpr uint32_t kDiagMagic = 0x44494147u;  // "DIAG"
template <size_t N> struct diag_ring {
  uint32_t magic;
  uint32_t head;            // 次の書込み位置 (単調増加、ring 内オフセットは head % N)
  uint32_t total_chars;     // 累計書込み文字数
  uint32_t overflow_count;  // バッファ循環による上書き文字数
  char buffer[N];           // 固定長リングバッファ
};

// vsn は vsnprintf。1 回の出力は 255 文字で切る。
template <size_t N, class Vsn>
void ring_vprintf(volatile diag_ring<N> &ring, Vsn vsn, const char *format, va_list args) {
  char tmp[256];
  int n = vsn(tmp, sizeof(tmp), format, args);
  if (n <= 0) return;
  uint32_t len = (static_cast<size_t>(n) < sizeof(tmp)) ? static_cast<uint32_t>(n)
                                                        : static_cast<uint32_t>(sizeof(tmp) - 1);
  for (uint32_t i = 0; i < len; ++i) {
    uint32_t cur_head = ring.head;
    uint32_t idx = cur_head % sizeof(ring.buffer);
    if (cur_head >= sizeof(ring.buffer)) {
      ring.overflow_count = ring.overflow_count + 1;
    }
    ring.buffer[idx] = tmp[i];
    ring.head = cur_head + 1;
    ring.total_chars = ring.total_chars + 1;
  }
}

}  // namespace shizuku::boards::rv32_board

#endif  // SHIZUKU_BOARDS_ESP32_RV32_BOARD_HPP
