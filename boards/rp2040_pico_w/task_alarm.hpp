#ifndef SHIZUKU_BOARDS_RP2040_PICO_W_TASK_ALARM_HPP
#define SHIZUKU_BOARDS_RP2040_PICO_W_TASK_ALARM_HPP
#include <cstdint>

namespace shizuku::boards::rp2040_task {

// TIMER の alarm (下位 32 bit の一致で撃つ) を deadline_us に張る。0 は取り消し。
// Port: disarm(core) / now32() / set_alarm(core, target) / force(core)。
// SDK に依存しないので host 試験 (tests/task_port_test.cpp) が偽の Port で同じ関数を実行する。
template <class Port>
inline void program_alarm(Port &port, uint32_t core, uint64_t deadline_us, uint64_t now_us) {
  if (deadline_us == 0) {
    port.disarm(core);
    return;
  }
  uint64_t delta = deadline_us > now_us ? deadline_us - now_us : 0;
  if (delta > 0x7fffffffu)
    delta = 0x7fffffffu; // 遠い締切は途中で 1 回起きて張り直す
  const uint32_t target = port.now32() + (uint32_t)delta;
  port.set_alarm(core, target);
  // 書く間に通り過ぎると約 71 分後まで撃たないので、その場で割り込みを立てる。
  if ((int32_t)(target - port.now32()) <= 0)
    port.force(core);
}

} // namespace shizuku::boards::rp2040_task
#endif
