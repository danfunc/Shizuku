// RP2040 と ESP32-C6 の task の口の host 試験。実機と同じ template 関数を偽のレジスタで実行する。
//   - ARMv6-M の region 書換え: どの store の後も、有効な region は古い窓か新しい窓のどちらか
//   - RP2040 のアラーム: 下位 32 bit の折り返し、過去の時刻、遠い締切、取り消し
//   - C6 のアラーム (SYSTIMER の比較器 1) の書込み順、切替えの起票、塞ぎ、CPU 線の割当て
#include <cstdint>
#include <cstdio>
#include <vector>

#include "arch/armv6m/armv6m.hpp"
#include "boards/rp2040_pico_w/task_alarm.hpp"
#include "chips/esp32_c6/task_port.hpp"

namespace {
int failures = 0;
void check(bool ok, const char *what) {
  if (!ok) {
    ++failures;
    std::printf("FAIL: %s\n", what);
  }
}

// ---- ARMv6-M MPU -------------------------------------------------------------
struct fake_mpu {
  struct region {
    uint32_t rbar = 0, rasr = 0;
  };
  region regions[8];
  uint32_t rnr = 0;
  region old_value, new_value;
  uint32_t target = 0;
  unsigned stores = 0;
  struct cell {
    fake_mpu &mpu;
    unsigned index;
    cell &operator=(uint32_t value) {
      mpu.store(index, value);
      return *this;
    }
  };
  cell operator[](unsigned index) { return {*this, index}; }
  void store(unsigned index, uint32_t value) {
    if (index == 2)
      rnr = value;
    else if (index == 3)
      regions[rnr].rbar = value;
    else if (index == 4)
      regions[rnr].rasr = value;
    ++stores;
    for (unsigned i = 0; i < 8; ++i) {
      const region &r = regions[i];
      if ((r.rasr & 1u) == 0)
        continue;
      const region &before = i == target ? old_value : regions[i];
      const bool is_old = r.rbar == before.rbar && r.rasr == before.rasr;
      const bool is_new = i == target && r.rbar == new_value.rbar && r.rasr == new_value.rasr;
      check(is_old || is_new, "an enabled region is neither the old nor the new window");
    }
  }
};

void test_region_switch() {
  // SIZE = 2^(n+1)。大きい貸与窓 (64 KiB) から小さい窓へ: RBAR を先に書くと新しい始点 + 64 KiB になる。
  const uint32_t big = 1u | (15u << 1), small = 1u | (7u << 1);
  const fake_mpu::region cases[][2] = {
      {{0x20000000u, big}, {0x20010300u, small}},
      {{0x20010300u, small}, {0x20000000u, big}},
      {{0, 0}, {0x20001000u, small}},
      {{0x20001000u, small}, {0, 0}},
  };
  for (const auto &c : cases) {
    fake_mpu mpu;
    mpu.target = 5;
    mpu.regions[5] = c[0];
    mpu.old_value = c[0];
    mpu.new_value = c[1];
    shizuku::archs::armv6m_detail::write_region(mpu, 5u, c[1].rbar, c[1].rasr);
    check(mpu.regions[5].rbar == c[1].rbar && mpu.regions[5].rasr == c[1].rasr,
          "the region does not end at the new window");
  }
}

// ---- RP2040 alarm ------------------------------------------------------------
struct fake_alarm {
  uint32_t clock = 0, step = 0; // step: レジスタを読むたびに時計が進む量
  uint32_t target = 0, core = 9;
  unsigned armed = 0, disarmed = 0, forced = 0;
  void disarm(uint32_t c) { ++disarmed, core = c; }
  uint32_t now32() {
    const uint32_t value = clock;
    clock += step;
    return value;
  }
  void set_alarm(uint32_t c, uint32_t t) { ++armed, core = c, target = t; }
  void force(uint32_t c) { ++forced, core = c; }
};

void test_rp2040_alarm() {
  using shizuku::boards::rp2040_task::program_alarm;
  {
    fake_alarm port;
    program_alarm(port, 1u, 0, 1000);
    check(port.disarmed == 1 && port.armed == 0 && port.forced == 0 && port.core == 1,
          "deadline 0 does not cancel the alarm");
  }
  { // 下位 32 bit が折り返す
    fake_alarm port;
    port.clock = 0xFFFFFF00u;
    program_alarm(port, 0u, 0x1FFFFFF00ull + 0x200, 0x1FFFFFF00ull);
    check(port.armed == 1 && port.target == 0x100u, "wrapped target is wrong");
    check(port.forced == 0, "a wrapped future target was treated as past");
  }
  { // 過去の締切はその場で撃つ
    fake_alarm port;
    port.clock = 5000;
    program_alarm(port, 0u, 4000, 5000);
    check(port.forced == 1, "a past deadline did not force the interrupt");
  }
  { // 書く間に通り過ぎた
    fake_alarm port;
    port.clock = 100;
    port.step = 50;
    program_alarm(port, 1u, 1010, 1000);
    check(port.forced == 1 && port.core == 1, "a deadline passed while arming was lost");
  }
  { // 遠い締切は 2^31-1 で一度起きる (大きさをそのまま 32 bit に切ると過去になる)
    fake_alarm port;
    port.clock = 10;
    program_alarm(port, 0u, 0x300000000ull, 0);
    check(port.target == 10u + 0x7FFFFFFFu && port.forced == 0, "far deadline is not clamped");
  }
}

// ---- C6 ----------------------------------------------------------------------
namespace c6 = shizuku::ports::c6;
namespace port = shizuku::chips::esp32_c6::task_port;

struct fake_mmio {
  struct write_record {
    uint32_t address, value;
  };
  std::vector<write_record> writes;
  uint32_t conf = c6::CONF_TARGET0_WORK_EN, int_ena = c6::TARGET0_INT_BIT, plic = 1u << 17;
  uint64_t time = 0;
  uint32_t read(uint32_t address) {
    if (address == c6::SYSTIMER_CONF) return conf;
    if (address == c6::SYSTIMER_INT_ENA) return int_ena;
    if (address == c6::PLIC_MXINT_ENABLE) return plic;
    return 0;
  }
  void write(uint32_t address, uint32_t value) {
    writes.push_back({address, value});
    if (address == c6::SYSTIMER_CONF) conf = value;
    if (address == c6::SYSTIMER_INT_ENA) int_ena = value;
    if (address == c6::PLIC_MXINT_ENABLE) plic = value;
  }
  uint64_t now() { return time; }
  int index_of(uint32_t address) const {
    for (unsigned i = 0; i < writes.size(); ++i)
      if (writes[i].address == address) return (int)i;
    return -1;
  }
  uint32_t value_of(uint32_t address) const {
    const int i = index_of(address);
    return i < 0 ? 0xDEADu : writes[(unsigned)i].value;
  }
};

void test_c6_alarm() {
  {
    fake_mmio m;
    m.time = 100;
    const uint64_t deadline_us = 0x123456789ull; // tick は 32 bit を超える
    const uint64_t ticks = deadline_us * 16;
    check(!port::program_alarm(m, deadline_us), "a future deadline reported as overdue");
    check(m.value_of(c6::SYSTIMER_TARGET1_HI) == (uint32_t)(ticks >> 32) &&
              m.value_of(c6::SYSTIMER_TARGET1_LO) == (uint32_t)ticks,
          "comparator value is wrong");
    check(m.writes[0].address == c6::SYSTIMER_CONF &&
              (m.writes[0].value & c6::CONF_TARGET1_WORK_EN) == 0,
          "the comparator is not stopped before it is rewritten");
    check(m.index_of(c6::SYSTIMER_COMP1_LOAD) > m.index_of(c6::SYSTIMER_TARGET1_LO) &&
              m.index_of(c6::SYSTIMER_TARGET1_LO) >= 0,
          "load happens before the value is written");
    check(m.index_of(c6::SYSTIMER_INT_CLR) >= 0 &&
              m.index_of(c6::SYSTIMER_INT_CLR) < m.index_of(c6::SYSTIMER_COMP1_LOAD),
          "a stale pending alarm is not cleared before arming");
    check((m.conf & c6::CONF_TARGET1_WORK_EN) && (m.int_ena & c6::TARGET1_INT_BIT),
          "alarm not armed");
    check((m.conf & c6::CONF_TARGET0_WORK_EN) && (m.int_ena & c6::TARGET0_INT_BIT),
          "the lending timer (comparator 0) was disturbed");
  }
  {
    fake_mmio m;
    m.time = 16000;
    check(port::program_alarm(m, 999), "a past deadline is not reported");
  }
  {
    fake_mmio m;
    m.conf |= c6::CONF_TARGET1_WORK_EN;
    m.int_ena |= c6::TARGET1_INT_BIT;
    check(!port::program_alarm(m, 0), "cancel reported as overdue");
    check(!(m.conf & c6::CONF_TARGET1_WORK_EN) && !(m.int_ena & c6::TARGET1_INT_BIT),
          "cancel leaves the alarm armed");
    check((m.conf & c6::CONF_TARGET0_WORK_EN) && (m.int_ena & c6::TARGET0_INT_BIT),
          "cancel disturbed comparator 0");
  }
}

void test_c6_pend_and_irq() {
  for (uint32_t depth : {0u, 1u}) {
    uint32_t flag = 0;
    unsigned raised = 0;
    bool flag_first = false;
    port::pend(depth, flag, [&] { ++raised, flag_first = flag == 1; });
    check(flag == 1, "switch flag not set");
    check(raised == (depth == 0 ? 1u : 0u), "software interrupt raised on the wrong side of the trap");
    if (depth == 0) check(flag_first, "software interrupt raised before the flag is set");
  }
  {
    fake_mmio m;
    m.plic = (1u << 17) | (1u << 22);
    port::plic_mask(m, 22);
    check(m.plic == (1u << 17), "mask changes other lines or misses the line");
    check(m.writes.size() == 1 && m.writes[0].address == c6::PLIC_MXINT_ENABLE,
          "mask touches something other than the PLIC enable bit");
    port::plic_unmask(m, 22);
    check(m.plic == ((1u << 17) | (1u << 22)), "unmask failed");
  }
  {
    std::vector<uint32_t> tried;
    const int line = port::allocate_line(20, 30, [&](uint32_t l) {
      tried.push_back(l);
      return l > 28 ? -2 : 0;
    });
    check(line == 28 && tried.size() == 3, "occupied lines are not skipped");
    check(port::allocate_line(20, 30, [](uint32_t) { return -2; }) == -1,
          "exhausted lines not reported");
    unsigned calls = 0;
    check(port::allocate_line(20, 30, [&](uint32_t) { return ++calls, -1; }) == -1 && calls == 1,
          "a non-busy error is retried");
  }
}
} // namespace

int main() {
  test_region_switch();
  test_rp2040_alarm();
  test_c6_alarm();
  test_c6_pend_and_irq();
  if (failures == 0) std::printf("task_port_test: PASS\n");
  return failures == 0 ? 0 : 1;
}
