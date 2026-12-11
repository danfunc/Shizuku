#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>

#include "shizuku/armv8m_resume.hpp"
#include "shizuku/native_call.hpp"
#include "shizuku/svc_direct.hpp"
#include "shizuku/svc_inline_cnt.hpp"
#include "tests/arm_inplace/arm_inplace_fixture.hpp"

static_assert(SHIZUKU_RP2350_SVC_INLINE_CNT == 0,
              "svc_inline_loop must keep IPC inline counter hooks disabled");
static_assert(SHIZUKU_RP2350_SVC_INLINE_LOOP == 1,
              "svc_inline_loop_test must run with SHIZUKU_RP2350_SVC_INLINE_LOOP=1");
static_assert(shizuku::svc_direct_table_consistent(),
              "svc_direct_of must match svc_attributes");
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::EXIT_METHOD) ==
                  shizuku::svc_direct_kind::EXIT_METHOD &&
              shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD) ==
                  shizuku::svc_direct_kind::CALL_METHOD &&
              shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR) ==
                  shizuku::svc_direct_kind::CALL_DESCRIPTOR,
              "API 2/4/33 must use direct SVC dispatch");

namespace shizuku {
KERNEL kernel_instance;
} // namespace shizuku

namespace {

using TestArch = shizuku::archs::armv8m_window_host<true>;

constexpr uint32_t kSvcHandlerObj = 1u;
constexpr uint32_t kObjParentP = 2u;
constexpr uint32_t kObjChildP = 3u;
constexpr uint32_t kObjParentU = 4u;
constexpr uint32_t kObjChildU = 5u;
constexpr uint32_t kObjChildPFromU = 6u;

struct loop_test_kobj : mock_kobj {
  bool m_privileged[OBJECT_COUNT]{};
  bool privileged_of(uintptr_t id) const {
    return id < OBJECT_COUNT ? m_privileged[id] : false;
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
    return kSimStackBase + (host_addr - host_base());
  }
};

template <class Objects>
void drive_prepare_resume(shizuku::KERNEL::THREAD &thread,
                          TestArch::core_num core,
                          const Objects &objects,
                          const stack_arena &arena) {
  const uintptr_t saved_top = thread.call_stack.top;
  if (thread.call_stack.depth != 0) {
    thread.call_stack.top = arena.to_sim(saved_top);
  }
  assert(shizuku::armv8m_prepare_resume(thread, core, objects) == thread.context);
  thread.call_stack.top = saved_top;
}

void setup_objects(loop_test_kobj &kobj) {
  TestArch::reset_mpu_state();
  assert(TestArch::set_object_bounds(kObjParentU, 0x20020000u, 0x20020100u, 0, 0));
  assert(TestArch::set_object_bounds(kObjChildU, 0x20030000u, 0x20030100u, 0, 0));
  kobj.m_privileged[kObjParentP] = true;
  kobj.m_privileged[kObjChildP] = true;
  kobj.m_privileged[kObjParentU] = false;
  kobj.m_privileged[kObjChildU] = false;
  kobj.m_privileged[kObjChildPFromU] = true;

  auto add = [&](uint32_t id, uint32_t creator, uintptr_t entry) {
    kobj.m_creator[id] = creator;
    kobj.m_row_valid[id][0] = true;
    kobj.m_rows[id][0] = {
        id, kSvcHandlerObj, 0, shizuku::object_kind::PLAIN,
        kobj.m_privileged[id], 0, 0, 1, entry,
    };
  };
  add(kObjParentP, kSvcHandlerObj, 0x10001000u);
  add(kObjChildP, kObjParentP, 0x10002000u);
  add(kObjParentU, kSvcHandlerObj, 0x10003000u);
  add(kObjChildU, kObjParentU, 0x10004000u);
  add(kObjChildPFromU, kObjParentU, 0x10005000u);

  kobj.m_object_versions[kObjChildP] = 3u;
  kobj.m_object_versions[kObjChildU] = 5u;
  kobj.m_object_versions[kObjChildPFromU] = 7u;
  kobj.m_descriptors[kObjParentP][0] = {
      .state = mock_kobj::DESCRIPTOR_VALID, .callee = (uint8_t)kObjChildP, .target_entry = 0x10002000u,
      .owner_generation = 0, .instance_generation = 3u,
      .parent_handler_object = kSvcHandlerObj, .parent_handler_entry = 0,
      .kind = shizuku::object_kind::PLAIN, .privileged = true,
  };
  kobj.m_descriptors[kObjParentU][0] = {
      .state = mock_kobj::DESCRIPTOR_VALID, .callee = (uint8_t)kObjChildPFromU, .target_entry = 0x10005000u,
      .owner_generation = 0, .instance_generation = 7u,
      .parent_handler_object = kSvcHandlerObj, .parent_handler_entry = 0,
      .kind = shizuku::object_kind::PLAIN, .privileged = true,
  };
  kobj.m_descriptors[kObjParentU][1] = {
      .state = mock_kobj::DESCRIPTOR_VALID, .callee = (uint8_t)kObjChildU, .target_entry = 0x10004000u,
      .owner_generation = 0, .instance_generation = 5u,
      .parent_handler_object = kSvcHandlerObj, .parent_handler_entry = 0,
      .kind = shizuku::object_kind::PLAIN, .privileged = false,
  };
}

void verify_roundtrip(uint32_t caller, uint32_t callee, bool use_descriptor,
                      uint32_t desc_slot) {
  loop_test_kobj kobj;
  setup_objects(kobj);
  mock_kernel<TestArch> kernel;
  stack_arena arena;
  const auto core = make_test_core<TestArch>(0);

  typename mock_kernel<TestArch>::CONTEXT ctx{};
  auto *frame = reinterpret_cast<TestArch::exception_frame_t *>(
      arena.host_top() - 96u - sizeof(TestArch::exception_frame_t));
  *frame = {};
  frame->pc = 0x10000800u;
  frame->xPSR = 1u << 24;
  ctx.sp = frame;
  ctx.exc_return = 0xFFFFFFFDu;
  ctx.psplim = arena.host_base();
  TestArch::set_priv(ctx, kobj.m_privileged[caller]);

  typename mock_kernel<TestArch>::THREAD thread{};
  thread.context = &ctx;
  thread.base_object = caller;
  thread.call_stack.base_privileged = kobj.m_privileged[caller] ? 1u : 0u;
  const auto swin = TestArch::encode_stack_window(
      stack_arena::kSimStackBase, stack_arena::kSimStackTop);
  thread.stack_rbar = swin.rbar;
  thread.stack_rlar = swin.rlar;
  thread.native_route = true;

  // Verify hook-free armv8m_prepare_resume signature (no Measure template parameter).
  drive_prepare_resume(thread, core, kobj, arena);
  assert(TestArch::context_unprivileged(ctx) == !kobj.m_privileged[caller]);

  ctx.stack_ceiling = arena.host_top();
  const auto entry_psplim = ctx.psplim;
  if (use_descriptor) {
    auto &descriptor = kobj.m_descriptors[caller][desc_slot];
    descriptor.state = mock_kobj::DESCRIPTOR_REVOKED;
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR;
    frame->r1 = desc_slot;
    frame->r2 = 41u;
    assert(!shizuku::native::try_call_descriptor_in_place(kernel, thread, ctx, kobj, core));
    assert(frame->r0 == (uint32_t)shizuku::object_error::STALE_DESCRIPTOR);
    assert(ctx.sp == frame && frame->pc == 0x10000800u);
    assert(thread.call_stack.depth == 0u && thread.call_stack.call_count == 0u);
    assert(thread.identity_object() == caller && thread.native_route);
    descriptor.state = mock_kobj::DESCRIPTOR_VALID;
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR;
    frame->r1 = desc_slot;
    frame->r2 = 41u;
    assert(shizuku::native::try_call_descriptor_in_place(kernel, thread, ctx, kobj, core));
  } else {
    frame->r0 = (uint32_t)shizuku::object_api::CALL_METHOD;
    frame->r1 = callee;
    frame->r2 = 0u;
    frame->r3 = 41u;
    assert(shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, core));
  }
  assert(thread.call_stack.depth == 1u && thread.call_stack.call_count == 1u);
  assert(thread.identity_object() == callee);
  assert(thread.native_route);
  assert(ctx.sp->r0 == 41u);
  drive_prepare_resume(thread, core, kobj, arena);
  assert(ctx.sp == frame && ctx.psplim == entry_psplim);
  assert(TestArch::context_unprivileged(ctx) == !kobj.m_privileged[callee]);

  // Simulate callee body returning arg + 1 via EXIT_METHOD (API 2) return stub.
  auto *ret_frame = reinterpret_cast<TestArch::exception_frame_t *>(
      reinterpret_cast<uintptr_t>(ctx.sp) - 128u);
  *ret_frame = {};
  ret_frame->r0 = (uint32_t)shizuku::object_api::EXIT_METHOD;
  ret_frame->r1 = 1u;
  ret_frame->r2 = ctx.sp->r0 + 1u;
  ret_frame->r3 = 0u;
  ret_frame->r12 = shizuku::RETURN_STUB_MARKER;
  ctx.sp = ret_frame;
  const auto st = shizuku::native::exit_in_place<
      mock_kernel<TestArch>, loop_test_kobj, false>(kernel, kobj, thread, ctx, core);
  assert(st == shizuku::native::status::DONE);
  assert(thread.call_stack.depth == 0u && thread.call_stack.call_count == 0u);
  assert(thread.identity_object() == caller);
  assert(thread.native_route);
  assert(ctx.sp == frame);
  assert(frame->r0 == (uint32_t)shizuku::object_error::OK);
  assert(frame->r1 == 42u);
  drive_prepare_resume(thread, core, kobj, arena);
  assert(TestArch::context_unprivileged(ctx) == !kobj.m_privileged[caller]);
}

} // namespace

int main() {
  // P->P, U->P, U->U with both API 4 (CALL_METHOD) and API 33 (CALL_METHOD_DESCRIPTOR) + API 2.
  verify_roundtrip(kObjParentP, kObjChildP, false, 0u);
  verify_roundtrip(kObjParentP, kObjChildP, true, 0u);
  verify_roundtrip(kObjParentU, kObjChildPFromU, false, 0u);
  verify_roundtrip(kObjParentU, kObjChildPFromU, true, 0u);
  verify_roundtrip(kObjParentU, kObjChildU, false, 1u);
  verify_roundtrip(kObjParentU, kObjChildU, true, 1u);

  const auto net = shizuku::svc_inline_cnt::compute_loop_net(956000u, 10240u, 1024u);
  assert(net.valid && net.net_cycles == 945760u &&
         net.per_call_int == 923u && net.per_call_frac == 6u &&
         net.net_writes == 0u && net.net_dsb == 0u);
  return 0;
}
