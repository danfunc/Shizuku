#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP

#include <cstdint>
#include <cstdlib>
#include <cstdarg>
#include <cstdio>

#include "arch/armv8m/armv8m.hpp"
#include "shizuku/concepts/board.hpp"
#include "chips/rp2350/chip.hpp"
#include "shizuku/memory_managers/freestanding.hpp"
#include "shizuku/templates/cpu_manager.hpp"
#include "shizuku/templates/kernel.hpp"
#include "shizuku/templates/kernel_object.hpp"

namespace shizuku::boards {
class return_stub_trap_host_board {
 public:
  static constexpr uint32_t CORE_COUNT = 2;
  static void init(uint32_t) {}
  static uint32_t core_num() { return 0; }
  static void launch_core(void (*)()) {}
  static void park_other_cores() {}
  static void resume_other_cores() {}
  static void diag_mute(bool) {}
  static int dma_claim() { std::abort(); }
  static void dma_copy(int, const void *, void *, uint32_t) { std::abort(); }
  static bool dma_busy(int) { std::abort(); }
  static void dma_release(int) { std::abort(); }
  static uint64_t time_us() { return 0; }
  static bool try_time_us(uint64_t &out) { out = 0; return true; }
  static uint32_t cycles_per_us() { return 1; }
  static uintptr_t unprivileged_floor() { return UINTPTR_MAX; }
  [[noreturn]] static void panic(const char *message) { std::fprintf(stderr, "panic: %s\n", message); std::abort(); }
  static void diag_printf(const char *, ...) {}
};
}  // namespace shizuku::boards

namespace shizuku::archs {
struct armv8m_return_stub_trap_host : armv8m<8, 4> {
  static constexpr bool RETURN_STUB_TRAP_HOST_TEST = true;
  // フォールトの受け口が読むレジスタ (CFSR / MMFAR) を host の値に差し替える。
  static inline uint32_t host_cfsr = 0;
  static uint32_t fault_status() { return host_cfsr; }
  static void fault_status_clear() { host_cfsr = 0; }
  static uintptr_t fault_address() { return 0; }
  // 戻り口の命令は host の表に置き、frame の pc (32 bit) をその表へ引き直す。
  static constexpr uint32_t HOST_CODE_BASE = 0x20040000u;
  static inline uint16_t host_code[4] = {};
  static inline unsigned host_code_reads = 0;
  static bool return_stub_trapped(const exception_frame_t &frame, uint32_t status) {
    return return_stub_trapped_with(frame, status, [](uintptr_t pc) {
      ++host_code_reads;
      const uintptr_t index = (pc - HOST_CODE_BASE) / 2;
      if (pc < HOST_CODE_BASE || index >= sizeof(host_code) / sizeof(host_code[0])) std::abort();
      return host_code[index];
    });
  }
  static constexpr bool CALL_IN_PLACE = false;
  // 本物の armv8m の context_t は CALL_IN_PLACE = true を宣言している。この host 試験は in-place でない (旧 frame 方式) ので、
  // thread.hpp の call_in_place_of が false になる文脈を派生で作る (ARCH::CALL_IN_PLACE と一致させる)。
  struct context_t : armv8m<8, 4>::context_t {
    static constexpr bool CALL_IN_PLACE = false;
  };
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
};
}  // namespace shizuku::archs

namespace shizuku {
using ARCH = archs::armv8m_return_stub_trap_host;
using CHIP = chips::rp2350::chip;
using BOARD = boards::return_stub_trap_host_board;
using CPU_MANAGER = templates::cpu_manager<ARCH, CHIP, BOARD, 2>;
using MEMORY_MANAGER = memory_managers::freestanding;
using KERNEL = templates::kernel<CPU_MANAGER, MEMORY_MANAGER>;
using KERNEL_OBJECT = templates::kernel_object<KERNEL, 72, 16, 32, 32>;
}  // namespace shizuku

#endif  // SHIZUKU_CONFIG_HPP
