#include <cassert>
#include <cstdint>
#include <cstring>
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include "shizuku/armv8m_resume.hpp"
#include "shizuku/native_call.hpp"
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
constexpr uint32_t kPrivilegedObject = 6u;

struct object_rows {
  shizuku::native::return_region_window u_window{0x20020000u, 0x20021000u};
  mutable bool saw_closed_fast_path = false;

  bool privileged_of(uint32_t id) const { return id == kPrivilegedObject; }

  shizuku::native::return_region_window return_region(uint32_t id) const {
    return id == kCallerObject ? u_window : shizuku::native::return_region_window{0, 0};
  }

  bool return_region_is_closed(uint32_t id) const {
    saw_closed_fast_path = true;
    return return_region(id).limit == 0;
  }
};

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

  auto *resumed = shizuku::armv8m_prepare_resume(thread, core, object_rows{});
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

    auto *resumed = shizuku::armv8m_prepare_resume(thread, core, object_rows{});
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
      (void)shizuku::armv8m_prepare_resume(thread, core, object_rows{});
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

    auto *resumed = shizuku::armv8m_prepare_resume(thread, core, object_rows{});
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

void test_interrupt_during_privileged_call_then_resume_unprivileged() {
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  object_rows objects;
  for (auto next : {shizuku::native::return_region_window{0, 0},
                    shizuku::native::return_region_window{0x20022000u, 0x20023000u}}) {
    ARCH::context_t u_ctx{}, p_ctx{};
    auto u_thread = make_thread(u_ctx, ARCH::CONTROL_UNPRIV_PSP);
    auto p_thread = make_thread(p_ctx, ARCH::CONTROL_PRIV_PSP);
    p_thread.base_object = kPrivilegedObject;
    p_thread.call_stack.base_privileged = 1;
    alignas(32) unsigned char stack[256]{};
    auto *frame = reinterpret_cast<KERNEL::FRAME *>(stack + 32);
    p_ctx.sp = frame;
    p_ctx.exc_return = 0xFFFFFFFDu;
    frame->pc = 0x10001000u;
    const auto sp = reinterpret_cast<uintptr_t>(frame + 1);
    auto *record = shizuku::stack_record_push<ARCH>(
        p_thread, p_ctx, *frame, sp, KERNEL::LEDGER_CALL, 0);
    record->object = kPrivilegedObject;
    p_thread.call_stack.call_top_rec = reinterpret_cast<uintptr_t>(record);
    p_thread.call_stack.call_count = 1;

    // Model an IRQ during the P call. It requests PendSV, while a grant
    // update/revoke commits before the scheduler selects the suspended U thread.
    objects.u_window = next;
    reset_all();
    const bool popped = shizuku::native::pop_in_place_impl<KERNEL, object_rows, false, true>(
        objects, p_thread, p_ctx, frame, true, false, core, 0, 42);
    assert(popped && objects.saw_closed_fast_path);
    assert(p_thread.call_stack.depth == 0 && ARCH::context_privileged(p_ctx));
    assert(frame->r0 == 0 && frame->r1 == 42);
    assert(p_ctx.region_base == 0 && p_ctx.region_limit == 0);
    assert(u_ctx.region_base == 0x20020000u && u_ctx.region_limit == 0x20021000u);

    shizuku::armv8m_prepare_resume(p_thread, core, objects);
    assert(ARCH::last_grant_limit == 0);
    assert(shizuku::armv8m_prepare_resume(u_thread, core, objects) == &u_ctx);
    assert(ARCH::last_grant_base == next.base && ARCH::last_grant_limit == next.limit);
    assert(u_ctx.region_base == next.base && u_ctx.region_limit == next.limit);
    assert(ARCH::last_caller_object == kCallerObject);
  }
}

} // namespace

int main() {
  test_unprivileged_depth_zero_uses_full_window();
  test_unprivileged_valid_ceilings();
  test_unprivileged_invalid_ceilings_panic();
  test_privileged_skips_u_ceiling_and_closes_region2();
  test_interrupt_during_privileged_call_then_resume_unprivileged();
  return 0;
}
