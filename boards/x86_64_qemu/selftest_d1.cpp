/* Stage D1 checks (still Ring 0). Every line is "[D1] PASS/FAIL <name>";
 * tests/x86_64/boot_test.sh pins the number of PASS lines. */
#include <cstdint>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/trap_policy.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

extern "C" void (*shizuku_x86_64_dispatch_probe)();

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
namespace cpu = shizuku::arch::x86_64::cpu;
namespace gdt = shizuku::arch::x86_64::gdt;
namespace idt = shizuku::arch::x86_64::idt;
namespace policy = shizuku::arch::x86_64::policy;

/* IOPL=3, DF, NT, AC (TF would single step, so it is left to the host test). */
constexpr uint64_t kDirtyRflags = UINT64_C(0x47400);
constexpr uint64_t kForbiddenRflags = UINT64_C(0x47500);
constexpr uintptr_t kCalleeMagic = 0x5D1;
constexpr uintptr_t kMethodMain = 0;

bool g_ok = true;

auto call(shizuku::object_api number, uintptr_t a1 = 0, uintptr_t a2 = 0,
          uintptr_t a3 = 0) {
  return ARCH::syscall(static_cast<uintptr_t>(number), a1, a2, a3);
}

void report(const char* name, bool ok, uint64_t got, uint64_t want) {
  if (ok) {
    BOARD::diag_printf("[D1] PASS %s\n", name);
  } else {
    BOARD::diag_printf("[D1] FAIL %s got=0x%lx want=0x%lx\n", name,
                       static_cast<unsigned long>(got),
                       static_cast<unsigned long>(want));
    g_ok = false;
  }
}

volatile uint64_t g_callee_entry_rflags = ~UINT64_C(0);
volatile uint32_t g_callee_runs = 0;

/* Records the flags it was entered with, then returns with them dirtied. */
uintptr_t flags_callee(uintptr_t, uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  uint64_t entry = 0;
  asm volatile("pushfq\n\tpopq %0" : "=r"(entry) : : "memory");
  g_callee_entry_rflags = entry;
  g_callee_runs = g_callee_runs + 1;
  asm volatile("pushfq\n\torq %0, (%%rsp)\n\tpopfq"
               :
               : "e"(static_cast<int32_t>(kDirtyRflags))
               : "memory", "cc");
  return kCalleeMagic;
}

/* CALL_METHOD with dirty caller flags; returns the flags seen right after. */
uint64_t call_with_dirty_flags(uintptr_t object, uintptr_t* error,
                               uintptr_t* value) {
  register uintptr_t r_rdi asm("rdi") =
      static_cast<uintptr_t>(shizuku::object_api::CALL_METHOD);
  register uintptr_t r_rsi asm("rsi") = object;
  register uintptr_t r_rdx asm("rdx") = kMethodMain;
  register uintptr_t r_r10 asm("r10") = 0;
  register uintptr_t r_r8 asm("r8") = 0;
  uintptr_t rax = 0;
  uint64_t after = 0;
  asm volatile(
      "movq %%rsp, %%rcx\n"
      "subq $96, %%rsp\n"
      "andq $-16, %%rsp\n"
      "movq %%rbp, 64(%%rsp)\n"
      "movq %%rcx, 72(%%rsp)\n"
      "pushfq\n\torq %[dirty], (%%rsp)\n\tpopfq\n"
      "int $0x80\n"
      "pushfq\n\tpopq %%rcx\n"
      "movq %%rcx, 80(%%rsp)\n"
      "pushq $0x202\n\tpopfq\n"
      "movq 80(%%rsp), %%rcx\n"
      "movq 64(%%rsp), %%rbp\n"
      "movq 72(%%rsp), %%rsp\n"
      : "=a"(rax), "=&c"(after), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx),
        "+r"(r_r10), "+r"(r_r8)
      : [dirty] "e"(static_cast<int32_t>(kDirtyRflags))
      : "rbx", "r9", "r11", "r12", "r13", "r14", "r15", "cc", "memory");
  *error = rax;
  *value = r_rdx;
  return after;
}

uintptr_t g_saved_rsp;
uintptr_t g_saved_rbp;

/* CALL_METHOD issued with an arbitrary rsp. Nothing here touches that stack. */
uintptr_t call_on_rsp(uintptr_t object, uintptr_t fake_rsp) {
  register uintptr_t r_rdi asm("rdi") =
      static_cast<uintptr_t>(shizuku::object_api::CALL_METHOD);
  register uintptr_t r_rsi asm("rsi") = object;
  register uintptr_t r_rdx asm("rdx") = kMethodMain;
  register uintptr_t r_r10 asm("r10") = 0;
  register uintptr_t r_r8 asm("r8") = 0;
  register uintptr_t r_r9 asm("r9") = fake_rsp;
  uintptr_t rax = 0;
  asm volatile(
      "movq %%rsp, %[rsp_save]\n"
      "movq %%rbp, %[rbp_save]\n"
      "movq %%r9, %%rsp\n"
      "int $0x80\n"
      "movq %[rsp_save], %%rsp\n"
      "movq %[rbp_save], %%rbp\n"
      : "=a"(rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10),
        "+r"(r_r8), "+r"(r_r9), [rsp_save] "+m"(g_saved_rsp),
        [rbp_save] "+m"(g_saved_rbp)
      :
      : "rbx", "rcx", "r11", "r12", "r13", "r14", "r15", "cc", "memory");
  return rax;
}

/* A second "stack" the bounds of thread 0 are pointed at or away from. */
constexpr uintptr_t kFakeBytes = 16384;
alignas(16) uint8_t g_fake_stack[kFakeBytes];

/* Refused with NO_STACK, callee not run, ledger depth unchanged, and nothing
 * written at the record slot when the slot is inside our buffer. */
void expect_refused(const char* name, uintptr_t object, uintptr_t rsp) {
  auto& kernel = shizuku::kernel_instance;
  const uintptr_t base = reinterpret_cast<uintptr_t>(g_fake_stack);
  const bool inside = rsp >= base && rsp <= base + kFakeBytes - 64;
  for (uintptr_t i = 0; i < kFakeBytes; ++i) g_fake_stack[i] = 0xA5;
  const uint32_t runs = g_callee_runs;
  const uint32_t depth = kernel.current_depth();
  const uint32_t calls = kernel.current_call_count();
  const uintptr_t error = call_on_rsp(object, rsp);
  bool untouched = true;
  if (inside) {
    const auto* slot = reinterpret_cast<const uint8_t*>(rsp);
    for (unsigned i = 0; i < 64; ++i) untouched = untouched && slot[i] == 0xA5;
  }
  const bool ok =
      error == static_cast<uintptr_t>(shizuku::object_error::NO_STACK) &&
      g_callee_runs == runs && untouched && kernel.current_depth() == depth &&
      kernel.current_call_count() == calls;
  report(name, ok, error,
         static_cast<uint64_t>(shizuku::object_error::NO_STACK));
}

void check_stack_bounds(uintptr_t object) {
  auto* context = shizuku::kernel_instance.current_context();
  const uintptr_t limit = context->stack_limit;
  const uintptr_t ceiling = context->stack_ceiling;
  uintptr_t rsp = 0;
  asm volatile("mov %%rsp, %0" : "=r"(rsp));
  report("thread0 stack ceiling brackets rsp",
         limit != 0 && rsp > limit && rsp < ceiling, ceiling, rsp);

  const uintptr_t base = reinterpret_cast<uintptr_t>(g_fake_stack);
  const uintptr_t top = base + kFakeBytes;

  context->stack_limit = base;
  context->stack_ceiling = base + 8192;
  expect_refused("call above the ceiling is refused", object, top - 256);
  context->stack_ceiling = base + 12288;
  expect_refused("call record straddling the ceiling is refused", object,
                 base + 12288 - 48);
  context->stack_limit = base + 8192;
  context->stack_ceiling = top;
  expect_refused("call below the limit is refused", object, base + 8192 - 256);
  context->stack_limit = limit;
  context->stack_ceiling = ceiling;

  /* The thread's real bounds against values that would wrap the arithmetic. */
  expect_refused("call with rsp=0 is refused", object, 0);
  expect_refused("call with rsp near 0 is refused", object, 0x20);
  expect_refused("call with rsp near max is refused", object,
                 ~static_cast<uintptr_t>(0x3F));
  expect_refused("call with non-canonical rsp is refused", object,
                 static_cast<uintptr_t>(UINT64_C(0x0000800000001000)));

  const auto after = call(shizuku::object_api::CALL_METHOD, object,
                                  kMethodMain, 0);
  report("a normal call still works after the refusals",
         after.error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
             after.value == kCalleeMagic,
         after.value, kCalleeMagic);
}

void check_rflags(uintptr_t object) {
  g_callee_entry_rflags = ~UINT64_C(0);
  uintptr_t error = 1;
  uintptr_t value = 0;
  const uint64_t after = call_with_dirty_flags(object, &error, &value);
  const bool called =
      error == static_cast<uintptr_t>(shizuku::object_error::OK) &&
      value == kCalleeMagic;
  const uint64_t entry = g_callee_entry_rflags;
  report("callee is entered with normalized rflags",
         called && (entry & kForbiddenRflags) == 0 && (entry & 0x200) != 0,
         entry, 0x202);
  report("caller resumes with normalized rflags",
         called && (after & kForbiddenRflags) == 0 && (after & 0x200) != 0,
         after, 0x202);
}

struct ProbeResult {
  bool ran;
  bool before;
  bool switched;
  bool after_timer;
};
volatile ProbeResult g_probe;

/* Runs inside the syscall trap: makes the frame look like a U callee, then
 * takes the timer vector on top of the syscall. */
void current_priv_probe() {
  shizuku_x86_64_dispatch_probe = nullptr;
  auto* context = shizuku::kernel_instance.current_context();
  g_probe.before = ARCH::current_priv();
  ARCH::set_priv(*context, false);
  g_probe.switched = ARCH::current_priv();
  asm volatile("int $0x20" ::: "memory");
  g_probe.after_timer = ARCH::current_priv();
  ARCH::set_priv(*context, true);
  g_probe.ran = true;
}

void check_current_priv() {
  g_probe.ran = false;
  shizuku_x86_64_dispatch_probe = current_priv_probe;
  const auto result =
      call(shizuku::object_api::GET_CURRENT_OBJECT);
  report("syscall returns after a nested timer trap",
         g_probe.ran &&
             result.error ==
                 static_cast<uintptr_t>(shizuku::object_error::OK) &&
             result.value == shizuku::KERNEL_OBJECT::ROOT_OBJECT,
         result.value, shizuku::KERNEL_OBJECT::ROOT_OBJECT);
  report("current_priv keeps the entry CPL after set_priv in the trap",
         g_probe.before && g_probe.switched, g_probe.switched, 1);
  report("current_priv keeps the entry CPL across a nested timer",
         g_probe.after_timer, g_probe.after_timer, 1);
  report("current_priv is true again outside the trap", ARCH::current_priv(), 0,
         1);
}

void check_cpu_controls() {
  const gdt::StackRange stack = gdt::exception_stack_range();
  report("RSP0 is the dedicated exception stack",
         gdt::rsp0() == stack.top && stack.top - stack.bottom >= 16384,
         gdt::rsp0(), stack.top);
  const uint64_t cr0 = cpu::read_cr0();
  report("CR0 has MP, EM and TS",
         (cr0 & (policy::kCr0Mp | policy::kCr0Em | policy::kCr0Ts)) ==
             (policy::kCr0Mp | policy::kCr0Em | policy::kCr0Ts),
         cr0, policy::kCr0Mp | policy::kCr0Em | policy::kCr0Ts);
  const uint64_t cr4 = cpu::read_cr4();
  report("CR4.PCE is clear", (cr4 & policy::kCr4Pce) == 0, cr4, 0);
  report("CR4.UMIP follows CPUID",
         ((cr4 & policy::kCr4Umip) != 0) == cpu::umip_supported(), cr4,
         cpu::umip_supported() ? policy::kCr4Umip : 0);
  report("control_register is 0 at CPL0", ARCH::control_register() == 0,
         ARCH::control_register(), 0);

  /* An SSE instruction must not run: CR0.EM gives #UD (6), CR0.TS gives #NM (7).
   * With both set, QEMU TCG raises #NM; real CPUs and emulators may rank them differently. */
  auto* slot = idt::expectation_slot();
  idt::ExceptionRecord record{};
  idt::arm_expected_exception_either(6, 7, 0, 0, &record);
  asm volatile(
      "leaq 1f(%%rip), %%rax\n\t"
      "movq %%rax, %[recovery]\n\t"
      "xorps %%xmm0, %%xmm0\n"
      "1:"
      : [recovery] "=m"(slot->recovery_rip)
      :
      : "rax", "memory");
  idt::disarm_expected_exception();
  report("SSE instruction raises #UD or #NM",
         record.caught == 1 && (record.vector == 6 || record.vector == 7),
         record.vector, 7);
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d1_selftests() {
  g_ok = true;
  check_cpu_controls();
  check_current_priv();

  const uintptr_t object = shizuku::object_id::worker;
  const auto created = call(
      shizuku::object_api::CREATE_OBJECT, object,
      shizuku::method_entry<ARCH, &flags_callee>(), shizuku::OBJECT_REPLACE);
  report("create the D1 callee",
         created.error == static_cast<uintptr_t>(shizuku::object_error::OK),
         created.error, 0);
  if (created.error == static_cast<uintptr_t>(shizuku::object_error::OK)) {
    check_rflags(object);
    check_stack_bounds(object);
  }
  return g_ok;
}
