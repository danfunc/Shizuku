#include <cassert>
#include <cstdint>
#include <cstring>
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include "shizuku/armv8m_resume.hpp"
#include "tests/arm_inplace/core_num_test_access.hpp"

namespace shizuku {
KERNEL kernel_instance;
} // namespace shizuku

using shizuku::ARCH;
using shizuku::BOARD;
using shizuku::KERNEL;

namespace {

constexpr uintptr_t kStackBase = 0x20010000u;
constexpr uintptr_t kStackTop = 0x20011000u;
constexpr uint32_t kCallerObject = 7u;

KERNEL::THREAD make_thread(ARCH::context_t &ctx, uint32_t control) {
  ctx = {};
  ctx.control = control;
  ctx.region_base = 0x20020000u;
  ctx.region_limit = 0x20021000u;

  KERNEL::THREAD thread;
  thread.context = &ctx;
  thread.base_object = kCallerObject;
  const auto win = ARCH::encode_stack_window(kStackBase, kStackTop);
  thread.stack_rbar = win.rbar;
  thread.stack_rlar = win.rlar;
  return thread;
}

void reset_all() {
  ARCH::reset_trace();
  BOARD::panic_calls = 0;
  shizuku::kernel_instance.pending_step_calls = 0;
}

void test_unprivileged_depth_zero_uses_full_window() {
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  ARCH::context_t ctx{};
  auto thread = make_thread(ctx, ARCH::CONTROL_UNPRIV_PSP);
  reset_all();

  auto *resumed = shizuku::armv8m_prepare_resume(thread, core);
  assert(resumed == &ctx);
  assert(shizuku::kernel_instance.pending_step_calls == 1);
  assert(ARCH::grant_calls == 1);
  assert(ARCH::last_grant_base == 0x20020000u && ARCH::last_grant_limit == 0x20021000u);
  assert(ARCH::stack_calls == 1);
  assert(ARCH::last_stack_rbar == thread.stack_rbar);
  assert(ARCH::last_stack_rlar == thread.stack_rlar);
  assert(ARCH::caller_protection_calls == 1 && ARCH::last_caller_object == kCallerObject);
  assert(ARCH::mpu_sync_calls == 1);
  assert(BOARD::panic_calls == 0);
}

void test_unprivileged_valid_ceilings() {
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  const uintptr_t base_aligned = kStackBase & ~uintptr_t(31);
  const uintptr_t full_ceiling = kStackTop;
  const uintptr_t ceilings[] = {
      base_aligned + 32u,
      kStackBase + 256u,
      full_ceiling,
  };
  for (const uintptr_t ceiling : ceilings) {
    ARCH::context_t ctx{};
    auto thread = make_thread(ctx, ARCH::CONTROL_UNPRIV_PSP);
    thread.call_stack.depth = 1;
    thread.call_stack.top = ceiling + ARCH::CALL_RECORD_OFFSET;
    reset_all();

    auto *resumed = shizuku::armv8m_prepare_resume(thread, core);
    assert(resumed == &ctx);
    const uint32_t expected_rlar = ARCH::shrink_stack_limit(thread.stack_rlar, ceiling);
    assert(ARCH::stack_calls == 1);
    assert(ARCH::last_stack_rbar == thread.stack_rbar);
    assert(ARCH::last_stack_rlar == expected_rlar);
    assert((ARCH::last_stack_rlar & ~31u) + 32u == ceiling);
    assert((ARCH::last_stack_rlar & 31u) == (thread.stack_rlar & 31u));
    assert(ARCH::caller_protection_calls == 1 && ARCH::last_caller_object == kCallerObject);
    assert(ARCH::mpu_sync_calls == 1);
    assert(BOARD::panic_calls == 0);
  }
}

void test_unprivileged_invalid_ceilings_panic() {
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  const uintptr_t base_aligned = kStackBase & ~uintptr_t(31);
  const uintptr_t full_ceiling = kStackTop;
  const uintptr_t invalid_ceilings[] = {
      kStackBase + 256u + 16u, // not 32-byte aligned
      full_ceiling + 32u,      // above full_ceiling
      base_aligned,            // equal to stack_rbar & ~31
      base_aligned - 32u,      // below stack_rbar & ~31
  };
  for (const uintptr_t ceiling : invalid_ceilings) {
    ARCH::context_t ctx{};
    auto thread = make_thread(ctx, ARCH::CONTROL_UNPRIV_PSP);
    thread.call_stack.depth = 1;
    thread.call_stack.top = ceiling + ARCH::CALL_RECORD_OFFSET;
    reset_all();

    bool panicked = false;
    try {
      (void)shizuku::armv8m_prepare_resume(thread, core);
    } catch (const shizuku::boards::resume_panic_exception &e) {
      panicked = std::strcmp(e.message, "invalid in-place stack ceiling") == 0;
    }
    assert(panicked);
    assert(BOARD::panic_calls == 1);
    assert(ARCH::stack_calls == 0);
    assert(ARCH::caller_protection_calls == 0);
    assert(ARCH::mpu_sync_calls == 0);
  }
}

void test_privileged_skips_u_ceiling_and_closes_region2() {
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  // Privileged P->P path bypasses U ceiling calculation/validation even at depth != 0,
  // while still closing Region 2 (PRIVILEGED_STACK_*) and syncing MPU.
  for (uint32_t depth : {0u, 1u, 2u}) {
    ARCH::context_t ctx{};
    auto thread = make_thread(ctx, ARCH::CONTROL_PRIV_PSP);
    thread.call_stack.depth = depth;
    // Deliberately point top at an unaligned / out-of-U-window address when depth != 0
    // to prove the U ceiling check is inside the unprivileged branch only.
    thread.call_stack.top = depth == 0 ? 0u : (kStackTop + 16u + ARCH::CALL_RECORD_OFFSET);
    reset_all();

    auto *resumed = shizuku::armv8m_prepare_resume(thread, core);
    assert(resumed == &ctx);
    assert(BOARD::panic_calls == 0);
    assert(shizuku::kernel_instance.pending_step_calls == 1);
    assert(ARCH::grant_calls == 1);
    assert(ARCH::stack_calls == 1);
    assert(ARCH::last_stack_rbar == ARCH::PRIVILEGED_STACK_RBAR);
    assert(ARCH::last_stack_rlar == ARCH::PRIVILEGED_STACK_RLAR);
    assert(ARCH::caller_protection_calls == 0);
    assert(ARCH::mpu_sync_calls == 1);
  }
}

} // namespace

int main() {
  test_unprivileged_depth_zero_uses_full_window();
  test_unprivileged_valid_ceilings();
  test_unprivileged_invalid_ceilings_panic();
  test_privileged_skips_u_ceiling_and_closes_region2();
  return 0;
}
