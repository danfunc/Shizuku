/* Stage D4: an unprivileged callee cannot reach the records and frames of the
 * callers below it on the same stack. */
#include <cstdint>

#include "boards/x86_64_qemu/selftest_setup.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
using shizuku::object_api;
using shizuku::object_error;

/* P is privileged and calls its child C; A is unprivileged and calls its child B;
 * a child calls its parent, so A -> B -> A -> B nests. */
namespace setup = shizuku::x86_64_selftest;
constexpr setup::object_set kObjects = setup::kD4Objects;
constexpr uintptr_t kP = kObjects.p;
constexpr uintptr_t kA = kObjects.a;
constexpr uintptr_t kB = kObjects.b;
constexpr uintptr_t kC = kObjects.c;
static_assert(kB < ARCH::kMaxObjectWindows);

constexpr uint32_t kUserRead = (14u << 16) | 0x05u;
constexpr uint32_t kUserWrite = (14u << 16) | 0x07u;

constexpr uintptr_t kNoop = 0x1000000;
constexpr uintptr_t kMakeChild = 0x2000000;

enum op : uintptr_t { kRead, kWrite, kRewrite, kForgeStack };

struct alignas(4096) Box {
  volatile uintptr_t ready, go, op, target, parent, peeked, entered, returned, refused;
  volatile uintptr_t local[8];
};
Box g_box{};
bool g_ok = true;

uintptr_t addr(const volatile void* p) { return reinterpret_cast<uintptr_t>(p); }

/* int 0x80 CALL of `parent` with rsp moved to `stack`. */
uintptr_t call_on_stack(uintptr_t stack, uintptr_t parent) {
  register uintptr_t r_rdi asm("rdi") = static_cast<uintptr_t>(object_api::CALL_METHOD);
  register uintptr_t r_rsi asm("rsi") = parent;
  register uintptr_t r_rdx asm("rdx") = 0;
  register uintptr_t r_r10 asm("r10") = kNoop;
  register uintptr_t r_rax asm("rax");
  register uintptr_t r_r12 asm("r12") = stack;
  asm volatile(
      "movq %%rsp, %%rbx\n"
      "movq %%r12, %%rsp\n"
      "int $0x80\n"
      "movq %%rbx, %%rsp\n"
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10), "+r"(r_r12)
      :
      : "rbx", "rcx", "r8", "r9", "r11", "cc", "memory");
  return r_rax;
}

uintptr_t level_entry(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  if (arg == kNoop) return 0;
  if ((arg & kMakeChild) != 0) {
    const auto step = setup::setup_step(kObjects, arg & 0xFF);
    return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), step.id,
                         shizuku::method_entry<ARCH, &level_entry>(), step.flags)
        .error;
  }
  const uintptr_t self =
      ARCH::syscall(static_cast<uintptr_t>(object_api::GET_CURRENT_OBJECT)).value;
  const uintptr_t next = self == kA ? kB : self == kB ? kA : self == kP ? kC : kP;
  volatile uintptr_t local = 0x1000 + arg;
  if (arg < 8) g_box.local[arg] = addr(&local);
  g_box.entered = g_box.entered + 1;
  if (arg != 0) {
    const auto got =
        ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), next, 0, arg - 1);
    if (got.error != 0) g_box.refused = got.error;
  } else {
    g_box.ready = 1;
    while (g_box.go == 0) {
    }
    auto* target = reinterpret_cast<volatile uint32_t*>(g_box.target);
    switch (g_box.op) {
      case kRead:
        g_box.peeked = *target;
        break;
      case kWrite:
        *target = 0xBAD;
        break;
      case kRewrite: {
        const uint32_t value = *target;
        *target = value;
        break;
      }
      case kForgeStack:
        g_box.peeked = call_on_stack(g_box.target, g_box.parent);
        break;
      default:
        break;
    }
  }
  /* This level still reads and writes its own frame after the callee returned. */
  if (local == 0x1000 + arg) {
    local = local + 1;
    if (local == 0x1001 + arg) g_box.returned = g_box.returned + 1;
  }
  return 0;
}

void report(const char* name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    BOARD::diag_printf("[D4] PASS %s\n", name);
  } else {
    g_ok = false;
    BOARD::diag_printf("[D4] FAIL %s got=0x%lx want=0x%lx\n", name, got, want);
  }
}

uintptr_t run_for_us(uintptr_t thread, uint32_t us) {
  return ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR), thread,
                       us * BOARD::cycles_per_us())
      .value;
}

/* A stopped thread's slot and stack come back on the next scheduling pass. */
void reap() { ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD)); }

/* Spawns `object` and runs it until level 0 spins; 0 on failure. */
uintptr_t start(uintptr_t object, uintptr_t depth, uintptr_t parent) {
  g_box.ready = 0;
  g_box.go = 0;
  g_box.peeked = 0;
  g_box.entered = 0;
  g_box.returned = 0;
  g_box.refused = 0;
  g_box.parent = parent;
  const auto spawned =
      ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), object, 0, depth);
  if (spawned.error != 0) return 0;
  for (uint32_t i = 0; i < 10 && g_box.ready == 0; ++i) run_for_us(spawned.value, 2000);
  return g_box.ready != 0 ? spawned.value : 0;
}

/* Where the kernel put the record that returns from level `from_top`. */
uintptr_t record_of(uintptr_t thread, uint32_t from_top) {
  return addr(shizuku::kernel_instance.ledger_entry(thread, from_top));
}

/* Releases level 0; true when the thread ran to its end. */
bool release(uintptr_t thread, uintptr_t operation, uintptr_t target) {
  g_box.op = operation;
  g_box.target = target;
  g_box.go = 1;
  const uint32_t before = shizuku::kernel_instance.faults().count;
  for (uint32_t i = 0; i < 10; ++i) {
    const uintptr_t done = run_for_us(thread, 2000);
    if (shizuku::kernel_instance.faults().count != before) {
      reap();
      return false;
    }
    if (done == 1) {
      reap();
      return true;
    }
  }
  return false;
}

void expect_fault(const char* name, uintptr_t thread, uintptr_t operation,
                  uintptr_t target) {
  const uint32_t before = shizuku::kernel_instance.faults().count;
  if (thread == 0 || target == 0) {
    report(name, false, thread, 1);
    return;
  }
  release(thread, operation, target);
  const auto& record = shizuku::kernel_instance.faults();
  const uint32_t status = operation == kWrite ? kUserWrite : kUserRead;
  const bool stopped = record.count == before + 1 && record.thread == thread;
  const bool address_ok = record.address == target;
  report(name, stopped && address_ok && record.status == status,
         address_ok ? record.status : record.address, address_ok ? status : target);
}

void check_one_call(uintptr_t caller, const char* const (&names)[5]) {
  uintptr_t t = start(caller, 1, caller);
  expect_fault(names[0], t, kRead, t != 0 ? record_of(t, 0) : 0);
  t = start(caller, 1, caller);
  expect_fault(names[1], t, kWrite, t != 0 ? record_of(t, 0) : 0);
  t = start(caller, 1, caller);
  expect_fault(names[2], t, kRead, g_box.local[1]);
  t = start(caller, 1, caller);
  const uintptr_t top = t != 0 ? record_of(t, 0) & ~uintptr_t{4095} : 0;
  const bool finished = t != 0 && release(t, kRewrite, top - 4);
  report(names[3], finished && g_box.returned == 2, g_box.returned, 2);
  /* rsp pointed at the caller's record: the kernel must not write there. */
  t = start(caller, 1, caller);
  const bool forged = t != 0 && release(t, kForgeStack, record_of(t, 0));
  report(names[4],
         forged && g_box.peeked == static_cast<uintptr_t>(object_error::NO_STACK) &&
             g_box.returned == 2,
         g_box.peeked, static_cast<unsigned long>(object_error::NO_STACK));
}

void check_nested() {
  uintptr_t t = 0;
  t = start(kA, 3, kA);
  expect_fault("depth 3: the innermost caller's record", t, kRead, t ? record_of(t, 0) : 0);
  t = start(kA, 3, kA);
  expect_fault("depth 3: the middle record", t, kRead, t ? record_of(t, 1) : 0);
  t = start(kA, 3, kA);
  expect_fault("depth 3: the outermost record", t, kRead, t ? record_of(t, 2) : 0);
  t = start(kA, 3, kA);
  expect_fault("depth 3: the outermost record cannot be written", t, kWrite,
               t ? record_of(t, 2) : 0);
  t = start(kA, 3, kA);
  expect_fault("depth 3: level 1 frame", t, kRead, g_box.local[1]);
  t = start(kA, 3, kA);
  expect_fault("depth 3: level 2 frame", t, kRead, g_box.local[2]);
  t = start(kA, 3, kA);
  expect_fault("depth 3: level 3 frame", t, kRead, g_box.local[3]);
  t = start(kA, 3, kA);
  /* The timer takes the CPU from the innermost level a few times. */
  bool preempted = t != 0;
  for (uint32_t i = 0; preempted && i < 3; ++i) preempted = run_for_us(t, 500) == 0;
  const bool finished = preempted && release(t, kRead, addr(&g_box.ready));
  report("after preemption inside the nest every level returns",
         finished && g_box.returned == 4, g_box.returned, 4);
}

void check_exhaustion() {
  g_box.ready = 0;
  g_box.entered = 0;
  g_box.returned = 0;
  g_box.refused = 0;
  g_box.go = 1;
  g_box.op = kRead;
  g_box.target = addr(&g_box.ready);
  const uint32_t before = shizuku::kernel_instance.faults().count;
  const auto spawned =
      ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), kA, 0, 100);
  bool finished = false;
  for (uint32_t i = 0; spawned.error == 0 && i < 20 && !finished; ++i)
    finished = run_for_us(spawned.value, 5000) == 1;
  reap();
  report("a nest that runs out of stack is refused and unwinds",
         finished && shizuku::kernel_instance.faults().count == before &&
             g_box.refused == static_cast<uintptr_t>(object_error::NO_STACK) &&
             g_box.entered > 4 && g_box.entered < 17 && g_box.returned == g_box.entered,
         g_box.entered, g_box.returned);
}


/* Every setup step is tried; each failure names the step and both errors. */
bool set_up() {
  bool ok = true;
  for (uint32_t i = 0; i < setup::kSetupSteps; ++i) {
    const auto step = setup::setup_step(kObjects, i);
    uintptr_t call_error = 0, create_error = 0;
    if (step.creator == setup::kBySelftest) {
      create_error = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), step.id,
                                   shizuku::method_entry<ARCH, &level_entry>(), step.flags)
                         .error;
    } else {
      const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                     step.creator, 0, kMakeChild | i);
      call_error = got.error;
      create_error = got.value;
    }
    if (call_error != 0 || create_error != 0) {
      ok = false;
      BOARD::diag_printf("[D4] FAIL setup step %lu object %lu: call=0x%lx create=0x%lx\n",
                         static_cast<unsigned long>(i), static_cast<unsigned long>(step.id),
                         static_cast<unsigned long>(call_error),
                         static_cast<unsigned long>(create_error));
    }
  }
  for (const uintptr_t id : {kA, kB, kC}) {
    if (!shizuku::register_data_bounds<ARCH>(id, addr(&g_box), addr(&g_box) + sizeof(g_box))) {
      ok = false;
      BOARD::diag_printf("[D4] FAIL setup window of object %lu\n",
                         static_cast<unsigned long>(id));
    }
  }
  return ok;
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d4_selftests() {
  if (!set_up()) {
    g_ok = false;
    return false;
  }
  check_one_call(kP, {"a U callee cannot read a privileged caller's record",
                      "a U callee cannot write a privileged caller's record",
                      "a U callee cannot read a privileged caller's frame",
                      "a U callee uses the last bytes below a privileged caller",
                      "a forged rsp under a privileged caller is refused"});
  check_one_call(kA, {"a U callee cannot read a U caller's record",
                      "a U callee cannot write a U caller's record",
                      "a U callee cannot read a U caller's frame",
                      "a U callee uses the last bytes below a U caller",
                      "a forged rsp under a U caller is refused"});
  check_nested();
  check_exhaustion();
  return g_ok;
}
