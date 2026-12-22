#include "shizuku/kernel.hpp"

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/lapic.hpp"
#include "arch/x86_64/paging.hpp"
#include "arch/x86_64/trap_frame.hpp"
#include "arch/x86_64/trap_policy.hpp"

extern "C" {
void shizuku_x86_64_syscall_entry();
void shizuku_x86_64_timer_entry();
[[noreturn]] void shizuku_x86_64_first_return(void* frame);
#if SHIZUKU_X86_64_SELFTEST
/* Selftest hook, run inside the syscall trap after svc_dispatch. */
void (*shizuku_x86_64_dispatch_probe)() = nullptr;
#endif
}

namespace {

using TrapFrame = shizuku::arch::x86_64::TrapFrame;

/* Privilege of the code that entered the trap. Kept apart from context_t::frame,
 * whose CS is rewritten to the callee's by set_priv during the dispatch. */
shizuku::arch::x86_64::policy::TrapPrivilege g_trap_privilege;
bool g_pend_switch = false;
bool g_timer_deferred = false;
uint32_t g_fault_status = 0;
uintptr_t g_fault_address = 0;
/* Pseudo vector of a frame that iretq must not be given. */
constexpr uint32_t kBadExitVector = 0xFF;

/* Common exit of the outermost trap. */
TrapFrame* finish_trap() {
  if (g_timer_deferred) {
    g_timer_deferred = false;
    shizuku::kernel_instance.timer_expired();
  }
  shizuku::arch::x86_64::TrapFrame* frame = nullptr;
  for (;;) {
    if (g_pend_switch) {
      g_pend_switch = false;
      shizuku::kernel_instance.pendsv_dispatch(
          shizuku::kernel_instance.current_context());
    }
    auto* next_ctx = shizuku::kernel_instance.current_context();
    if (next_ctx->sp == nullptr) {
      next_ctx->sp = &next_ctx->frame;
    }
    frame = next_ctx->sp;
    if (shizuku::arch::x86_64::policy::exit_frame_ok(frame->cs, frame->rip,
                                                     frame->rsp)) {
      break;
    }
    /* Stops the thread (or panics for a CPL0 frame) and picks another. */
    g_fault_status = kBadExitVector << 16;
    g_fault_address = static_cast<uintptr_t>(
        frame->rip >= shizuku::arch::x86_64::policy::kIdentityLimit ? frame->rip
                                                                   : frame->rsp);
    shizuku::kernel_instance.fault_dispatch(next_ctx);
  }
  shizuku::arch::x86_64::policy::scrub_user_entry(*frame);
  g_trap_privilege.leave();
  shizuku::kernel_instance.consume_pending_step();
  return frame;
}

/* An exception raised at CPL3. Runs on the RSP0 stack (or the vector's IST),
 * which is abandoned by leaving through first_return. */
[[noreturn]] void user_fault(TrapFrame* tf, uint64_t cr2) {
  g_trap_privilege.enter(tf->cs);
  auto* ctx = shizuku::kernel_instance.current_context();
  ctx->frame = *tf;
  ctx->sp = &ctx->frame;
  ctx->privileged = false;
  g_fault_status = static_cast<uint32_t>((tf->vector << 16) |
                                         (tf->error_code & 0xFFFFU));
  g_fault_address = tf->vector == 14 ? static_cast<uintptr_t>(cr2) : 0;
  shizuku::kernel_instance.fault_dispatch(ctx);
  shizuku_x86_64_first_return(finish_trap());
}

}  // namespace

extern "C" TrapFrame* shizuku_x86_64_syscall_dispatch(TrapFrame* ist_tf) {
  g_trap_privilege.enter(ist_tf->cs);
  auto* ctx = shizuku::kernel_instance.current_context();
  ctx->frame = *ist_tf;
  ctx->sp = &ctx->frame;
  ctx->privileged = (ctx->frame.cs & 3ULL) == 0;

  shizuku::kernel_instance.svc_dispatch(ctx);
#if SHIZUKU_X86_64_SELFTEST
  if (shizuku_x86_64_dispatch_probe != nullptr) {
    shizuku_x86_64_dispatch_probe();
  }
#endif
  return finish_trap();
}

extern "C" TrapFrame* shizuku_x86_64_timer_dispatch(TrapFrame* ist_tf) {
  shizuku::arch::x86_64::lapic::eoi();

  if (!g_trap_privilege.enter(ist_tf->cs)) {
    /* Interrupted a trap: ctx->frame holds the outer trap's frame and must not
     * be overwritten. Resume the kernel and expire at the outer exit. */
    g_timer_deferred = true;
    g_trap_privilege.leave();
    return ist_tf;
  }
  auto* ctx = shizuku::kernel_instance.current_context();
  ctx->frame = *ist_tf;
  ctx->sp = &ctx->frame;
  ctx->privileged = (ctx->frame.cs & 3ULL) == 0;

  shizuku::kernel_instance.timer_expired();
  return finish_trap();
}

namespace shizuku::archs {

bool x86_64::current_priv() {
  uint16_t cs = 0;
  asm volatile("mov %%cs, %0" : "=r"(cs));
  if ((cs & 3U) != 0) {
    return false;  // U code must not touch kernel memory to answer this.
  }
  /* Keeps the compiler from hoisting the kernel load above the CPL test. */
  asm volatile("" ::: "memory");
  return g_trap_privilege.privileged_at_cpl0();
}

void x86_64::install_syscall_gate() {
  namespace gdt = shizuku::arch::x86_64::gdt;
  namespace idt = shizuku::arch::x86_64::idt;
  idt::set_user_fault_handler(&user_fault);
  /* The only gate CPL3 may raise; timer and exception gates stay DPL=0. */
  idt::set_raw_gate(0x80,
                    reinterpret_cast<uint64_t>(&shizuku_x86_64_syscall_entry),
                    gdt::kIstSyscall,
                    3);
}

void x86_64::install_timer_gate() {
  namespace gdt = shizuku::arch::x86_64::gdt;
  namespace idt = shizuku::arch::x86_64::idt;
  namespace lapic = shizuku::arch::x86_64::lapic;
  idt::set_raw_gate(lapic::kTimerVector,
                    reinterpret_cast<uint64_t>(&shizuku_x86_64_timer_entry),
                    gdt::kIstTimer,
                    0);
}

[[noreturn]] void x86_64::enter_thread_mode(uintptr_t stack_top,
                                            uintptr_t stack_limit,
                                            void (*entry)()) {
  auto* ctx = shizuku::kernel_instance.current_context();
  stack_limit_set(*ctx, stack_limit);
  prepare_thread_entry(*ctx, stack_top, reinterpret_cast<uintptr_t>(entry),
                       return_stub(), 0);
  shizuku_x86_64_first_return(ctx->sp);
}

void x86_64::timer_oneshot(uint32_t cycles) {
  namespace lapic = shizuku::arch::x86_64::lapic;
  if (cycles == 0) {
    lapic::stop_timer();
    return;
  }
  lapic::start_oneshot(cycles);
}

void x86_64::timer_cancel() {
  shizuku::arch::x86_64::lapic::stop_timer();
}

uint32_t x86_64::timer_remaining(bool& wrapped) {
  namespace lapic = shizuku::arch::x86_64::lapic;
  if (!lapic::is_oneshot_armed()) {
    wrapped = false;
    return 0;
  }
  const uint32_t curr = lapic::current_count();
  if (curr == 0) {
    wrapped = true;
    return 0;
  }
  const uint32_t init = lapic::oneshot_initial_count();
  wrapped = false;
  return curr > init ? init : curr;
}

void x86_64::pend_context_switch() {
  g_pend_switch = true;
}

uint32_t x86_64::debug_reason_take() {
  return 0;
}

void x86_64::debug_step(bool) {}

bool x86_64::user_range_allowed(uintptr_t address, uintptr_t bytes, bool write) {
  namespace paging = shizuku::arch::x86_64::paging;
  return shizuku::arch::x86_64::policy::user_range_ok(
      address, bytes,
      [write](uint64_t page) { return paging::user_page_ok(page, write); });
}

bool x86_64::user_string_allowed(uintptr_t address, uintptr_t max_bytes) {
  namespace paging = shizuku::arch::x86_64::paging;
  return shizuku::arch::x86_64::policy::user_string_ok(
      address, max_bytes,
      [](uint64_t page) { return paging::user_page_ok(page, false); },
      [](uint64_t at) { return *reinterpret_cast<const volatile char*>(at); });
}

bool x86_64::faulted_in_thread_mode(const context_t& context) {
  return context.sp != nullptr && (context.sp->cs & 3ULL) == 3ULL;
}

uint32_t x86_64::fault_status() {
  return g_fault_status;
}

uintptr_t x86_64::fault_address() {
  return g_fault_address;
}

void x86_64::fault_status_clear() {
  g_fault_status = 0;
  g_fault_address = 0;
}

}  // namespace shizuku::archs
