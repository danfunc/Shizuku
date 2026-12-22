#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP

#include <cstdint>

#include "arch/armv8m/armv8m.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/templates/thread.hpp"

namespace shizuku::boards {
struct resume_panic_exception {
  const char *message;
};

struct armv8m_resume_host_board {
  static inline unsigned panic_calls = 0;
  [[noreturn]] static void panic(const char *message) {
    ++panic_calls;
    throw resume_panic_exception{message};
  }
};
} // namespace shizuku::boards

namespace shizuku::archs {
struct armv8m_resume_host : armv8m<8, 4> {
  using base_arch = armv8m<8, 4>;
  struct host_fp_state {
    static void materialize() {}
  };

  static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
      uintptr_t sp, bool privileged, uintptr_t base, uintptr_t limit, bool scrub,
      core_num core, uintptr_t r0, uintptr_t r1) {
    return base_arch::call_resume_at<host_fp_state>(
        context, pc, sp, privileged, base, limit, scrub, core, r0, r1);
  }

  static inline unsigned grant_calls = 0;
  static inline uintptr_t last_grant_base = 0;
  static inline uintptr_t last_grant_limit = 0;

  static inline unsigned stack_calls = 0;
  static inline uint32_t last_stack_rbar = 0;
  static inline uint32_t last_stack_rlar = 0;

  static inline unsigned caller_protection_calls = 0;
  static inline uint32_t last_caller_object = 0;

  static inline unsigned mpu_sync_calls = 0;

  static void reset_trace() {
    grant_calls = 0;
    last_grant_base = 0;
    last_grant_limit = 0;
    stack_calls = 0;
    last_stack_rbar = 0;
    last_stack_rlar = 0;
    caller_protection_calls = 0;
    last_caller_object = 0;
    mpu_sync_calls = 0;
  }

  static bool apply_grant_window(uintptr_t base, uintptr_t limit, core_num) {
    ++grant_calls;
    last_grant_base = base;
    last_grant_limit = limit;
    return true;
  }

  static void apply_stack_window(uint32_t rbar, uint32_t rlar, core_num) {
    ++stack_calls;
    last_stack_rbar = rbar;
    last_stack_rlar = rlar;
  }

  static void switch_caller_protection(uint32_t object_id, core_num) {
    ++caller_protection_calls;
    last_caller_object = object_id;
  }

  static void mpu_sync(core_num) { ++mpu_sync_calls; }

  static void program_unprivileged_resume(core_num core, uint32_t stack_rbar, uint32_t stack_rlar,
                                          uint32_t object, uintptr_t grant_base, uintptr_t grant_end) {
    apply_grant_window(grant_base, grant_end, core);
    apply_stack_window(stack_rbar, stack_rlar, core);
    switch_caller_protection(object, core);
    mpu_sync(core);
  }
};
} // namespace shizuku::archs

namespace shizuku {
using ARCH = archs::armv8m_resume_host;
using BOARD = boards::armv8m_resume_host_board;

struct resume_host_kernel {
  using ARCH = shizuku::ARCH;
  using BOARD = shizuku::BOARD;
  using CONTEXT = ARCH::context_t;
  using THREAD = templates::thread<CONTEXT>;
  using FRAME = ARCH::exception_frame_t;
  static constexpr uint8_t LEDGER_CALL = 1, LEDGER_DISPATCH = 2, LEDGER_DESCRIPTOR_CALL = 3;

  unsigned pending_step_calls = 0;

  void consume_pending_step(ARCH::core_num) { ++pending_step_calls; }
};

using KERNEL = resume_host_kernel;
inline constexpr bool OBJECT_PROTECTION_REQUIRED = true;
} // namespace shizuku

template struct shizuku::protection_check<shizuku::ARCH, shizuku::OBJECT_PROTECTION_REQUIRED>;

#endif // SHIZUKU_CONFIG_HPP
