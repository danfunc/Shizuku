// Unit test for static native-vs-objectland route classification and entry
// branching (API 2/4/33 direct route, kernel_object exclusion, objectland raw
// SVC fallback to generic/dispatch, and cross-boundary unwind).
#include "boards/x86_64_qemu/selftest_setup.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/native_call.hpp"
#include "shizuku/object_api.hpp"

#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace shizuku {
KERNEL kernel_instance;
extern KERNEL_OBJECT kernel_object_instance;

namespace selftest {
struct dispatcher_test_access {
  static void set_object_raw(uint32_t id, object_kind kind, uint32_t creator,
                             uint32_t parent_obj, uintptr_t parent_entry,
                             uintptr_t entry0, bool native_route) {
    auto &obj = kernel_object_instance.m_objects[id];
    obj.created = true;
    obj.flags = 0;
    obj.native_call_flags = id == KERNEL_OBJECT::KERNEL_OBJECT_ID
                                ? KERNEL_OBJECT::ROW_FLAG_NATIVE_CALL_DENIED : 0;
    obj.kind = kind;
    obj.creator_object = creator;
    obj.kernel_role = false;
    obj.parent_handler_object = parent_obj;
    obj.parent_handler_entry = parent_entry;
    obj.native_route = native_route;
    obj.methods[0] = reinterpret_cast<KERNEL_OBJECT::method_t>(entry0);
    if (obj.generation == 0) obj.generation = 1;
    if (obj.instance_generation == 0) obj.instance_generation = 1;
  }

  static bool object_native_route(uint32_t id) {
    return kernel_object_instance.m_objects[id].native_route;
  }

  static bool native_call_denied(uint32_t id) {
    return (kernel_object_instance.m_objects[id].native_call_flags &
            KERNEL_OBJECT::ROW_FLAG_NATIVE_CALL_DENIED) != 0;
  }

  static object_error create(uint32_t id, uintptr_t entry, uintptr_t flags) {
    object_error error{};
    kernel_object_instance.create_object(id, entry, flags, error);
    return error;
  }

  static object_error grant(uint32_t target, uintptr_t base, uintptr_t limit) {
    object_error error{};
    kernel_object_instance.grant_region(target, base, limit, error);
    return error;
  }

  static object_error call_authority(uint32_t caller, uint32_t target) {
    call_request request{};
    return kernel_object_instance.method_call_request(target, 0, caller, request);
  }

  static object_error create_descriptor_error(uint32_t id) {
    object_error error{};
    kernel_object_instance.create_method_descriptor(id, 0, error);
    return error;
  }

  static bool descriptor_native_route(uint32_t owner, uint32_t index) {
    KERNEL_OBJECT::descriptor_snapshot desc;
    return kernel_object_instance.snapshot_descriptor(owner, index, desc) &&
           desc.view.native_route;
  }

  static void declare_descriptor(uint32_t owner, uint32_t index, uint32_t target,
                                 uintptr_t entry) {
    auto &desc = kernel_object_instance.m_descriptors[owner][index];
    assert(kernel_object_instance.publish_descriptor(
        desc, target, entry, kernel_object_instance.object_generation(owner)));
  }
};
}  // namespace selftest
}  // namespace shizuku

extern "C" void shizuku_rv32_return_stub() {}

namespace shizuku::boards {
void esp32_c6::panic(const char *msg) {
  std::fprintf(stderr, "BOARD::panic: %s\n", msg);
  std::abort();
}
void esp32_c6::diag_printf(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  std::vprintf(fmt, args);
  va_end(args);
}
uintptr_t esp32_c6::unprivileged_floor() { return UINTPTR_MAX; }
bool esp32_c6::try_time_us(uint64_t &out) {
  out = 1000;
  return true;
}
int esp32_c6::dma_claim() { std::abort(); }
void esp32_c6::dma_copy(int, const void *, void *, uint32_t) { std::abort(); }
bool esp32_c6::dma_busy(int) { std::abort(); }
void esp32_c6::dma_release(int) { std::abort(); }
uint64_t esp32_c6::time_us() { return 1000; }
uint32_t esp32_c6::cycles_per_us() { return 1; }
}  // namespace shizuku::boards

namespace shizuku::archs {
using host_rv32 = rv32<16, 4, shizuku::chips::esp32_c6::plic_vector_mode>;
template <>
host_rv32::syscall_result host_rv32::syscall(uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t) {
  std::abort();
}
template <>
host_rv32::syscall_result host_rv32::syscall(uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t) {
  std::abort();
}
}  // namespace shizuku::archs

namespace shizuku::chips::esp32_c6 {
void plic_vector_mode::debug_step(bool) {}
uint32_t plic_vector_mode::debug_reason_take() { return 0; }
uint32_t plic_vector_mode::fault_status() { return 0; }
void plic_vector_mode::fault_status_clear() {}
uintptr_t plic_vector_mode::fault_address() { return 0; }
void plic_vector_mode::timer_oneshot(unsigned int) {}
uint32_t plic_vector_mode::timer_remaining(bool &) { return 0; }
void plic_vector_mode::timer_cancel() {}
void plic_vector_mode::pend_context_switch() {}
template <>
bool plic_vector_mode::faulted_in_thread_mode<shizuku::ARCH::context_t>(
    const shizuku::ARCH::context_t &) {
  return true;
}
#if defined(SHIZUKU_C6_UMODE)
uintptr_t plic_vector_mode::kstack_top() { return 0x40812000u; }
void plic_vector_mode::switch_object_pmp(uint32_t) {}
bool plic_vector_mode::is_kstack_address(uintptr_t) { return false; }
uintptr_t plic_vector_mode::kstack_limit() { return 0; }
bool plic_vector_mode::thread_stack_bounds(uintptr_t &base, uintptr_t &limit) {
  base = 0;
  limit = 0;
  return false;
}
bool plic_vector_mode::user_stack_bounds(uint32_t, uintptr_t &base, uintptr_t &limit) {
  base = 0;
  limit = 0;
  return false;
}
template <class Context, class Frame>
void plic_vector_mode::enter_u_object(Context &, Frame &, uint32_t) {}
template void plic_vector_mode::enter_u_object<shizuku::ARCH::context_t, shizuku::ARCH::exception_frame_t>(
    shizuku::ARCH::context_t &, shizuku::ARCH::exception_frame_t &, uint32_t);
#endif
}  // namespace shizuku::chips::esp32_c6

using namespace shizuku;
using test_access = selftest::dispatcher_test_access;

static uint32_t count_dispatch_frames(const KERNEL::THREAD &t) {
  uint32_t n = 0;
  for (uint32_t i = 0; i < t.call_stack.depth; ++i) {
    if (kernel_instance.ledger_entry(0, i)->via == KERNEL::LEDGER_DISPATCH)
      ++n;
  }
  return n;
}

// The setup of the x86_64 D4/D5 selftests, in their order, against the real
// handler.cpp. ESP32-C6 and x86_64 share the create policy
// (RESTRICT_UNPRIVILEGED_CREATE); windows are arch code and are not covered.
template <class Become>
static void check_x86_setup(const x86_64_selftest::object_set &o, Become become) {
  namespace setup = x86_64_selftest;
  constexpr uint32_t ROOT = KERNEL_OBJECT::ROOT_OBJECT;
  constexpr uintptr_t ENTRY = 0x42070000u;
  for (uint32_t i = 0; i < setup::kSetupSteps; ++i) {
    const auto step = setup::setup_step(o, i);
    const uint32_t creator = step.creator == setup::kBySelftest ? ROOT : step.creator;
    if (creator != ROOT) {
      assert(test_access::call_authority(ROOT, creator) == object_error::OK);
    }
    become(creator);
    const auto error = test_access::create(step.id, ENTRY, step.flags);
    std::printf("setup step %u: creator %u object %u flags 0x%lx -> %u\n", i, creator,
                step.id, static_cast<unsigned long>(step.flags), static_cast<unsigned>(error));
    assert(error == object_error::OK);
  }
  // The calls the two stages make.
  assert(test_access::call_authority(ROOT, o.p) == object_error::OK);
  assert(test_access::call_authority(ROOT, o.a) == object_error::OK);
  assert(test_access::call_authority(o.p, o.c) == object_error::OK);
  assert(test_access::call_authority(o.c, o.p) == object_error::OK);
  assert(test_access::call_authority(o.a, o.b) == object_error::OK);
  assert(test_access::call_authority(o.b, o.a) == object_error::OK);
  // A grandchild cannot be called directly: D5 goes through P to reach C.
  assert(test_access::call_authority(ROOT, o.c) == object_error::NOT_PRIVILEGED);
  assert(test_access::call_authority(ROOT, o.b) == object_error::NOT_PRIVILEGED);
  // What an unprivileged object is refused.
  become(o.a);
  assert(test_access::create(o.b, ENTRY, OBJECT_UNPRIVILEGED | OBJECT_REPLACE) ==
         object_error::NOT_PRIVILEGED);
  assert(test_access::create(o.b, ENTRY, OBJECT_UNPRIVILEGED) == object_error::ALREADY_EXISTS);
  assert(test_access::create(o.b, ENTRY, OBJECT_PRIVILEGED) == object_error::NOT_PRIVILEGED);
  assert(test_access::grant(o.a, 0x40801000u, 0x40801FFFu) == object_error::NOT_PRIVILEGED);
  // D5 grants and revokes a page of A from the selftest object.
  become(ROOT);
  assert(test_access::grant(o.a, 0x40801000u, 0x40801FFFu) == object_error::OK);
  assert(test_access::grant(o.a, 0, 0) == object_error::OK);
}

int main(int argc, char **argv) {
  constexpr uint32_t ROOT_KOBJ_ID = KERNEL_OBJECT::KERNEL_OBJECT_ID;
  constexpr uint32_t ROOT_APP_ID = KERNEL_OBJECT::ROOT_OBJECT;
  constexpr uint32_t NATIVE_CHILD_ID = 10;
  constexpr uint32_t DEDICATED_HANDLER_ID = 11;
  constexpr uint32_t OBJECTLAND_CHILD_ID = 12;
  constexpr uint32_t HANDLERLESS_CHILD_ID = 13;

  constexpr uintptr_t ROOT_HANDLER_ENTRY = 0x42010000u;
  constexpr uintptr_t DEDICATED_HANDLER_ENTRY = 0x42020000u;
  constexpr uintptr_t NATIVE_CHILD_ENTRY = 0x42030000u;
  constexpr uintptr_t OBJECTLAND_CHILD_ENTRY = 0x42040000u;
  constexpr uintptr_t HANDLERLESS_CHILD_ENTRY = 0x42050000u;
  constexpr uintptr_t CALLER_PC = 0x42001000u;

  alignas(8) static uint8_t thread_storage[KERNEL::thread_record_bytes() * 4];
  alignas(8) static KERNEL::call_ledger_entry ledger0[32];
  alignas(8) static KERNEL::call_ledger_entry ledger1[32];
  alignas(16) static uint8_t stack0[8192];
  alignas(16) static uint8_t stack1[2048];

  kernel_instance.set_thread_storage(thread_storage, sizeof(thread_storage));
  kernel_instance.set_object_handler(ROOT_HANDLER_ENTRY, ROOT_KOBJ_ID);

  // Set up base objects in kernel_object_instance directly (no heap init required).
  test_access::set_object_raw(ROOT_KOBJ_ID, object_kind::HANDLER, KERNEL_OBJECT::NO_OBJECT,
                         ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY, ROOT_HANDLER_ENTRY, true);
  test_access::set_object_raw(ROOT_APP_ID, object_kind::PLAIN, KERNEL_OBJECT::NO_OBJECT,
                         ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY, 0x42000100u, true);
  test_access::set_object_raw(NATIVE_CHILD_ID, object_kind::PLAIN, ROOT_APP_ID,
                         ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY, NATIVE_CHILD_ENTRY, true);
  test_access::set_object_raw(DEDICATED_HANDLER_ID, object_kind::HANDLER, ROOT_APP_ID,
                         ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY, DEDICATED_HANDLER_ENTRY, true);
  test_access::set_object_raw(OBJECTLAND_CHILD_ID, object_kind::PLAIN, DEDICATED_HANDLER_ID,
                         DEDICATED_HANDLER_ID, DEDICATED_HANDLER_ENTRY, OBJECTLAND_CHILD_ENTRY, false);
  test_access::set_object_raw(HANDLERLESS_CHILD_ID, object_kind::PLAIN, DEDICATED_HANDLER_ID,
                         DEDICATED_HANDLER_ID, 0, HANDLERLESS_CHILD_ENTRY, true);

  test_access::declare_descriptor(ROOT_APP_ID, 0, NATIVE_CHILD_ID, NATIVE_CHILD_ENTRY);
  test_access::declare_descriptor(DEDICATED_HANDLER_ID, 0, OBJECTLAND_CHILD_ID, OBJECTLAND_CHILD_ENTRY);
  assert(test_access::descriptor_native_route(ROOT_APP_ID, 0));
  assert(!test_access::descriptor_native_route(DEDICATED_HANDLER_ID, 0));

  // Spawn a READY thread 1 for primitive::GRANT testing.
  KERNEL::spawn_request t1_req{};
  t1_req.entry_pc = 0x42060000u;
  t1_req.stack_base = reinterpret_cast<uintptr_t>(stack1);
  t1_req.stack_bytes = sizeof(stack1);
  t1_req.object_id = NATIVE_CHILD_ID;
  t1_req.object_generation = 1;
  t1_req.kind = (uint32_t)object_kind::PLAIN;
  t1_req.parent_handler_object = ROOT_KOBJ_ID;
  t1_req.parent_handler_entry = ROOT_HANDLER_ENTRY;
  t1_req.ledger = ledger1;
  t1_req.ledger_capacity = 32;
  const auto spawned = kernel_instance.spawn(t1_req);
  assert(spawned.error == kernel_error::OK && spawned.thread == 1);

  KERNEL::THREAD &thread =
      reinterpret_cast<KERNEL::thread_record *>(thread_storage)[0].thread;
  KERNEL::CONTEXT *ctx = kernel_instance.thread_context(0);
  auto *frame = reinterpret_cast<KERNEL::FRAME *>(
      stack0 + sizeof(stack0) - sizeof(KERNEL::FRAME) - 64);

  auto reset_thread0 = [&](uint32_t obj, object_kind kind, uint32_t handler_obj,
                           uintptr_t handler_entry) {
    kernel_instance.set_thread_ledger(0, ledger0, 32, obj, (uint32_t)kind,
                                      handler_obj, handler_entry, 1);
    ctx->sp = frame;
    ctx->privileged = true;
    ARCH::stack_limit_set(*ctx, reinterpret_cast<uintptr_t>(stack0));
    *frame = {};
    frame->mepc = CALLER_PC;
  };

  if (argc == 2 && std::strcmp(argv[1], "--x86-setup") == 0) {
    auto become = [&](uint32_t object) {
      reset_thread0(object, object_kind::PLAIN, ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
    };
    // Same order as the boot: D4 first, then D5 over the objects D4 left.
    check_x86_setup(x86_64_selftest::kD4Objects, become);
    check_x86_setup(x86_64_selftest::kD5Objects, become);
    std::printf("x86_64 setup authority: PASS\n");
    return 0;
  }

  if (argc == 2 && std::strcmp(argv[1], "--handler-switch") == 0) {
    reset_thread0(ROOT_APP_ID, object_kind::PLAIN, ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
    auto native_call = [&](uint32_t id) {
      frame->a1 = id;
      frame->a2 = 0;
      frame->a3 = 42;
      return native::try_call_method_in_place(kernel_instance, thread, *ctx,
                                              kernel_object_instance, no_core{});
    };
    assert(test_access::native_call_denied(ROOT_KOBJ_ID));
    assert(!test_access::native_call_denied(NATIVE_CHILD_ID));
    const auto version_before = kernel_object_instance.object_version(NATIVE_CHILD_ID);
    kernel_instance.set_object_handler(NATIVE_CHILD_ENTRY, NATIVE_CHILD_ID);
    assert(kernel_instance.svc_handler_object() == NATIVE_CHILD_ID);
    assert(!test_access::native_call_denied(ROOT_KOBJ_ID));
    assert(test_access::native_call_denied(NATIVE_CHILD_ID));
    assert(!native_call(NATIVE_CHILD_ID));
    assert(frame->a0 == (uintptr_t)object_error::BAD_OBJECT);
    assert(ctx->sp == frame && frame->mepc == CALLER_PC && thread.call_stack.depth == 0);
    assert(test_access::create_descriptor_error(NATIVE_CHILD_ID) == object_error::BAD_OBJECT);
    const auto handler_version = kernel_object_instance.object_version(NATIVE_CHILD_ID);
    assert(handler_version == version_before + 1);
    const auto replacement_entry = NATIVE_CHILD_ENTRY + 16u;
    kernel_instance.set_object_handler(replacement_entry, NATIVE_CHILD_ID);
    assert(kernel_instance.object_handler_entry() == replacement_entry);
    assert(test_access::native_call_denied(NATIVE_CHILD_ID));
    assert(kernel_object_instance.object_version(NATIVE_CHILD_ID) == handler_version);
    frame->a1 = 0;
    native::call_descriptor_in_place(kernel_instance, thread, *ctx, kernel_object_instance);
    assert(frame->a0 == (uintptr_t)object_error::STALE_DESCRIPTOR);
    assert(ctx->sp == frame && thread.call_stack.depth == 0);

    kernel_instance.set_object_handler(ROOT_HANDLER_ENTRY, ROOT_KOBJ_ID);
    assert(test_access::native_call_denied(ROOT_KOBJ_ID));
    assert(!test_access::native_call_denied(NATIVE_CHILD_ID));
    frame->a1 = 0;
    native::call_descriptor_in_place(kernel_instance, thread, *ctx, kernel_object_instance);
    assert(frame->a0 == (uintptr_t)object_error::STALE_DESCRIPTOR && thread.call_stack.depth == 0);
    assert(native_call(NATIVE_CHILD_ID));
    assert(thread.call_stack.depth == 1 && thread.identity_object() == NATIVE_CHILD_ID);
    return 0;
  }

  // 1. Native thread: API 4 (CALL_METHOD) and API 2 (EXIT_METHOD) enter direct
  //    route with zero kernel-object dispatch frames.
  reset_thread0(ROOT_APP_ID, object_kind::PLAIN, ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
  assert(thread.native_route);
  assert(kernel_instance.svc_native_route_of(thread));

  frame->a0 = (uintptr_t)object_api::CALL_METHOD;
  frame->a1 = NATIVE_CHILD_ID;
  frame->a2 = 0;
  frame->a3 = 0x111;
  kernel_instance.svc_entry<&KERNEL::svc_call_method>(ctx);
  assert(kernel_instance.current_depth() == 1);
  assert(count_dispatch_frames(thread) == 0);
  assert(kernel_instance.ledger_entry(0, 0)->via == KERNEL::LEDGER_CALL);
  assert(kernel_instance.ledger_entry(0, 0)->object == NATIVE_CHILD_ID);
  assert(ARCH::frame_pc(*ctx->sp) == NATIVE_CHILD_ENTRY);
  assert(ARCH::arg(*ctx->sp, 0) == 0x111);
  assert(thread.native_route);

  ctx->sp->a0 = (uintptr_t)object_api::EXIT_METHOD;
  ctx->sp->a1 = 0;
  ctx->sp->a2 = 0x222;
  ctx->sp->a3 = 0;
  ctx->sp->a4 = 0;
  kernel_instance.svc_entry<&KERNEL::svc_exit_method>(ctx);
  assert(kernel_instance.current_depth() == 0);
  assert(count_dispatch_frames(thread) == 0);
  assert(ctx->sp == frame);
  assert(frame->a0 == (uintptr_t)object_error::OK && frame->a1 == 0x222);
  assert(thread.native_route);

  // 2. Native thread: API 33 (CALL_METHOD_DESCRIPTOR) and API 2 (EXIT_METHOD)
  //    enter direct route with zero dispatch frames.
  frame->mepc = CALLER_PC;
  frame->a0 = (uintptr_t)object_api::CALL_METHOD_DESCRIPTOR;
  frame->a1 = 0;
  frame->a2 = 0x333;
  kernel_instance.svc_entry<&KERNEL::svc_call_descriptor>(ctx);
  assert(kernel_instance.current_depth() == 1);
  assert(count_dispatch_frames(thread) == 0);
  assert(kernel_instance.ledger_entry(0, 0)->via == KERNEL::LEDGER_DESCRIPTOR_CALL);
  assert(ARCH::frame_pc(*ctx->sp) == NATIVE_CHILD_ENTRY);
  assert(ARCH::arg(*ctx->sp, 0) == 0x333);
  assert(thread.native_route);

  ctx->sp->a0 = (uintptr_t)object_api::EXIT_METHOD;
  ctx->sp->a1 = 0;
  ctx->sp->a2 = 0x444;
  ctx->sp->a3 = 0;
  ctx->sp->a4 = 0;
  kernel_instance.svc_entry<&KERNEL::svc_exit_method>(ctx);
  assert(kernel_instance.current_depth() == 0);
  assert(ctx->sp == frame && frame->a0 == (uintptr_t)object_error::OK && frame->a1 == 0x444);

  // 3. Handler-less child (handler_entry == 0) is also statically native.
  reset_thread0(HANDLERLESS_CHILD_ID, object_kind::PLAIN, DEDICATED_HANDLER_ID, 0);
  assert(thread.native_route);
  assert(kernel_instance.svc_native_route_of(thread));

  // 4. Outermost EXIT_METHOD on a native thread falls back to root kobj dispatch.
  reset_thread0(ROOT_APP_ID, object_kind::PLAIN, ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
  frame->a0 = (uintptr_t)object_api::EXIT_METHOD;
  frame->a1 = 0;
  frame->a2 = 0x555;
  frame->a3 = 0;
  kernel_instance.svc_entry<&KERNEL::svc_exit_method>(ctx);
  assert(kernel_instance.current_depth() == 1);
  assert(count_dispatch_frames(thread) == 1);
  assert(ARCH::frame_pc(*ctx->sp) == ROOT_HANDLER_ENTRY);
  assert(kernel_instance.ledger_entry(0, 0)->kind == (uint8_t)object_kind::KERNEL_OBJECT);
  assert(!thread.native_route);

  // 5. Kernel object itself is excluded from native route; colliding API 2/4
  //    numbers execute primitive::RETURN and primitive::GRANT.
  reset_thread0(ROOT_KOBJ_ID, object_kind::KERNEL_OBJECT, ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
  assert(!thread.native_route);
  assert(!kernel_instance.svc_native_route_of(thread));
  frame->a0 = (uintptr_t)primitive::RETURN;
  frame->a1 = 1;
  frame->a4 = 0;
  kernel_instance.svc_entry<&KERNEL::svc_exit_method>(ctx);
  assert(frame->a0 == (uintptr_t)kernel_error::DEPTH_MISMATCH);
  assert(kernel_instance.current_depth() == 0);

  frame->a0 = (uintptr_t)primitive::GRANT;
  frame->a1 = 1;
  frame->a2 = 5000;
  kernel_instance.svc_entry<&KERNEL::svc_call_method>(ctx);
  assert(frame->a0 == (uintptr_t)kernel_error::OK);
  assert(kernel_instance.current_thread_id() == 1 && kernel_instance.grant_active());
  auto *ctx1 = kernel_instance.thread_context(1);
  ctx1->sp->a0 = (uintptr_t)object_api::YIELD;
  kernel_instance.svc_entry<&KERNEL::svc_yield>(ctx1);
  assert(kernel_instance.current_thread_id() == 0 && !kernel_instance.grant_active());

  // 6. Objectland child under dedicated handler stays on generic/dispatch route
  //    for raw SVCs including colliding API numbers 2, 4, 33, 5.
  for (uintptr_t raw_api : {(uintptr_t)object_api::EXIT_METHOD,
                            (uintptr_t)object_api::CALL_METHOD,
                            (uintptr_t)object_api::CALL_METHOD_DESCRIPTOR,
                            (uintptr_t)object_api::GET_CURRENT_OBJECT,
                            (uintptr_t)0x55}) {
    reset_thread0(OBJECTLAND_CHILD_ID, object_kind::PLAIN,
                  DEDICATED_HANDLER_ID, DEDICATED_HANDLER_ENTRY);
    assert(!thread.native_route);
    assert(!kernel_instance.svc_native_route_of(thread));
    frame->a0 = raw_api;
    frame->a1 = NATIVE_CHILD_ID;
    frame->a2 = 0;
    frame->a3 = 0x777;
    if (raw_api == (uintptr_t)object_api::EXIT_METHOD)
      kernel_instance.svc_entry<&KERNEL::svc_exit_method>(ctx);
    else if (raw_api == (uintptr_t)object_api::CALL_METHOD)
      kernel_instance.svc_entry<&KERNEL::svc_call_method>(ctx);
    else if (raw_api == (uintptr_t)object_api::CALL_METHOD_DESCRIPTOR)
      kernel_instance.svc_entry<&KERNEL::svc_call_descriptor>(ctx);
    else if (raw_api == (uintptr_t)object_api::GET_CURRENT_OBJECT)
      kernel_instance.svc_entry<&KERNEL::svc_get_current>(ctx);
    else
      kernel_instance.svc_dispatch(ctx);

    assert(kernel_instance.current_depth() == 1);
    assert(count_dispatch_frames(thread) == 1);
    assert(kernel_instance.ledger_entry(0, 0)->kind == (uint8_t)object_kind::HANDLER);
    assert(kernel_instance.ledger_entry(0, 0)->object == DEDICATED_HANDLER_ID);
    assert(ARCH::frame_pc(*ctx->sp) == DEDICATED_HANDLER_ENTRY);
    assert(ARCH::arg(*ctx->sp, 0) == raw_api);
    assert(ARCH::arg(*ctx->sp, 1) == NATIVE_CHILD_ID);
    assert(ARCH::arg(*ctx->sp, 3) == 0x777);
    assert(thread.native_route);  // Dedicated handler runs on native route.
  }

  // 7. Cross-boundary call (native handler -> objectland child -> raw SVC ->
  //    dedicated handler) flips native_route properly and restores on unwind.
  reset_thread0(DEDICATED_HANDLER_ID, object_kind::HANDLER,
                ROOT_KOBJ_ID, ROOT_HANDLER_ENTRY);
  assert(thread.native_route);
  frame->a0 = (uintptr_t)object_api::CALL_METHOD_DESCRIPTOR;
  frame->a1 = 0;
  frame->a2 = 0x888;
  kernel_instance.svc_entry<&KERNEL::svc_call_descriptor>(ctx);
  assert(kernel_instance.current_depth() == 1);
  assert(!thread.native_route);  // Inside objectland child.

  auto *child_frame = reinterpret_cast<KERNEL::FRAME *>(
      reinterpret_cast<uint8_t *>(frame) - 400);
  *child_frame = {};
  ctx->sp = child_frame;
  child_frame->mepc = OBJECTLAND_CHILD_ENTRY + 4;
  child_frame->a0 = (uintptr_t)object_api::CALL_METHOD;
  child_frame->a1 = 0x123;
  kernel_instance.svc_entry<&KERNEL::svc_call_method>(ctx);
  assert(kernel_instance.current_depth() == 2);
  assert(ARCH::frame_pc(*ctx->sp) == DEDICATED_HANDLER_ENTRY);
  assert(thread.native_route);  // Back in dedicated handler.

  ctx->sp->a0 = (uintptr_t)object_api::FORWARD_CHILD_EXIT;
  ctx->sp->a1 = 0;
  ctx->sp->a2 = 0x999;
  ctx->sp->a3 = 0;
  kernel_instance.svc_entry<&KERNEL::svc_forward_child_exit>(ctx);
  assert(kernel_instance.current_depth() == 0);
  assert(ctx->sp == frame);
  assert(frame->a0 == (uintptr_t)object_error::OK && frame->a1 == 0x999);
  assert(thread.native_route);

  std::printf("native_route_test: PASS\n");
  return 0;
}
