#ifndef SHIZUKU_ARCHS_DUMMY_HPP
#define SHIZUKU_ARCHS_DUMMY_HPP
#include <cstdint>
#include "shizuku/concepts/arch.hpp"

namespace shizuku {
namespace archs {

// concept の検査用・ホストコンパイル検査用のダミー arch。
// 実ハードでは動かない (意味を持つ値を返さない)。concept を増やしたときに
// 「要件を足したが実装を忘れた」を最短で検出するための当て板。
class dummy {
public:
  struct exception_frame_t {
    uintptr_t slot[8];
  };
  struct context_t {
    exception_frame_t *sp = nullptr;
  };
  using method_t = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                 uintptr_t);
  struct syscall_result {
    uintptr_t error;
    uintptr_t value;
  };
  static constexpr uint32_t CALL_HEADROOM = 0;
  static constexpr bool HAS_KERNEL_SERVICE_PORT = false;
  static constexpr bool HAS_RESUME_SCRUB = false;
  static constexpr bool HAS_CYCLE_COUNTER = false;
  static constexpr bool HAS_CFSR_FAULT_STATUS = false;
  static constexpr bool at_service_gate(const exception_frame_t &) { return false; }
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = sizeof(exception_frame_t);
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 0;
  static constexpr uint32_t FAULT_CONTEXT_BYTES = sizeof(context_t);
  static constexpr uint32_t TIMER_MAX_CYCLES = 0xFFFFFFFF;
  static constexpr uint32_t TIMER_MIN_CYCLES = 1;

  static uint32_t exc_frame_bytes(const context_t &) {
    return (uint32_t)sizeof(exception_frame_t);
  }
  static uintptr_t psp_after_return(const context_t &context) {
    return (uintptr_t)context.sp + sizeof(exception_frame_t);
  }
  static void normalize_frame(exception_frame_t &) {}
  static uintptr_t arg(const exception_frame_t &frame, unsigned index) {
    return frame.slot[index < 8 ? index : 0];
  }
  static void set_args(exception_frame_t &frame, const uintptr_t *args) {
    for (unsigned i = 0; i < 4; ++i)
      frame.slot[i] = args[i];
  }
  static void set_handler_args(exception_frame_t &frame, const uintptr_t *args,
                               uintptr_t) {
    set_args(frame, args);
    frame.slot[4] = args[4];
  }
  static void set_result(exception_frame_t &frame, uintptr_t error,
                         uintptr_t value) {
    frame.slot[0] = error;
    frame.slot[1] = value;
  }
  static void set_entry(exception_frame_t &frame, uintptr_t pc, uintptr_t lr) {
    frame.slot[6] = pc;
    frame.slot[5] = lr;
  }
  static uintptr_t return_stub() { return 0; }
  static uintptr_t frame_pc(const exception_frame_t &frame) {
    return frame.slot[6];
  }
  static bool current_priv() { return true; }
  static void set_priv(context_t &, bool) {}
  static void stack_limit_set(context_t &, uintptr_t) {}
  static uintptr_t stack_limit(const context_t &) { return 0; }
  // 下限を持たないので余白の検査は要らない (stack_limit == 0 と同じ扱い)。
  static bool call_entry_has_return_room(const context_t &, uint32_t) {
    return true;
  }
  static bool cas32(volatile uint32_t *address, uint32_t expected,
                    uint32_t desired) {
    if (*address != expected)
      return false;
    *address = desired;
    return true;
  }
  static void store_release32(volatile uint32_t *address, uint32_t value) {
    *address = value;
  }
  static bool region_range_representable(uintptr_t, uintptr_t) { return true; }
  static uint32_t load_acquire32(volatile uint32_t *address) {
    return *address;
  }
  static syscall_result syscall(uintptr_t, uintptr_t = 0, uintptr_t = 0,
                                uintptr_t = 0, uintptr_t = 0) {
    return {0, 0};
  }
  static void prepare_thread_entry(context_t &, uintptr_t, uintptr_t, uintptr_t,
                                   uintptr_t) {}
  static void timer_oneshot(uint32_t) {}
  static void timer_cancel() {}
  static void pend_context_switch() {}
  [[noreturn]] static void enter_thread_mode(uintptr_t, uintptr_t,
                                             void (*)()) {
    while (true) {
    }
  }
};

static_assert(shizuku::concepts::arch_requires<dummy>,
              "dummy arch must satisfy the arch concept");

} // namespace archs
} // namespace shizuku
#endif // SHIZUKU_ARCHS_DUMMY_HPP
