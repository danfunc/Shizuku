// boards/esp32_rv32 の共通処理を偽の SoC と偽の MMIO で確かめる (実機には触れない)。
#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <initializer_list>

#include "boards/esp32_rv32/rv32_board.hpp"

extern "C" {
char _bss_end;
}

namespace board = shizuku::boards::rv32_board;

namespace {
char calls[16];
unsigned ncalls;
struct stopped { uint32_t status; };

struct fake_soc {
  static void install_traps() { calls[ncalls++] = 't'; }
  static void interrupt_init() { calls[ncalls++] = 'i'; }
  [[noreturn]] static void stop(uint32_t status) { throw stopped{status}; }
  static uint64_t systimer_now() { return 1600; }
  static uint64_t us_from_ticks(uint64_t ticks) { return ticks / 16; }
  static constexpr uint32_t TICKS_PER_US = 16;
  static constexpr uint32_t TIMER_OP = 1;
  static constexpr uint32_t TIMER_OP_UPDATE = 0x40000000;
  static constexpr uint32_t TIMER_OP_VALUE_VALID = 0x20000000;
  static constexpr uint32_t TIMER_VALUE_LO = 2;
  static constexpr uint32_t TIMER_VALUE_HI = 3;
};

// 宣言を 1 つでも欠いた SoC は concept が拒否する (呼べばコンパイルできない)。
struct no_interrupt_init : private fake_soc {
  using fake_soc::install_traps;
  using fake_soc::stop;
  using fake_soc::systimer_now;
  using fake_soc::us_from_ticks;
};
struct no_timer_value_hi {
  static void install_traps();
  static void interrupt_init();
  static void stop(uint32_t);
  static uint64_t systimer_now();
  static uint64_t us_from_ticks(uint64_t);
  static constexpr uint32_t TICKS_PER_US = 16, TIMER_OP = 1, TIMER_OP_UPDATE = 2,
                            TIMER_OP_VALUE_VALID = 3, TIMER_VALUE_LO = 4;
};
static_assert(board::soc<fake_soc>);
static_assert(!board::soc<no_interrupt_init>);
static_assert(!board::soc<no_timer_value_hi>);

// valid_at 回目 (1 始まり) の読みで有効になる。0 なら最後まで有効にならない。
unsigned valid_at, polls;
uint32_t written_address, written_value;
struct fake_mmio {
  static uint32_t read(uint32_t address) {
    if (address == fake_soc::TIMER_OP)
      return ++polls == valid_at ? fake_soc::TIMER_OP_VALUE_VALID : 0u;
    return address == fake_soc::TIMER_VALUE_LO ? 0x20u : 0x1u;
  }
  static void write(uint32_t address, uint32_t value) { written_address = address; written_value = value; }
};

uint32_t stop_status_of_init(uint32_t core) {
  ncalls = 0;
  try {
    board::init<fake_soc>(core);
  } catch (const stopped &s) {
    return s.status;
  }
  return 0;
}

template <size_t N> void ring_print(volatile board::diag_ring<N> &ring, const char *format, ...) {
  va_list args;
  va_start(args, format);
  board::ring_vprintf(ring, ::vsnprintf, format, args);
  va_end(args);
}
} // namespace

int main() {
  // init: core 0 は trap、割込みの順。他の core は何も触らずに止まる。
  assert(stop_status_of_init(0) == 0);
  assert(ncalls == 2 && calls[0] == 't' && calls[1] == 'i');
  assert(stop_status_of_init(1) == 0xE007);
  assert(ncalls == 0);

  assert(board::time_us<fake_soc>() == 100);
  assert(board::unprivileged_floor() == reinterpret_cast<uintptr_t>(&_bss_end));

  // try_time_us: 64 回目は成功、65 回目にしか有効にならなければ失敗し out を触らない。
  uint64_t out = 7;
  for (unsigned at : {1u, 63u, 64u}) {
    polls = 0, valid_at = at, out = 7;
    assert((board::try_time_us<fake_soc, fake_mmio>(out)));
    assert(polls == at && out == 0x100000020ull / 16);
    assert(written_address == fake_soc::TIMER_OP && written_value == fake_soc::TIMER_OP_UPDATE);
  }
  for (unsigned at : {65u, 0u}) {
    polls = 0, valid_at = at, out = 7;
    assert((!board::try_time_us<fake_soc, fake_mmio>(out)));
    assert(polls == 64 && out == 7);
  }

  // ring: ちょうど埋まるまで overflow は 0、次の 1 文字で先頭を上書きして 1。
  volatile board::diag_ring<4> ring = {board::kDiagMagic, 0, 0, 0, {}};
  ring_print(ring, "abcd");
  assert(ring.head == 4 && ring.total_chars == 4 && ring.overflow_count == 0);
  ring_print(ring, "e");
  assert(ring.head == 5 && ring.overflow_count == 1 && ring.buffer[0] == 'e' && ring.buffer[1] == 'b');
  ring_print(ring, "%s", "");
  assert(ring.head == 5 && ring.total_chars == 5);

  // 1 回の出力は 254 / 255 文字はそのまま、256 文字は 255 文字で切る。
  char text[300];
  for (unsigned len : {254u, 255u, 256u}) {
    std::memset(text, 'x', len);
    text[len] = '\0';
    volatile board::diag_ring<512> big = {board::kDiagMagic, 0, 0, 0, {}};
    ring_print(big, "%s", text);
    assert(big.head == (len < 256u ? len : 255u));
  }
  return 0;
}
