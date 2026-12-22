#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "shizuku/armv8m_resume.hpp"
#include "shizuku/native_call.hpp"
#include "tests/arm_inplace/arm_inplace_fixture.hpp"

namespace shizuku {
KERNEL kernel_instance;
} // namespace shizuku

namespace {

using BaseArch = shizuku::archs::armv8m_window_host_base;
using OldArch = shizuku::archs::armv8m_window_host<false>;
using NewArch = shizuku::archs::armv8m_window_host<true>;
using NoTraitArch = shizuku::archs::armv8m_window_host_no_trait;

template <class A>
concept has_object_window_at_resume_trait = requires {
  shizuku::arch_object_window_at_resume<A>();
};
static_assert(!has_object_window_at_resume_trait<NoTraitArch>,
              "Arch without OBJECT_WINDOW_AT_RESUME must be rejected");
static_assert(!shizuku::protection_backend<NoTraitArch>,
              "Arch without OBJECT_WINDOW_AT_RESUME must fail protection_backend");
static_assert(!shizuku::arch_object_window_at_resume<OldArch>(),
              "OBJECT_WINDOW_AT_RESUME == false must be detected as false");
static_assert(shizuku::arch_object_window_at_resume<NewArch>(),
              "OBJECT_WINDOW_AT_RESUME == true must be detected as true");

constexpr uint32_t kSvcHandlerObj = 1u;
constexpr uint32_t kObjU1 = 2u;
constexpr uint32_t kObjU2 = 3u;
constexpr uint32_t kObjU3 = 4u;
constexpr uint32_t kObjP1 = 5u;
constexpr uint32_t kObjP2 = 6u;
constexpr uint32_t kObjUHandler = 7u;

struct window_test_kobj : mock_kobj {
  bool m_privileged[OBJECT_COUNT]{};
  mutable unsigned grant_reads = 0;
  bool privileged_of(uintptr_t id) const {
    return id < OBJECT_COUNT ? m_privileged[id] : false;
  }
  shizuku::native::return_region_window return_region(uintptr_t id) const {
    ++grant_reads;
    return mock_kobj::return_region(id);
  }
  bool return_region_is_closed(uintptr_t id) const {
    return id >= OBJECT_COUNT || m_region_limit[id] == 0;
  }
};

struct mpu_snapshot {
  BaseArch::region_shadow shadow[BaseArch::MPU_REGION_COUNT]{};
  BaseArch::region_shadow hw[BaseArch::MPU_REGION_COUNT]{};
  bool dirty = false;
  uint32_t control = 0;
  uint32_t region_base = 0;
  uint32_t region_limit = 0;
  uint32_t depth = 0;
  uint32_t call_count = 0;
  uint32_t identity_object = 0;
  uint32_t r0 = 0;
  uint32_t r1 = 0;
  bool scrub = false;

  bool mpu_regions_equal(const mpu_snapshot &other) const {
    for (unsigned i = 0; i < BaseArch::MPU_REGION_COUNT; ++i) {
      if (!(shadow[i] == other.shadow[i])) return false;
      if (!(hw[i] == other.hw[i])) return false;
    }
    return dirty == other.dirty;
  }
};

struct stack_arena {
  static constexpr uintptr_t kSimStackBase = 0x20010000u;
  static constexpr size_t kStackSize = 8192u;
  static constexpr uintptr_t kSimStackTop = kSimStackBase + kStackSize;
  alignas(64) uint8_t storage[kStackSize]{};

  uintptr_t host_base() const { return reinterpret_cast<uintptr_t>(storage); }
  uintptr_t host_top() const { return host_base() + kStackSize; }

  uintptr_t to_sim(uintptr_t host_addr) const {
    assert(host_addr >= host_base() && host_addr <= host_top());
    return kSimStackBase + (host_addr - host_base());
  }

  uintptr_t to_host(uintptr_t sim_addr) const {
    assert(sim_addr >= kSimStackBase && sim_addr <= kSimStackTop);
    return host_base() + (sim_addr - kSimStackBase);
  }
};

// Mirrors armv8m_svc.hpp:39 stack_ceiling(thread).
uintptr_t compute_stack_ceiling(const shizuku::KERNEL::THREAD &thread,
                                const stack_arena &arena) {
  return thread.call_stack.depth != 0
             ? BaseArch::record_return_sp(thread.call_stack.top)
             : arena.host_top();
}

// Drives the real shizuku::armv8m_prepare_resume, temporarily translating
// call_stack.top to its 32-bit simulated address for the 32-bit stack_rbar/rlar
// ceiling check in armv8m_resume.hpp (not needed on 32-bit RP2350 target).
template <class Objects>
void drive_prepare_resume(shizuku::KERNEL::THREAD &thread,
                          BaseArch::core_num core,
                          const Objects &objects,
                          const stack_arena &arena) {
  const uintptr_t saved_top = thread.call_stack.top;
  if (thread.call_stack.depth != 0) {
    thread.call_stack.top = arena.to_sim(saved_top);
  }
  auto *resumed = shizuku::armv8m_prepare_resume(thread, core, objects);
  assert(resumed == thread.context);
  thread.call_stack.top = saved_top;
}

mpu_snapshot capture_snapshot(const shizuku::KERNEL::THREAD &thread,
                              const BaseArch::context_t &ctx,
                              uint32_t core_idx) {
  mpu_snapshot snap{};
  for (unsigned i = 0; i < BaseArch::MPU_REGION_COUNT; ++i) {
    snap.shadow[i] = BaseArch::s_programmed_region[core_idx][i];
    snap.hw[i] = BaseArch::s_fake_mpu_hw[core_idx][i];
  }
  snap.dirty = BaseArch::s_mpu_dirty[core_idx];
  snap.control = ctx.control;
  snap.region_base = ctx.region_base;
  snap.region_limit = ctx.region_limit;
  snap.depth = thread.call_stack.depth;
  snap.call_count = thread.call_stack.call_count;
  snap.identity_object = thread.identity_object();
  snap.r0 = ctx.sp->r0;
  snap.r1 = ctx.sp->r1;
  snap.scrub = BaseArch::s_resume_scrub[core_idx];
  return snap;
}

void configure_objects(window_test_kobj &kobj) {
  kobj = {};
  BaseArch::reset_mpu_state();
  shizuku::BOARD::panic_calls = 0;
  shizuku::kernel_instance.pending_step_calls = 0;

  // Unprivileged objects with distinct DATA, MMIO, and grant windows.
  assert(BaseArch::set_object_bounds(kObjU1, 0x20020000u, 0x20020400u,
                                     0x40070000u, 0x40071000u));
  kobj.m_privileged[kObjU1] = false;
  kobj.m_region_base[kObjU1] = 0x10100000u;
  kobj.m_region_limit[kObjU1] = 0x10100200u;

  assert(BaseArch::set_object_bounds(kObjU2, 0x20030000u, 0x20030800u,
                                     0x40080000u, 0x40081000u));
  kobj.m_privileged[kObjU2] = false;
  kobj.m_region_base[kObjU2] = 0x10110000u;
  kobj.m_region_limit[kObjU2] = 0x10110400u;

  assert(BaseArch::set_object_bounds(kObjU3, 0x20040000u, 0x20040200u,
                                     0x40090000u, 0x40091000u));
  kobj.m_privileged[kObjU3] = false;
  kobj.m_region_base[kObjU3] = 0;
  kobj.m_region_limit[kObjU3] = 0;

  assert(BaseArch::set_object_bounds(kObjUHandler, 0x20050000u, 0x20050200u,
                                     0x400A0000u, 0x400A1000u));
  kobj.m_privileged[kObjUHandler] = false;
  kobj.m_region_base[kObjUHandler] = 0x10130000u;
  kobj.m_region_limit[kObjUHandler] = 0x10130100u;

  // Privileged objects (no object DATA/MMIO window switching).
  kobj.m_privileged[kObjP1] = true;
  kobj.m_region_base[kObjP1] = 0;
  kobj.m_region_limit[kObjP1] = 0;

  kobj.m_privileged[kObjP2] = true;
  kobj.m_region_base[kObjP2] = 0x10120000u;
  kobj.m_region_limit[kObjP2] = 0x10120100u;

  // Verify non-vacuous distinctness of encoded object windows.
  const auto w1 = BaseArch::s_object_windows[kObjU1];
  const auto w2 = BaseArch::s_object_windows[kObjU2];
  const auto w3 = BaseArch::s_object_windows[kObjU3];
  const auto wh = BaseArch::s_object_windows[kObjUHandler];
  assert(w1.data.rlar != 0 && w1.mmio.rlar != 0);
  assert(w2.data.rlar != 0 && w2.mmio.rlar != 0);
  assert(w3.data.rlar != 0 && w3.mmio.rlar != 0);
  assert(wh.data.rlar != 0 && wh.mmio.rlar != 0);
  assert(w1.data.rbar != w2.data.rbar && w1.mmio.rbar != w2.mmio.rbar);
  assert(w2.data.rbar != w3.data.rbar && w2.mmio.rbar != w3.mmio.rbar);
  assert(w1.data.rbar != w3.data.rbar && w3.data.rbar != wh.data.rbar);

  // Register methods callable by any object in our fixture (m_creator[id] == caller_id or caller == 1).
  auto add_method = [&](uint32_t callee, uint32_t method_idx, uintptr_t entry,
                        shizuku::object_kind kind = shizuku::object_kind::PLAIN) {
    kobj.m_row_valid[callee][method_idx] = true;
    kobj.m_rows[callee][method_idx] = {
        callee,
        kSvcHandlerObj,
        0,
        kind,
        kobj.m_privileged[callee],
        kobj.m_region_base[callee],
        kobj.m_region_limit[callee],
        1,
        entry,
    };
  };
  add_method(kObjU1, 0, 0x10001000u);
  add_method(kObjU2, 0, 0x10002000u);
  add_method(kObjU3, 0, 0x10003000u);
  add_method(kObjP1, 0, 0x10004000u);
  add_method(kObjP2, 0, 0x10005000u);
  add_method(kObjUHandler, 0, 0x10006000u, shizuku::object_kind::HANDLER);

  // Allow cross-calls between test objects via mock_kobj creator relationship or descriptor.
  kobj.m_creator[kObjU2] = kObjU1;
  kobj.m_creator[kObjP1] = kObjU1;
  kobj.m_creator[kObjU3] = kObjP1;
  kobj.m_creator[kObjP2] = kObjP1;
  kobj.m_creator[kObjUHandler] = kObjU2;

  // Descriptor setup for U1 -> U2 (slot 0) and P1 -> U3 (slot 1).
  kobj.m_object_versions[kObjU2] = 7u;
  kobj.m_descriptors[kObjU1][0] = {
      .seq = 2,
      .callee = (uint8_t)kObjU2,
      .target_entry = 0x10002100u,
      .owner_generation = 0,
      .target_generation = 7u,
      .parent_handler_object = kSvcHandlerObj,
      .parent_handler_entry = 0,
      .kind = shizuku::object_kind::PLAIN,
      .privileged = false,
      .region_base = kobj.m_region_base[kObjU2],
      .region_limit = kobj.m_region_limit[kObjU2],
  };
  kobj.m_object_versions[kObjU3] = 9u;
  kobj.m_descriptors[kObjP1][1] = {
      .seq = 4,
      .callee = (uint8_t)kObjU3,
      .target_entry = 0x10003100u,
      .owner_generation = 0,
      .target_generation = 9u,
      .parent_handler_object = kSvcHandlerObj,
      .parent_handler_entry = 0,
      .kind = shizuku::object_kind::PLAIN,
      .privileged = false,
      .region_base = kobj.m_region_base[kObjU3],
      .region_limit = kobj.m_region_limit[kObjU3],
  };
}

void init_thread_at(shizuku::KERNEL::THREAD &thread,
                    BaseArch::context_t &ctx,
                    stack_arena &arena,
                    uint32_t base_object,
                    bool base_priv,
                    const window_test_kobj &kobj,
                    BaseArch::core_num core) {
  ctx = {};
  auto *frame = reinterpret_cast<BaseArch::exception_frame_t *>(
      arena.host_top() - 96u - sizeof(BaseArch::exception_frame_t));
  *frame = {};
  frame->pc = 0x10000800u;
  frame->xPSR = 1u << 24;
  ctx.sp = frame;
  ctx.exc_return = 0xFFFFFFFDu;
  ctx.psplim = arena.host_base();
  BaseArch::set_priv(ctx, base_priv);
  const auto win = kobj.return_region(base_object);
  BaseArch::set_region_window(ctx, win.base, win.limit);

  thread = {};
  thread.context = &ctx;
  thread.base_object = base_object;
  thread.call_stack.base_privileged = base_priv ? 1u : 0u;
  const auto swin = BaseArch::encode_stack_window(
      stack_arena::kSimStackBase, stack_arena::kSimStackTop);
  thread.stack_rbar = swin.rbar;
  thread.stack_rlar = swin.rlar;
  thread.native_route = true;

  drive_prepare_resume(thread, core, kobj, arena);
}

void assert_unpriv_object_window(const mpu_snapshot &snap, uint32_t obj_id) {
  const auto &expected = BaseArch::s_object_windows[obj_id];
  assert(expected.owner_id == obj_id);
  assert(expected.data.rlar != 0 && expected.mmio.rlar != 0);
  assert(snap.shadow[BaseArch::REGION_DATA].rbar == expected.data.rbar);
  assert(snap.shadow[BaseArch::REGION_DATA].rlar == expected.data.rlar);
  assert(snap.shadow[BaseArch::REGION_MMIO].rbar == expected.mmio.rbar);
  assert(snap.shadow[BaseArch::REGION_MMIO].rlar == expected.mmio.rlar);
  assert(snap.hw[BaseArch::REGION_DATA].rbar == expected.data.rbar);
  assert(snap.hw[BaseArch::REGION_DATA].rlar == expected.data.rlar);
  assert(snap.hw[BaseArch::REGION_MMIO].rbar == expected.mmio.rbar);
  assert(snap.hw[BaseArch::REGION_MMIO].rlar == expected.mmio.rlar);
}

void assert_snapshot_match(const mpu_snapshot &old_s,
                           const mpu_snapshot &new_s,
                           bool dest_unpriv,
                           uint32_t dest_obj) {
  assert(old_s.mpu_regions_equal(new_s));
  assert(!new_s.dirty);
  assert(old_s.control == new_s.control);
  assert(old_s.region_base == new_s.region_base);
  assert(old_s.region_limit == new_s.region_limit);
  assert(old_s.depth == new_s.depth);
  assert(old_s.call_count == new_s.call_count);
  assert(old_s.identity_object == new_s.identity_object);
  assert(old_s.r0 == new_s.r0 && old_s.r1 == new_s.r1);
  assert(old_s.scrub == new_s.scrub);
  if (dest_unpriv) {
    assert((new_s.control & 1u) == 1u);
    assert(new_s.identity_object == dest_obj);
    assert_unpriv_object_window(new_s, dest_obj);
    assert(new_s.shadow[BaseArch::REGION_STACK].rlar != 0);
  } else {
    assert((new_s.control & 1u) == 0u);
    assert(new_s.shadow[BaseArch::REGION_STACK].rbar == 0u);
    assert(new_s.shadow[BaseArch::REGION_STACK].rlar == 0u);
  }
}

// Descend simulated thread SP by 256B (32B-aligned) to model callee frame usage.
BaseArch::exception_frame_t *alloc_callee_frame(BaseArch::context_t &ctx) {
  const uintptr_t cur_ret_sp = BaseArch::call_return_sp(ctx);
  auto *callee_frame = reinterpret_cast<BaseArch::exception_frame_t *>(
      cur_ret_sp - 256u - sizeof(BaseArch::exception_frame_t));
  *callee_frame = {};
  callee_frame->xPSR = 1u << 24;
  ctx.sp = callee_frame;
  return callee_frame;
}

// ---------------------------------------------------------------------------
// 1. All 4 privilege transitions (U->U, U->P, P->U, P->P): entry & return
// ---------------------------------------------------------------------------
template <typename ArchVariant>
struct transition_result {
  mpu_snapshot after_entry;
  mpu_snapshot after_return;
  unsigned entry_callee_calls = 0;
  unsigned entry_caller_calls = 0;
  unsigned return_callee_calls = 0;
  unsigned return_caller_calls = 0;
};

template <typename ArchVariant, bool Trim = false>
transition_result<ArchVariant> run_single_transition(
    uint32_t caller_obj, bool caller_priv,
    uint32_t callee_obj, bool callee_priv,
    bool preempt_while_in_callee,
    bool use_return_stub, bool revoke_grant = false, bool pending_scrub = false) {
  window_test_kobj kobj;
  configure_objects(kobj);
  BaseArch::s_trim_object_window = Trim;
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);
  constexpr BaseArch::region_shadow disabled{0x20018006u, 0x20018fe0u};
  BaseArch::s_fake_mpu_hw[core.index()][BaseArch::REGION_UNUSED] = disabled;

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, caller_obj, caller_priv, kobj, core);

  // If caller is privileged (P->U or P->P), seed the MPU DATA/MMIO with a
  // different object (kObjU1) before the call so P->U must genuinely switch to callee_obj.
  if (caller_priv) {
    BaseArch::ensure_object_window(kObjU1, core);
    BaseArch::mpu_sync(core);
  }

  // Call entry
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  auto *frame = ctx.sp;
  frame->pc = 0x10001100u;
  frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  frame->r1 = callee_obj;
  frame->r2 = 0;
  frame->r3 = 0x42u;

  BaseArch::s_switch_callee_calls = 0;
  BaseArch::s_switch_caller_calls = 0;
  const bool moved = shizuku::native::try_call_method_in_place(
      kernel, thread, ctx, kobj, core);
  assert(moved);

  transition_result<ArchVariant> res{};
  res.entry_callee_calls = BaseArch::s_switch_callee_calls;
  res.entry_caller_calls = BaseArch::s_switch_caller_calls;

  drive_prepare_resume(thread, core, kobj, arena);
  res.after_entry = capture_snapshot(thread, ctx, core.index());

  if (preempt_while_in_callee) {
    // Simulate another unprivileged object (kObjU3) running on the same core
    // during the callee execution (e.g., PendSV context switch and back).
    BaseArch::ensure_object_window(kObjU3, core);
    BaseArch::mpu_sync(core);
  }

  // Callee return
  auto *ret_frame = ctx.sp;
  ret_frame->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
  ret_frame->r1 = 0;
  ret_frame->r2 = 0xABCDu;
  ret_frame->r3 = (uint32_t)shizuku::object_error::OK;
  ret_frame->r12 = use_return_stub ? shizuku::RETURN_STUB_MARKER : 0u;

  BaseArch::s_switch_callee_calls = 0;
  BaseArch::s_switch_caller_calls = 0;
  BaseArch::s_resume_scrub[core.index()] = pending_scrub;
  kobj.grant_reads = 0;
  const auto st = shizuku::native::exit_in_place<
      mock_kernel<ArchVariant>, window_test_kobj, false, Trim>(kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);

  if (revoke_grant || pending_scrub || Trim) {
    const bool skip = (Trim && !caller_priv && !pending_scrub) ||
                      (caller_priv && callee_priv && kobj.return_region_is_closed(caller_obj));
    assert(kobj.grant_reads == (skip ? 0u : 1u));
    assert(ctx.region_base == (skip ? 0u : kobj.m_region_base[caller_obj]));
    assert(ctx.region_limit == (skip ? 0u : kobj.m_region_limit[caller_obj]));
  }
  if (revoke_grant) {
    // Model publication by the other core after the pop and before the final grant read.
    kobj.m_region_base[caller_obj] = 0;
    kobj.m_region_limit[caller_obj] = 0;
  }
  res.return_callee_calls = BaseArch::s_switch_callee_calls;
  res.return_caller_calls = BaseArch::s_switch_caller_calls;

  const unsigned reads_before_resume = kobj.grant_reads;
  drive_prepare_resume(thread, core, kobj, arena);
  assert(kobj.grant_reads == reads_before_resume + (caller_priv ? 0u : 1u));
  res.after_return = capture_snapshot(thread, ctx, core.index());
  assert(res.after_return.hw[BaseArch::REGION_UNUSED] == disabled);
  return res;
}

void test_direct_exit_grant_refresh() {
  for (const bool revoke : {false, true}) {
    for (const bool pending_scrub : {false, true}) {
      const auto c0 = run_single_transition<NewArch>(
          kObjU1, false, kObjU2, false, false, true, revoke, pending_scrub);
      const auto trim = run_single_transition<NewArch, true>(
          kObjU1, false, kObjU2, false, false, true, revoke, pending_scrub);
      assert_snapshot_match(c0.after_entry, trim.after_entry, true, kObjU2);
      assert_snapshot_match(c0.after_return, trim.after_return, true, kObjU1);
      assert(trim.after_return.region_base == (revoke ? 0u : 0x10100000u));
      assert(trim.after_return.region_limit == (revoke ? 0u : 0x10100200u));
      assert((trim.after_return.hw[BaseArch::GRANT_REGION_INDEX].rlar != 0) == !revoke);
      if (revoke) {
        const auto old_grant = BaseArch::grant_window_entry(0x10100000u, 0x10100200u);
        // U2 ran with its own grant. Closing it writes RLAR and retains its physical RBAR.
        assert(trim.after_return.hw[BaseArch::GRANT_REGION_INDEX].rbar ==
               trim.after_entry.hw[BaseArch::GRANT_REGION_INDEX].rbar);
        assert(trim.after_return.hw[BaseArch::GRANT_REGION_INDEX].rbar != old_grant.rbar);
      }
    }
  }
  for (const auto caller : {kObjP1, kObjP2}) {
    const auto callee = caller == kObjP1 ? kObjP2 : kObjP1;
    const auto c0 = run_single_transition<NewArch>(caller, true, callee, true, false, false);
    const auto trim = run_single_transition<NewArch, true>(caller, true, callee, true, false, false);
    assert_snapshot_match(c0.after_return, trim.after_return, false, caller);
  }
}

void test_four_privilege_transitions() {
  struct case_spec {
    const char *name;
    uint32_t caller_obj;
    bool caller_priv;
    uint32_t callee_obj;
    bool callee_priv;
    bool preempt;
    bool return_stub;
  };
  const case_spec cases[] = {
      {"U->U (EXIT_METHOD)", kObjU1, false, kObjU2, false, false, false},
      {"U->U (RETURN_STUB)", kObjU1, false, kObjU2, false, false, true},
      {"U->P (with core preemption)", kObjU1, false, kObjP1, true, true, false},
      {"P->U", kObjP1, true, kObjU3, false, false, false},
      {"P->P", kObjP1, true, kObjP2, true, false, false},
  };

  for (const auto &c : cases) {
    const auto old_r = run_single_transition<OldArch>(
        c.caller_obj, c.caller_priv, c.callee_obj, c.callee_priv, c.preempt, c.return_stub);
    const auto new_r = run_single_transition<NewArch>(
        c.caller_obj, c.caller_priv, c.callee_obj, c.callee_priv, c.preempt, c.return_stub);

    // native_call.hpp must skip protection switches when OBJECT_WINDOW_AT_RESUME == true.
    assert(new_r.entry_callee_calls == 0);
    assert(new_r.entry_caller_calls == 0);
    assert(new_r.return_callee_calls == 0);
    assert(new_r.return_caller_calls == 0);

    // Old (OBJECT_WINDOW_AT_RESUME == false) behavior still switches in native_call.hpp.
    assert(old_r.entry_callee_calls == 1);
    assert(old_r.return_caller_calls == (!c.caller_priv ? 1u : 0u));

    // Equivalence of all MPU shadow/hw regions after armv8m_prepare_resume + non-vacuity.
    assert_snapshot_match(old_r.after_entry, new_r.after_entry, !c.callee_priv, c.callee_obj);
    assert_snapshot_match(old_r.after_return, new_r.after_return, !c.caller_priv, c.caller_obj);

    // Non-vacuous cross-check for U->U: entry window (U2) differs from return window (U1).
    if (!c.caller_priv && !c.callee_priv) {
      assert(new_r.after_entry.shadow[BaseArch::REGION_DATA].rbar !=
             new_r.after_return.shadow[BaseArch::REGION_DATA].rbar);
      assert(new_r.after_entry.shadow[BaseArch::REGION_MMIO].rbar !=
             new_r.after_return.shadow[BaseArch::REGION_MMIO].rbar);
    }
    printf("  [PASS] %s\n", c.name);
  }
}

// ---------------------------------------------------------------------------
// 2. Descriptor call path (U->U and P->U) + descriptor errors
// ---------------------------------------------------------------------------
template <typename ArchVariant>
std::pair<mpu_snapshot, mpu_snapshot> run_descriptor_flow(
    uint32_t caller_obj, bool caller_priv, uint32_t desc_idx, uint32_t expected_callee) {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, caller_obj, caller_priv, kobj, core);
  if (caller_priv) {
    BaseArch::ensure_object_window(kObjU1, core);
    BaseArch::mpu_sync(core);
  }

  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  auto *frame = ctx.sp;
  frame->pc = 0x10001200u;
  frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR;
  frame->r1 = desc_idx;
  frame->r2 = 0x55AAu;

  BaseArch::s_switch_callee_calls = 0;
  shizuku::native::call_descriptor_in_place(kernel, thread, ctx, kobj, core);
  assert(thread.call_stack.depth == 1);
  assert(frame->r0 == 0x55AAu);
  if constexpr (shizuku::arch_object_window_at_resume<ArchVariant>()) {
    assert(BaseArch::s_switch_callee_calls == 0);
  } else {
    assert(BaseArch::s_switch_callee_calls == 1);
  }

  drive_prepare_resume(thread, core, kobj, arena);
  const mpu_snapshot entry_snap = capture_snapshot(thread, ctx, core.index());
  assert(entry_snap.identity_object == expected_callee);

  frame->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
  frame->r1 = 0;
  frame->r2 = 0x7788u;
  frame->r3 = (uint32_t)shizuku::object_error::OK;
  frame->r12 = 0;

  BaseArch::s_switch_caller_calls = 0;
  const auto st = shizuku::native::exit_in_place<mock_kernel<ArchVariant>, window_test_kobj, false>(
      kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);
  if constexpr (shizuku::arch_object_window_at_resume<ArchVariant>()) {
    assert(BaseArch::s_switch_caller_calls == 0);
  } else {
    assert(BaseArch::s_switch_caller_calls == (!caller_priv ? 1u : 0u));
  }

  drive_prepare_resume(thread, core, kobj, arena);
  const mpu_snapshot return_snap = capture_snapshot(thread, ctx, core.index());
  return {entry_snap, return_snap};
}

void test_descriptor_calls() {
  {
    const auto old_p = run_descriptor_flow<OldArch>(kObjU1, false, 0u, kObjU2);
    const auto new_p = run_descriptor_flow<NewArch>(kObjU1, false, 0u, kObjU2);
    assert_snapshot_match(old_p.first, new_p.first, true, kObjU2);
    assert_snapshot_match(old_p.second, new_p.second, true, kObjU1);
    printf("  [PASS] descriptor U->U\n");
  }
  {
    const auto old_p = run_descriptor_flow<OldArch>(kObjP1, true, 1u, kObjU3);
    const auto new_p = run_descriptor_flow<NewArch>(kObjP1, true, 1u, kObjU3);
    assert_snapshot_match(old_p.first, new_p.first, true, kObjU3);
    assert_snapshot_match(old_p.second, new_p.second, false, kObjP1);
    printf("  [PASS] descriptor P->U\n");
  }
}

// ---------------------------------------------------------------------------
// 3. Multi-level unwind:
//    - unwind_in_place: U1 -> U2 -> P1 -> U3 => U1 (count=3)
//    - unwind_in_place: P1 -> U2 -> U3 => P1 (count=2)
//    - EXIT_METHOD multi-pop: U1 -> U2 + LEDGER_DISPATCH(floor=0) => U1 (count=2)
//    - FORWARD_CHILD_EXIT: U1 -> UHandler (Forward=true, scrub) => U1
// ---------------------------------------------------------------------------
template <typename ArchVariant>
mpu_snapshot run_multilevel_u_to_u3_unwind_to_u1() {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjU1, false, kobj, core);

  // Step 1: U1 -> U2
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  ctx.sp->pc = 0x10001010u;
  ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  ctx.sp->r1 = kObjU2;
  ctx.sp->r2 = 0;
  ctx.sp->r3 = 1u;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);

  // Step 2: U2 -> P1 (need kObjP1 callable from U2)
  kobj.m_creator[kObjP1] = kObjU2;
  auto *f_u2 = alloc_callee_frame(ctx);
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  f_u2->pc = 0x10002020u;
  f_u2->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  f_u2->r1 = kObjP1;
  f_u2->r2 = 0;
  f_u2->r3 = 2u;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);

  // Step 3: P1 -> U3
  auto *f_p1 = alloc_callee_frame(ctx);
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  f_p1->pc = 0x10004040u;
  f_p1->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  f_p1->r1 = kObjU3;
  f_p1->r2 = 0;
  f_p1->r3 = 3u;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);
  assert(thread.call_stack.depth == 3);
  assert_unpriv_object_window(capture_snapshot(thread, ctx, core.index()), kObjU3);

  // Unwind 3 levels directly back to U1 via unwind_in_place.
  typename mock_kernel<ArchVariant>::FRAME *out_frame = nullptr;
  BaseArch::s_switch_caller_calls = 0;
  const bool ok = shizuku::native::unwind_in_place<mock_kernel<ArchVariant>, window_test_kobj, true>(
      kobj, thread, ctx, out_frame, 3u, true, core,
      (uintptr_t)shizuku::object_error::OK, 0x9001u);
  assert(ok);
  assert(thread.call_stack.depth == 0);
  assert(BaseArch::s_resume_scrub[core.index()]);
  if constexpr (shizuku::arch_object_window_at_resume<ArchVariant>()) {
    assert(BaseArch::s_switch_caller_calls == 0);
  } else {
    assert(BaseArch::s_switch_caller_calls == 1);
  }

  drive_prepare_resume(thread, core, kobj, arena);
  return capture_snapshot(thread, ctx, core.index());
}

template <typename ArchVariant>
mpu_snapshot run_multilevel_p1_to_u3_unwind_to_p1() {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjP1, true, kobj, core);
  kobj.m_creator[kObjU2] = kObjP1;
  kobj.m_creator[kObjU3] = kObjU2;

  // P1 -> U2
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  ctx.sp->pc = 0x10004010u;
  ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  ctx.sp->r1 = kObjU2;
  ctx.sp->r2 = 0;
  ctx.sp->r3 = 1u;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);

  // U2 -> U3
  auto *f_u2 = alloc_callee_frame(ctx);
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  f_u2->pc = 0x10002010u;
  f_u2->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  f_u2->r1 = kObjU3;
  f_u2->r2 = 0;
  f_u2->r3 = 2u;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);
  assert(thread.call_stack.depth == 2);

  // Unwind 2 levels back to P1 via unwind_in_place.
  typename mock_kernel<ArchVariant>::FRAME *out_frame = nullptr;
  BaseArch::s_switch_caller_calls = 0;
  const bool ok = shizuku::native::unwind_in_place<mock_kernel<ArchVariant>, window_test_kobj, true>(
      kobj, thread, ctx, out_frame, 2u, true, core,
      (uintptr_t)shizuku::object_error::OK, 0x7001u);
  assert(ok);
  assert(thread.call_stack.depth == 0);
  assert(BaseArch::s_switch_caller_calls == 0); // P1 is privileged

  drive_prepare_resume(thread, core, kobj, arena);
  return capture_snapshot(thread, ctx, core.index());
}

template <typename ArchVariant, bool Trim = false>
mpu_snapshot run_exit_method_multilevel_dispatch_unwind() {
  window_test_kobj kobj;
  configure_objects(kobj);
  BaseArch::s_trim_object_window = Trim;
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjU1, false, kobj, core);

  // U1 -> U2 (depth=1, floor=0)
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  ctx.sp->pc = 0x10001010u;
  ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  ctx.sp->r1 = kObjU2;
  ctx.sp->r2 = 0;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);

  // Nested LEDGER_DISPATCH frame inside U2 with same unwind_floor=0 (depth=2, floor=0)
  auto *f_disp = alloc_callee_frame(ctx);
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  f_disp->pc = 0x10002220u;
  assert((shizuku::header_push_of<ArchVariant>(
      thread, ctx, *f_disp, mock_kernel<ArchVariant>::LEDGER_DISPATCH, 0u)));
  assert(thread.call_stack.depth == 2);

  f_disp->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
  f_disp->r1 = 0u; // unwind 2 levels (depth=2 -> d=0 == floor)
  f_disp->r2 = 0x5511u;
  f_disp->r3 = (uint32_t)shizuku::object_error::OK;
  f_disp->r12 = 0;

  BaseArch::s_switch_caller_calls = 0;
  kobj.grant_reads = 0;
  const auto st = shizuku::native::exit_in_place<
      mock_kernel<ArchVariant>, window_test_kobj, false, Trim>(kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);
  assert(thread.call_stack.depth == 0);
  assert(BaseArch::s_resume_scrub[core.index()]);
  assert(kobj.grant_reads == 1 && ctx.region_limit == kobj.m_region_limit[kObjU1]);
  if constexpr (shizuku::arch_object_window_at_resume<ArchVariant>()) {
    assert(BaseArch::s_switch_caller_calls == 0);
  } else {
    assert(BaseArch::s_switch_caller_calls == 1);
  }

  drive_prepare_resume(thread, core, kobj, arena);
  return capture_snapshot(thread, ctx, core.index());
}

template <typename ArchVariant>
mpu_snapshot run_forward_child_exit_unwind() {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjU1, false, kobj, core);
  kobj.m_creator[kObjUHandler] = kObjU1;

  // U1 -> UHandler (depth=1, floor=0)
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  ctx.sp->pc = 0x10001010u;
  ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  ctx.sp->r1 = kObjUHandler;
  ctx.sp->r2 = 0;
  ctx.sp->r3 = 0;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  drive_prepare_resume(thread, core, kobj, arena);
  assert(thread.call_stack.depth == 1);

  // Nested LEDGER_DISPATCH under UHandler with floor=0 and kind=HANDLER (depth=2, floor=0)
  auto *f_disp = alloc_callee_frame(ctx);
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  f_disp->pc = 0x10006020u;
  assert((shizuku::header_push_of<ArchVariant>(
      thread, ctx, *f_disp, mock_kernel<ArchVariant>::LEDGER_DISPATCH, 0u)));
  thread.ledger_top_mut().kind = (uint8_t)shizuku::object_kind::HANDLER;
  thread.ledger_top_mut().object = kObjUHandler;
  assert(thread.call_stack.depth == 2);

  f_disp->r0 = (uint32_t)shizuku::object_api::FORWARD_CHILD_EXIT;
  f_disp->r1 = 0;
  f_disp->r2 = 0x4321u;
  f_disp->r3 = (uint32_t)shizuku::object_error::OK;
  f_disp->r12 = 0;

  BaseArch::s_switch_caller_calls = 0;
  const auto st = shizuku::native::exit_in_place<mock_kernel<ArchVariant>, window_test_kobj, true>(
      kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);
  assert(thread.call_stack.depth == 0);
  assert(BaseArch::s_resume_scrub[core.index()]);
  if constexpr (shizuku::arch_object_window_at_resume<ArchVariant>()) {
    assert(BaseArch::s_switch_caller_calls == 0);
  } else {
    assert(BaseArch::s_switch_caller_calls == 1);
  }

  drive_prepare_resume(thread, core, kobj, arena);
  return capture_snapshot(thread, ctx, core.index());
}

void test_multilevel_unwinds() {
  {
    const auto old_s = run_multilevel_u_to_u3_unwind_to_u1<OldArch>();
    const auto new_s = run_multilevel_u_to_u3_unwind_to_u1<NewArch>();
    assert_snapshot_match(old_s, new_s, true, kObjU1);
    assert(new_s.r0 == (uint32_t)shizuku::object_error::OK && new_s.r1 == 0x9001u);
    printf("  [PASS] multi-level unwind U1->U2->P1->U3 => U1\n");
  }
  {
    const auto old_s = run_multilevel_p1_to_u3_unwind_to_p1<OldArch>();
    const auto new_s = run_multilevel_p1_to_u3_unwind_to_p1<NewArch>();
    assert_snapshot_match(old_s, new_s, false, kObjP1);
    assert(new_s.r0 == (uint32_t)shizuku::object_error::OK && new_s.r1 == 0x7001u);
    printf("  [PASS] multi-level unwind P1->U2->U3 => P1\n");
  }
  {
    const auto old_s = run_exit_method_multilevel_dispatch_unwind<OldArch>();
    const auto new_s = run_exit_method_multilevel_dispatch_unwind<NewArch>();
    assert_snapshot_match(old_s, new_s, true, kObjU1);
    assert(new_s.r0 == (uint32_t)shizuku::object_error::OK && new_s.r1 == 0x5511u);
    printf("  [PASS] EXIT_METHOD multi-level unwind (depth=2 -> 0)\n");
  }
  {
    const auto old_s = run_forward_child_exit_unwind<OldArch>();
    const auto new_s = run_forward_child_exit_unwind<NewArch>();
    assert_snapshot_match(old_s, new_s, true, kObjU1);
    assert(new_s.r0 == (uint32_t)shizuku::object_error::OK && new_s.r1 == 0x4321u);
    printf("  [PASS] FORWARD_CHILD_EXIT multi-level unwind U1->UHandler+dispatch => U1\n");
  }
}

// ---------------------------------------------------------------------------
// 4. Error paths: call rejected (BAD_OBJECT, BAD_METHOD, UNDECLARED_METHOD,
//    NOT_PRIVILEGED, NO_STACK), descriptor errors, EXIT UNWIND_REJECTED
// ---------------------------------------------------------------------------
enum class error_kind {
  BAD_OBJECT,
  NOT_PRIVILEGED,
  BAD_METHOD,
  UNDECLARED_METHOD,
  NO_STACK,
  BAD_DESCRIPTOR,
  STALE_DESCRIPTOR,
  UNWIND_REJECTED,
};

template <typename ArchVariant>
std::pair<mpu_snapshot, mpu_snapshot> run_error_case(error_kind kind) {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<ArchVariant> kernel;
  stack_arena arena;
  const auto core = make_test_core<ArchVariant>(0);

  typename mock_kernel<ArchVariant>::THREAD thread;
  typename mock_kernel<ArchVariant>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjU1, false, kobj, core);

  if (kind == error_kind::UNWIND_REJECTED) {
    // Enter U1 -> U2 first so floor = 1, depth = 1 -> then nested U2 -> U3 (floor = 1, depth = 2)
    ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
    ctx.sp->pc = 0x10001010u;
    ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    ctx.sp->r1 = kObjU2;
    ctx.sp->r2 = 0;
    assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    drive_prepare_resume(thread, core, kobj, arena);

    kobj.m_creator[kObjU3] = kObjU2;
    auto *f_u2 = alloc_callee_frame(ctx);
    ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
    f_u2->pc = 0x10002010u;
    f_u2->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    f_u2->r1 = kObjU3;
    f_u2->r2 = 0;
    assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    drive_prepare_resume(thread, core, kobj, arena);
    assert(thread.call_stack.depth == 2);
  }

  const mpu_snapshot before = capture_snapshot(thread, ctx, core.index());
  BaseArch::s_switch_callee_calls = 0;
  BaseArch::s_switch_caller_calls = 0;
  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  auto *frame = ctx.sp;

  switch (kind) {
  case error_kind::BAD_OBJECT:
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = window_test_kobj::OBJECT_COUNT + 5u;
    frame->r2 = 0;
    assert(!shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::BAD_OBJECT);
    break;
  case error_kind::NOT_PRIVILEGED:
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = kObjU3; // m_creator[kObjU3] == kObjP1 != kObjU1
    frame->r2 = 0;
    assert(!shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::NOT_PRIVILEGED);
    break;
  case error_kind::BAD_METHOD:
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = kObjU2;
    frame->r2 = 99u;
    assert(!shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::BAD_METHOD);
    break;
  case error_kind::UNDECLARED_METHOD:
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = kObjU2;
    frame->r2 = 5u;
    assert(!shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::UNDECLARED_METHOD);
    break;
  case error_kind::NO_STACK:
    // Real call_record_room_at check: raise psplim so reserve cannot fit.
    ctx.psplim = BaseArch::call_return_sp(ctx) - 64u;
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = kObjU2;
    frame->r2 = 0;
    assert(!shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::NO_STACK);
    break;
  case error_kind::BAD_DESCRIPTOR:
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR;
    frame->r1 = window_test_kobj::METHOD_DESCRIPTOR_CAPACITY + 1u;
    shizuku::native::call_descriptor_in_place(kernel, thread, ctx, kobj, core);
    assert(frame->r0 == (uint32_t)shizuku::object_error::BAD_DESCRIPTOR);
    break;
  case error_kind::STALE_DESCRIPTOR:
    kobj.m_object_versions[kObjU2] = 99u; // mismatch target_generation=7
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR;
    frame->r1 = 0u;
    shizuku::native::call_descriptor_in_place(kernel, thread, ctx, kobj, core);
    assert(frame->r0 == (uint32_t)shizuku::object_error::STALE_DESCRIPTOR);
    break;
  case error_kind::UNWIND_REJECTED: {
    frame->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
    frame->r1 = 0u; // illegal: depth == 2, floor == 1
    frame->r2 = 0;
    frame->r3 = 0;
    frame->r12 = 0;
    const auto st = shizuku::native::exit_in_place<mock_kernel<ArchVariant>, window_test_kobj, false>(
        kernel, kobj, thread, ctx, core);
    assert(st == shizuku::native::status::DONE);
    assert(frame->r0 == (uint32_t)shizuku::object_error::UNWIND_REJECTED);
    assert(frame->r1 == (uint32_t)shizuku::kernel_error::DEPTH_MISMATCH);
    break;
  }
  }

  assert(BaseArch::s_switch_callee_calls == 0);
  assert(BaseArch::s_switch_caller_calls == 0);
  const mpu_snapshot immediate = capture_snapshot(thread, ctx, core.index());
  assert(before.mpu_regions_equal(immediate));

  drive_prepare_resume(thread, core, kobj, arena);
  const mpu_snapshot at_resume = capture_snapshot(thread, ctx, core.index());
  return {immediate, at_resume};
}

void test_error_paths() {
  struct err_spec {
    const char *name;
    error_kind kind;
    uint32_t expected_obj;
  };
  const err_spec cases[] = {
      {"call rejected: BAD_OBJECT", error_kind::BAD_OBJECT, kObjU1},
      {"call rejected: NOT_PRIVILEGED", error_kind::NOT_PRIVILEGED, kObjU1},
      {"call rejected: BAD_METHOD", error_kind::BAD_METHOD, kObjU1},
      {"call rejected: UNDECLARED_METHOD", error_kind::UNDECLARED_METHOD, kObjU1},
      {"call rejected: NO_STACK", error_kind::NO_STACK, kObjU1},
      {"descriptor rejected: BAD_DESCRIPTOR", error_kind::BAD_DESCRIPTOR, kObjU1},
      {"descriptor rejected: STALE_DESCRIPTOR", error_kind::STALE_DESCRIPTOR, kObjU1},
      {"EXIT rejected: UNWIND_REJECTED", error_kind::UNWIND_REJECTED, kObjU3},
  };

  for (const auto &c : cases) {
    const auto old_p = run_error_case<OldArch>(c.kind);
    const auto new_p = run_error_case<NewArch>(c.kind);
    assert_snapshot_match(old_p.first, new_p.first, true, c.expected_obj);
    assert_snapshot_match(old_p.second, new_p.second, true, c.expected_obj);
    printf("  [PASS] %s\n", c.name);
  }
}

// ---------------------------------------------------------------------------
// 5. Multi-core isolation (core 0 and core 1 independent MPU shadow states)
// ---------------------------------------------------------------------------
template <typename ArchVariant>
std::pair<mpu_snapshot, mpu_snapshot> run_multicore_pair() {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_multicore_kernel<ArchVariant> kernel;
  stack_arena arena0, arena1;
  const auto core0 = make_test_core<ArchVariant>(0);
  const auto core1 = make_test_core<ArchVariant>(1);

  typename mock_multicore_kernel<ArchVariant>::THREAD t0, t1;
  typename mock_multicore_kernel<ArchVariant>::CONTEXT c0{}, c1{};
  init_thread_at(t0, c0, arena0, kObjU1, false, kobj, core0);
  init_thread_at(t1, c1, arena1, kObjP1, true, kobj, core1);
  BaseArch::ensure_object_window(kObjU1, core1);
  BaseArch::mpu_sync(core1);

  // Core 0: U1 -> U2
  c0.stack_ceiling = compute_stack_ceiling(t0, arena0);
  c0.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  c0.sp->r1 = kObjU2;
  c0.sp->r2 = 0;
  assert(shizuku::native::try_call_method_in_place(kernel, t0, c0, kobj, core0));
  drive_prepare_resume(t0, core0, kobj, arena0);

  // Core 1: P1 -> U3
  c1.stack_ceiling = compute_stack_ceiling(t1, arena1);
  c1.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  c1.sp->r1 = kObjU3;
  c1.sp->r2 = 0;
  assert(shizuku::native::try_call_method_in_place(kernel, t1, c1, kobj, core1));
  drive_prepare_resume(t1, core1, kobj, arena1);

  return {capture_snapshot(t0, c0, 0), capture_snapshot(t1, c1, 1)};
}

void test_multicore_isolation() {
  const auto old_mc = run_multicore_pair<OldArch>();
  const auto new_mc = run_multicore_pair<NewArch>();
  assert_snapshot_match(old_mc.first, new_mc.first, true, kObjU2);
  assert_snapshot_match(old_mc.second, new_mc.second, true, kObjU3);
  assert(new_mc.first.shadow[BaseArch::REGION_DATA].rbar !=
         new_mc.second.shadow[BaseArch::REGION_DATA].rbar);
  printf("  [PASS] multi-core isolation (core0=U2, core1=U3)\n");
}

// ---------------------------------------------------------------------------
// 6. Verify set_unprivileged_resume_metadata is NOT skipped when
//    OBJECT_WINDOW_AT_RESUME == true
// ---------------------------------------------------------------------------
struct metadata_arch : BaseArch {
  static constexpr bool OBJECT_WINDOW_AT_RESUME = true;
  static constexpr bool HAS_OBJECT_CODE_RANGE = true;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = true;
  static inline unsigned metadata_calls = 0;
  static inline uintptr_t last_ret_sp = 0;
  static inline bool last_scrub = false;

  static uintptr_t trusted_stack_top() { return 0x20012000u; }
  static void set_unprivileged_resume_metadata(exception_frame_t &,
                                               uintptr_t ret_sp,
                                               uintptr_t,
                                               bool scrub) {
    ++metadata_calls;
    last_ret_sp = ret_sp;
    last_scrub = scrub;
  }
};

void test_unprivileged_resume_metadata_preserved() {
  window_test_kobj kobj;
  configure_objects(kobj);
  mock_kernel<metadata_arch> kernel;
  stack_arena arena;
  const auto core = make_test_core<metadata_arch>(0);

  typename mock_kernel<metadata_arch>::THREAD thread;
  typename mock_kernel<metadata_arch>::CONTEXT ctx{};
  init_thread_at(thread, ctx, arena, kObjU1, false, kobj, core);

  ctx.stack_ceiling = compute_stack_ceiling(thread, arena);
  ctx.sp->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
  ctx.sp->r1 = kObjU2;
  ctx.sp->r2 = 0;
  assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));

  metadata_arch::metadata_calls = 0;
  BaseArch::s_switch_caller_calls = 0;
  ctx.sp->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
  ctx.sp->r1 = 0;
  ctx.sp->r2 = 123u;
  ctx.sp->r3 = 0;
  ctx.sp->r12 = 0;
  const auto st = shizuku::native::exit_in_place<mock_kernel<metadata_arch>, window_test_kobj, false>(
      kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);
  assert(metadata_arch::metadata_calls == 1);
  assert(BaseArch::s_switch_caller_calls == 0);
  printf("  [PASS] set_unprivileged_resume_metadata preserved while switch_caller_protection skipped\n");
}

} // namespace

// ---------------------------------------------------------------------------
// 閉じた窓の特権復帰の素通し: stack 窓 (region 2) と貸与窓 (region 5) がどちらも無効で、
// 戻り先にも貸与が無いときだけ何もしない。
// ---------------------------------------------------------------------------
void test_closed_privileged_resume() {
  window_test_kobj kobj;
  configure_objects(kobj);
  stack_arena arena;
  const auto core = make_test_core<NewArch>(0);
  const uint32_t c = core.index();
  const auto region = [&](uint32_t index) { return BaseArch::s_fake_mpu_hw[c][index]; };
  const auto closed = [&](uint32_t index) {
    return region(index).rlar == 0 && BaseArch::s_programmed_region[c][index].rlar == 0;
  };
  const auto same = [](BaseArch::region_shadow a, uintptr_t base, uintptr_t limit) {
    const auto want = BaseArch::grant_window_entry(base, limit);
    return a.rbar == want.rbar && a.rlar == want.rlar;
  };

  mock_kernel<NewArch>::THREAD u, u_nogrant, p_plain, p_grant;
  BaseArch::context_t u_ctx{}, u3_ctx{}, p1_ctx{}, p2_ctx{};
  stack_arena a2, a3, a4;
  init_thread_at(u, u_ctx, arena, kObjU1, false, kobj, core);
  init_thread_at(u_nogrant, u3_ctx, a2, kObjU3, false, kobj, core);
  init_thread_at(p_plain, p1_ctx, a3, kObjP1, true, kobj, core);
  init_thread_at(p_grant, p2_ctx, a4, kObjP2, true, kobj, core);

  // U (貸与あり) → 特権: region 2 と 5 が無効になる。
  drive_prepare_resume(u, core, kobj, arena);
  assert(!closed(BaseArch::REGION_STACK) && !closed(BaseArch::GRANT_REGION_INDEX));
  drive_prepare_resume(p_plain, core, kobj, a3);
  assert(closed(BaseArch::REGION_STACK) && closed(BaseArch::GRANT_REGION_INDEX));
  assert(!BaseArch::s_mpu_dirty[c]);

  // U (貸与なし) → 特権: 開いているのは stack 窓だけでも必ず閉じる。
  drive_prepare_resume(u_nogrant, core, kobj, a2);
  assert(!closed(BaseArch::REGION_STACK) && closed(BaseArch::GRANT_REGION_INDEX));
  drive_prepare_resume(p_plain, core, kobj, a3);
  assert(closed(BaseArch::REGION_STACK));

  // 貸与を持つ特権 object: region 5 は今までと同じ値。
  drive_prepare_resume(p_grant, core, kobj, a4);
  assert(same(region(BaseArch::GRANT_REGION_INDEX), kobj.m_region_base[kObjP2],
              kobj.m_region_limit[kObjP2]));
  assert(closed(BaseArch::REGION_STACK));

  // 特権 (貸与あり) → 特権 (貸与なし): stack 窓が閉じていても region 5 は閉じる。
  drive_prepare_resume(p_plain, core, kobj, a3);
  assert(closed(BaseArch::GRANT_REGION_INDEX));

  // 特権 → 特権で全部閉じている: MPU 書込みも DSB も無く、窓の経路に入らない。
  const unsigned dsb = BaseArch::s_dsb_calls[c];
  const unsigned sync = BaseArch::s_mpu_sync_calls[c];
  drive_prepare_resume(p_plain, core, kobj, a3);
  assert(closed(BaseArch::REGION_STACK) && closed(BaseArch::GRANT_REGION_INDEX));
  assert(BaseArch::s_dsb_calls[c] == dsb && BaseArch::s_mpu_sync_calls[c] == sync);

  // 素通しの後でも、U の復帰は窓を張り直す。
  drive_prepare_resume(u, core, kobj, arena);
  assert(!closed(BaseArch::REGION_STACK) && !closed(BaseArch::GRANT_REGION_INDEX));
  assert(BaseArch::s_mpu_sync_calls[c] == sync + 1);
  printf("  closed privileged resume: PASS\n");
}

// ---------------------------------------------------------------------------
// 貸与窓を書き換えた後の doorbell: 走り続けている activation の region 5 を書き直す。
// ---------------------------------------------------------------------------
void test_running_grant_refresh() {
  window_test_kobj kobj;
  configure_objects(kobj);
  stack_arena arena, a2, a3;
  const auto core = make_test_core<NewArch>(0);
  const uint32_t c = core.index();
  const auto region5 = [&] { return BaseArch::s_fake_mpu_hw[c][BaseArch::GRANT_REGION_INDEX]; };
  const auto lends = [&](uint32_t object) {
    const auto want = BaseArch::grant_window_entry(kobj.m_region_base[object],
                                                   kobj.m_region_limit[object]);
    return region5().rlar == want.rlar && (want.rlar == 0 || region5().rbar == want.rbar);
  };
  mock_kernel<NewArch>::THREAD u, p_plain, p_grant;
  BaseArch::context_t u_ctx{}, p1_ctx{}, p2_ctx{};
  init_thread_at(u, u_ctx, arena, kObjU1, false, kobj, core);
  init_thread_at(p_plain, p1_ctx, a2, kObjP1, true, kobj, core);
  init_thread_at(p_grant, p2_ctx, a3, kObjP2, true, kobj, core);

  unsigned asked = 0;
  auto *running = &u;
  const auto current = [&]() -> auto & {
    ++asked;
    return *running;
  };
  const auto doorbell = [&](bool unprivileged) {
    shizuku::armv8m_refresh_running_grant(unprivileged, current, core, kobj);
  };

  // 非特権が走っている: 縮める・移す・取り消す、のどれもその場で MPU に届き、DSB まで済む。
  drive_prepare_resume(u, core, kobj, arena);
  assert(region5().rlar != 0 && lends(kObjU1));
  kobj.m_region_base[kObjU1] = 0x10108000u;
  kobj.m_region_limit[kObjU1] = 0x10108100u;
  assert(!lends(kObjU1));
  doorbell(true);
  assert(lends(kObjU1) && !BaseArch::s_mpu_dirty[c]);
  assert(u_ctx.region_base == 0x10108000u && u_ctx.region_limit == 0x10108100u);
  kobj.m_region_limit[kObjU1] = 0;
  doorbell(true);
  assert(region5().rlar == 0 && u_ctx.region_limit == 0);
  // 閉じた後に開き直しても、走ったままの非特権に届く。
  kobj.m_region_limit[kObjU1] = 0x10108100u;
  doorbell(true);
  assert(region5().rlar != 0 && lends(kObjU1));

  // 特権で貸与窓が閉じている: thread を引かず、何も書かない。
  drive_prepare_resume(p_plain, core, kobj, a2);
  running = &p_plain;
  asked = 0;
  const unsigned sync = BaseArch::s_mpu_sync_calls[c];
  doorbell(false);
  assert(asked == 0 && region5().rlar == 0 && BaseArch::s_mpu_sync_calls[c] == sync);

  // 特権で貸与窓が開いている: 取消しが届く。
  drive_prepare_resume(p_grant, core, kobj, a3);
  running = &p_grant;
  assert(region5().rlar != 0);
  kobj.m_region_limit[kObjP2] = 0;
  doorbell(false);
  assert(asked == 1 && region5().rlar == 0);

  // 特権で context の窓は閉じているが region 5 には前の窓が残る (dispatch の activation など):
  // MPU を閉じ、context の窓は開き直さない。
  kobj.m_region_limit[kObjP2] = kobj.m_region_base[kObjP2] + 0x100u;
  BaseArch::apply_grant_window(kobj.m_region_base[kObjP2], kobj.m_region_limit[kObjP2], core);
  assert(region5().rlar != 0 && p2_ctx.region_limit == 0);
  doorbell(false);
  assert(region5().rlar == 0 && p2_ctx.region_limit == 0);
  printf("  running grant refresh: PASS\n");
}

int main() {
  printf("Starting armv8m_object_window_resume_test...\n");
  test_four_privilege_transitions();
  test_direct_exit_grant_refresh();
  const auto c0_unwind = run_exit_method_multilevel_dispatch_unwind<NewArch>();
  const auto trim_unwind = run_exit_method_multilevel_dispatch_unwind<NewArch, true>();
  assert_snapshot_match(c0_unwind, trim_unwind, true, kObjU1);
  test_descriptor_calls();
  test_multilevel_unwinds();
  test_error_paths();
  test_multicore_isolation();
  test_unprivileged_resume_metadata_preserved();
  test_closed_privileged_resume();
  test_running_grant_refresh();
  printf("All armv8m_object_window_resume_test checks PASSED!\n");
  return 0;
}
