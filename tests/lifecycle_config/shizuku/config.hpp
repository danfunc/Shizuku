#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP
// スレッドの終了・回収・消去の host 試験用の構成 (tests/thread_lifecycle_test.cpp)。
// RP2350 と同じ armv8m の文脈・2 コアで、kobj (handler.cpp / memory.cpp) と
// カーネルの機構 (thread.cpp / dispatch.cpp) を一緒に動かす。
// ・コア番号は試験が切り替える (2 コアの交互実行を手で並べる)
// ・ARCH::syscall は試験の差し込み口へ渡す (例外入口のアセンブリは使わない)
// ・BOARD の DMA 消去の口は試験が成功 / 未完了 / 失敗を決める
#include <cstdint>
#include <cstdlib>
#include <cstdarg>

#include "arch/armv8m/armv8m.hpp"
#include "shizuku/concepts/board.hpp"
#include "chips/rp2350/chip.hpp"
#include "shizuku/memory_managers/freestanding.hpp"
#include "shizuku/templates/cpu_manager.hpp"
#include "shizuku/templates/kernel.hpp"
#include "shizuku/templates/kernel_object.hpp"

namespace shizuku::lifecycle_host {
inline uint32_t core = 0;
inline uint64_t now_us = 0;
// 試験が差し込む syscall。number / a1 / a2 を受けて (error, value) を返す。
using syscall_hook_t = shizuku::armv8m_abi::result (*)(uintptr_t, uintptr_t, uintptr_t);
inline syscall_hook_t syscall_hook = nullptr;
// DMA 消去の模擬。dma_outcome: 0 = 進行中、1 = 完了、2 = 失敗。
inline bool dma_available = false;
inline int dma_outcome = 1;
inline int dma_started = 0;
inline void *dma_target = nullptr;
inline uint32_t dma_bytes = 0;
inline int dma_released = 0;
// 時刻を読むたびに呼ぶ (試験の側で定義する)。
void on_time_read();
}  // namespace shizuku::lifecycle_host

namespace shizuku::boards {
class lifecycle_host_board {
 public:
  static constexpr uint32_t CORE_COUNT = 2;
  static void init(uint32_t) {}
  static uint32_t core_num() { return lifecycle_host::core; }
  static void launch_core(void (*)()) {}
  static void park_other_cores() {}
  static void resume_other_cores() {}
  static void diag_mute(bool) {}
  static int dma_claim() { return lifecycle_host::dma_available ? 3 : -1; }
  static void dma_copy(int, const void *, void *, uint32_t) { std::abort(); }
  static bool dma_busy(int) { std::abort(); }
  static void dma_release(int) { ++lifecycle_host::dma_released; }
  // 0 を書く DMA の模擬。開始した範囲は試験が見て、結果は dma_outcome で決める。
  static void dma_zero_start(int, void *to, uint32_t bytes) {
    ++lifecycle_host::dma_started;
    lifecycle_host::dma_target = to;
    lifecycle_host::dma_bytes = bytes;
  }
  static int dma_zero_status(int) {
    if (lifecycle_host::dma_outcome == 1 && lifecycle_host::dma_target != nullptr) {
      // 完了したことにするなら、本当に 0 にしておく (消したと言って消していない模擬は作らない)。
      auto *word = static_cast<uint32_t *>(lifecycle_host::dma_target);
      for (uint32_t i = 0; i < lifecycle_host::dma_bytes / 4; ++i) word[i] = 0;
    }
    return lifecycle_host::dma_outcome;
  }
  static uint64_t time_us() {
    lifecycle_host::on_time_read();
    return lifecycle_host::now_us;
  }
  static bool try_time_us(uint64_t &out) { out = lifecycle_host::now_us; return true; }
  static uint32_t cycles_per_us() { return 1; }
  static uintptr_t unprivileged_floor() { return UINTPTR_MAX; }
  [[noreturn]] static void panic(const char *) { std::abort(); }
  static void diag_printf(const char *, ...) {}
};
}  // namespace shizuku::boards

namespace shizuku::archs {
struct armv8m_lifecycle_host : armv8m<8, 4> {
  // RP2350 と同じ in-place の文脈で動かす (実機の svc 経路の構成に合わせる)。
  static inline uintptr_t host_stack_limit = 0;
  static void set_entry(exception_frame_t &frame, uintptr_t pc, uintptr_t lr) {
    frame.pc = static_cast<uint32_t>(pc);
    frame.lr = static_cast<uint32_t>(lr);
  }
  template <class Frame>
  static void set_entry_for_object(Frame &frame, uintptr_t pc, uint32_t) {
    set_entry(frame, pc, return_stub());
  }
  static void pend_context_switch() {}
  static bool debug_enabled() { return false; }
  static void debug_step(bool) {}
  static uint32_t debug_reason_take() { return 0; }
  static void stack_limit_set(context_t &context, uintptr_t limit) {
    host_stack_limit = limit;
    armv8m<8, 4>::stack_limit_set(context, limit);
  }
  static uintptr_t stack_limit(const context_t &) { return host_stack_limit; }
  template <class Frame>
  static void switch_callee_protection(context_t &, Frame &, uint32_t, bool) {}
  template <class Frame>
  static void switch_callee_protection(context_t &, Frame &, uint32_t, bool, core_num) {}
  static void switch_caller_protection(uint32_t) {}
  static void switch_caller_protection(uint32_t, core_num) {}
  static void timer_cancel() {}
  static void timer_oneshot(uint32_t) {}
  static uint32_t timer_remaining(bool &wrapped) {
    wrapped = false;
    return 0;
  }
  using syscall_result = shizuku::armv8m_abi::result;
  static syscall_result syscall(uintptr_t number, uintptr_t a1 = 0, uintptr_t a2 = 0,
                                uintptr_t = 0, uintptr_t = 0) {
    if (lifecycle_host::syscall_hook == nullptr) std::abort();
    return lifecycle_host::syscall_hook(number, a1, a2);
  }
};
}  // namespace shizuku::archs

namespace shizuku {
using ARCH = archs::armv8m_lifecycle_host;
using CHIP = chips::rp2350::chip;
using BOARD = boards::lifecycle_host_board;
using CPU_MANAGER = templates::cpu_manager<ARCH, CHIP, BOARD, 2>;
using MEMORY_MANAGER = memory_managers::freestanding;
using KERNEL = templates::kernel<CPU_MANAGER, MEMORY_MANAGER>;
using KERNEL_OBJECT = templates::kernel_object<KERNEL, 72, 16, 32, 32>;
}  // namespace shizuku

#endif  // SHIZUKU_CONFIG_HPP
