#ifndef SHIZUKU_CHIPS_ESP32_C6_TASK_PORT_HPP
#define SHIZUKU_CHIPS_ESP32_C6_TASK_PORT_HPP
#include <cstdint>
#include "chips/esp32_c6/systimer.hpp"

// task の口の手順。レジスタの読み書きは template の引数なので、host 試験 (tests/task_port_test.cpp) が
// 実機と同じ関数を偽のレジスタで実行する。
namespace shizuku::chips::esp32_c6::task_port {
namespace c6 = shizuku::ports::c6;

// 切替えの起票。trap の中なら旗だけで出口が拾う。スレッドモード (kernel object の
// sleep_us・TASK_CREATE・NOTIFY・表の錠を外した所) には出口が無いので、ソフトウェア割り込みを立てる。
// 割り込み禁止の区間で呼んだときは、区間を抜けた直後に切り替わる (ARM の PendSV と同じ)。
template <class Flag, class Raise>
[[gnu::always_inline]] inline void pend(uint32_t trap_depth, Flag &flag, Raise raise) {
  flag = 1;
  if (trap_depth == 0)
    raise();
}

// SYSTIMER の比較器 1 (unit0、単発) を deadline_us に張る。0 は取り消し。
// 戻り値 true = 張り終えた時点で締切を過ぎている (呼び手がソフトウェア割り込みで撃つ)。
// Mmio: read(address) / write(address, value) / now() (SYSTIMER の tick)。
template <class Mmio> inline bool program_alarm(Mmio &m, uint64_t deadline_us) {
  m.write(c6::SYSTIMER_CONF, m.read(c6::SYSTIMER_CONF) & ~c6::CONF_TARGET1_WORK_EN);
  m.write(c6::SYSTIMER_INT_ENA, m.read(c6::SYSTIMER_INT_ENA) & ~c6::TARGET1_INT_BIT);
  m.write(c6::SYSTIMER_INT_CLR, c6::TARGET1_INT_BIT);
  if (deadline_us == 0)
    return false;
  const uint64_t target = deadline_us * c6::TICKS_PER_US;
  m.write(c6::SYSTIMER_TARGET1_CONF, 0); // one-shot, UNIT0
  m.write(c6::SYSTIMER_TARGET1_HI, static_cast<uint32_t>(target >> 32));
  m.write(c6::SYSTIMER_TARGET1_LO, static_cast<uint32_t>(target));
  m.write(c6::SYSTIMER_COMP1_LOAD, c6::COMP_LOAD_BIT_ONE);
  m.write(c6::SYSTIMER_INT_ENA, m.read(c6::SYSTIMER_INT_ENA) | c6::TARGET1_INT_BIT);
  m.write(c6::SYSTIMER_CONF, m.read(c6::SYSTIMER_CONF) | c6::CONF_TARGET1_WORK_EN);
  return m.now() >= target;
}

// 塞ぐ/外すは PLIC の enable bit だけを変える。interrupt matrix の割当ては保つ。
template <class Mmio> inline void plic_mask(Mmio &m, uint32_t line) {
  m.write(c6::PLIC_MXINT_ENABLE, m.read(c6::PLIC_MXINT_ENABLE) & ~(1u << line));
  (void)m.read(c6::PLIC_MXINT_ENABLE); // 書込みが効いてから割り込みを戻す
}
template <class Mmio> inline void plic_unmask(Mmio &m, uint32_t line) {
  m.write(c6::PLIC_MXINT_ENABLE, m.read(c6::PLIC_MXINT_ENABLE) | (1u << line));
}

// 受付に回す source に空いている CPU 線を割り当てる。reg は irq_register と同じ戻り値
// (0 = 取れた、-2 = 線か source が使用中)。取れた線、無ければ -1。
template <class Register>
inline int allocate_line(uint32_t first, uint32_t last, Register reg) {
  for (uint32_t line = last; line >= first; --line) {
    const int rc = reg(line);
    if (rc == 0)
      return static_cast<int>(line);
    if (rc != -2)
      break;
  }
  return -1;
}
} // namespace shizuku::chips::esp32_c6::task_port
#endif
