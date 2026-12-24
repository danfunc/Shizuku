#ifndef SHIZUKU_ARCH_X86_64_HPP_
#define SHIZUKU_ARCH_X86_64_HPP_

#include <cstddef>
#include <cstdint>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/trap_frame.hpp"
#include "arch/x86_64/trap_policy.hpp"
#include "arch/x86_64/x86_64_abi.hpp"
#include "shizuku/concepts/arch.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_bounds.hpp"

extern "C" {
void shizuku_x86_64_return_stub();
[[noreturn]] void shizuku_x86_64_first_return(void* frame);
uintptr_t shizuku_x86_64_desc_legacy_probe(uintptr_t, uintptr_t, uintptr_t,
                                           uintptr_t);
}

namespace shizuku::archs {

class x86_64 {
public:
  using exception_frame_t = shizuku::arch::x86_64::TrapFrame;

  static_assert(sizeof(exception_frame_t) == 176);
  static_assert(offsetof(exception_frame_t, r15) == 0);
  static_assert(offsetof(exception_frame_t, r14) == 8);
  static_assert(offsetof(exception_frame_t, r13) == 16);
  static_assert(offsetof(exception_frame_t, r12) == 24);
  static_assert(offsetof(exception_frame_t, r11) == 32);
  static_assert(offsetof(exception_frame_t, r10) == 40);
  static_assert(offsetof(exception_frame_t, r9) == 48);
  static_assert(offsetof(exception_frame_t, r8) == 56);
  static_assert(offsetof(exception_frame_t, rdi) == 64);
  static_assert(offsetof(exception_frame_t, rsi) == 72);
  static_assert(offsetof(exception_frame_t, rbp) == 80);
  static_assert(offsetof(exception_frame_t, rdx) == 88);
  static_assert(offsetof(exception_frame_t, rcx) == 96);
  static_assert(offsetof(exception_frame_t, rbx) == 104);
  static_assert(offsetof(exception_frame_t, rax) == 112);
  static_assert(offsetof(exception_frame_t, vector) == 120);
  static_assert(offsetof(exception_frame_t, error_code) == 128);
  static_assert(offsetof(exception_frame_t, rip) == 136);
  static_assert(offsetof(exception_frame_t, cs) == 144);
  static_assert(offsetof(exception_frame_t, rflags) == 152);
  static_assert(offsetof(exception_frame_t, rsp) == 160);
  static_assert(offsetof(exception_frame_t, ss) == 168);

  /* Trap frame lives inside context_t (not on the thread stack) so that a
   * same-ring int $0x80 never collides with the return address pushed by set_entry. */
  struct context_t {
    static constexpr bool CALL_HEADER_ON_STACK = true;
    static constexpr bool CALL_IN_PLACE = true;
    static constexpr bool HAS_STACK_WINDOW = true;

    exception_frame_t frame{};
    exception_frame_t* sp = nullptr;
    uintptr_t stack_limit = 0;
    /* Top of the thread's stack (exclusive). Set by prepare_thread_entry from
     * kernel data only; never derived from a user rsp. 0 refuses every CALL. */
    uintptr_t stack_ceiling = 0;
    /* End of the stack the running unprivileged activation may use. */
    uintptr_t window_top = 0;
    bool privileged = true;
    uintptr_t region_base = 0;
    uintptr_t region_limit = 0;
  };

  using method_t = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                 uintptr_t);
  using syscall_result = shizuku::x86_64_abi::call_result;
  using time_result = shizuku::x86_64_abi::time_result;

  static constexpr bool CALL_IN_PLACE = true;
  static constexpr uintptr_t CALL_RECORD_OFFSET = 0;
  static constexpr uintptr_t CALL_RECORD_BYTES =
      shizuku::x86_64_abi::CALL_RECORD_BYTES;
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 4096;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr shizuku::grant_access GRANT_ACCESS = shizuku::grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool HAS_STACK_WINDOW = true;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = true;
  static constexpr bool CHECKS_USER_POINTERS = true;
  static constexpr bool HAS_KERNEL_SERVICE_PORT = false;
  static constexpr bool HAS_RESUME_SCRUB = false;
  static constexpr bool HAS_CFSR_FAULT_STATUS = false;
  static constexpr bool at_service_gate(const exception_frame_t&) { return false; }
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = true;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = true;
  static constexpr bool IS_ARMV8M = false;
  /* Keeps the chain, depth and call_count checks on every return. The callers'
   * records are closed to a U callee (stage D4), so dropping the checks may be
   * sound, but it has not been argued for shared pages between windows. */
  static constexpr bool CALL_RECORDS_OUT_OF_CALLEE_REACH = false;
  /* The windows are recomputed from the tables at every trap exit. */
  static constexpr bool CALL_RECORD_HOLDS_RESUME_IMAGE = false;
  static constexpr bool HAS_FULL_DESCRIPTOR_ABI = true;
  static constexpr bool RECUR_LIMIT_FROM_STACK = true;
  static constexpr bool HAS_CYCLE_COUNTER = true;
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 0;
  static constexpr uint32_t CALL_HEADROOM = 1024;
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = sizeof(exception_frame_t);
  static constexpr uint32_t FAULT_CONTEXT_BYTES = sizeof(context_t);
  static constexpr uint32_t TIMER_MAX_CYCLES = 0xFFFFFFFFu;
  static constexpr uint32_t TIMER_MIN_CYCLES = 100u;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 4096;
  static constexpr bool STACK_WINDOW_FIXED_BOTTOM = true;
  static constexpr uintptr_t stack_window_top(uintptr_t return_sp) {
    return shizuku::arch::x86_64::policy::stack_window_top(return_sp);
  }
  static void set_window_top(context_t& context, uintptr_t top) {
    context.window_top = top;
  }
  static void lower_callee_stack(exception_frame_t& frame, uintptr_t top) {
    frame.rsp = top;
  }
  static constexpr uintptr_t kMaxObjectWindows = 72;

  struct stack_window {
    uint32_t rbar = 0;
    uint32_t rlar = 0;
  };
  /* rbar = base, rlar = exclusive limit; {0, 0} if not whole pages below 4 GiB. */
  static constexpr stack_window encode_stack_window(uintptr_t base, uintptr_t limit) {
    namespace policy = shizuku::arch::x86_64::policy;
    if (!policy::page_aligned(base) || !policy::page_aligned(limit) ||
        base >= limit || limit >= policy::kIdentityLimit) {
      return {};
    }
    return {static_cast<uint32_t>(base), static_cast<uint32_t>(limit)};
  }

  /* Object windows. [base, limit) in whole pages; 0/0 = none. */
  struct protection_image {
    uint64_t data_base, data_limit, mmio_base, mmio_limit;
  };
  static constexpr protection_image EMPTY_IMAGE{};
  using bounds_table = shizuku::object_bounds_table<x86_64, kMaxObjectWindows, 1>;
  static bool mmio_permitted(const shizuku::address_range& range);
  static bool encode_object_image(const shizuku::object_bounds& bounds,
                                  protection_image& image);
  static void write_object_image(const protection_image& image, uint32_t core);
  /* The windows are computed at the trap exit (OBJECT_WINDOW_AT_RESUME). */
  static void switch_callee_protection(context_t&, exception_frame_t&, uint32_t, bool) {}
  static void switch_caller_protection(uint32_t) {}

  /* Opens exactly what the code about to run may touch. Every trap exit calls it. */
  static void commit_protection(uint64_t exit_cs);
  /* A grant is read-only, and CR0.WP makes that bind the kernel too, so every
   * trap entry makes the page writable again before the kernel stores anything. */
  static void close_grant();

  static constexpr bool region_range_representable(uintptr_t base, uintptr_t limit) {
    return shizuku::arch::x86_64::policy::grant_representable(base, limit);
  }

  static uint32_t exc_frame_bytes(const context_t&) {
    return static_cast<uint32_t>(sizeof(exception_frame_t));
  }

  static uintptr_t psp_after_return(const context_t& context) {
    return context.sp != nullptr ? context.sp->rsp : 0;
  }

  static void normalize_frame(exception_frame_t&) {}

  static uintptr_t arg(const exception_frame_t& frame, unsigned index) {
    switch (index) {
      case 0: return frame.rdi;
      case 1: return frame.rsi;
      case 2: return frame.rdx;
      case 3: return frame.r10;
      case 4: return frame.r8;
      case 5: return frame.r9;
      case 6: return frame.r12;
      case 7: return frame.r13;
      default: return 0;
    }
  }

  static constexpr uint64_t kArgs4 =
      shizuku::arch::x86_64::policy::kKeepRdi |
      shizuku::arch::x86_64::policy::kKeepRsi |
      shizuku::arch::x86_64::policy::kKeepRdx |
      shizuku::arch::x86_64::policy::kKeepRcx;

  /* Only meaningful after set_entry; see policy::scrub_user_entry. */
  [[gnu::always_inline]] static inline void keep_arguments(
      exception_frame_t& frame,
      uint64_t registers) {
    frame.vector |= registers;
  }

  static void set_args(exception_frame_t& frame, const uintptr_t* args) {
    frame.rdi = args[0];
    frame.rsi = args[1];
    frame.rdx = args[2];
    frame.rcx = args[3];
    keep_arguments(frame, kArgs4);
  }

  static void set_handler_args(exception_frame_t& frame,
                               const uintptr_t* args,
                               uintptr_t) {
    set_args(frame, args);
    frame.r8 = args[4];
    keep_arguments(frame, shizuku::arch::x86_64::policy::kKeepR8);
  }

  [[gnu::always_inline]] static inline void set_method_argument(
      exception_frame_t& frame,
      uintptr_t argument) {
    frame.rdi = argument;
    keep_arguments(frame, shizuku::arch::x86_64::policy::kKeepRdi);
  }

  [[gnu::always_inline]] static inline void move_descriptor_arguments(
      exception_frame_t& frame) {
    const uintptr_t a0 = frame.rdx;
    const uintptr_t a1 = frame.r10;
    const uintptr_t a2 = frame.r8;
    const uintptr_t a3 = frame.r9;
    const uintptr_t a4 = frame.r12;
    const uintptr_t a5 = frame.r13;
    frame.rdi = a0;
    frame.rsi = a1;
    frame.rdx = a2;
    frame.rcx = a3;
    frame.r8 = a4;
    frame.r9 = a5;
    keep_arguments(frame, kArgs4 | shizuku::arch::x86_64::policy::kKeepR8 |
                              shizuku::arch::x86_64::policy::kKeepR9);
  }

  static void set_result(exception_frame_t& frame,
                         uintptr_t error,
                         uintptr_t value) {
    frame.rax = error;
    frame.rdx = value;
  }

  static void set_time_result(exception_frame_t& frame,
                              shizuku::object_error error,
                              uint64_t value) {
    frame.rax = static_cast<uintptr_t>(error);
    frame.rdx = static_cast<uint32_t>(value);
    frame.rsi = static_cast<uint32_t>(value >> 32);
  }

  /* SysV entry expects rsp % 16 == 8 with the return address at [rsp]. */
  static void set_entry(exception_frame_t& frame, uintptr_t pc, uintptr_t lr) {
    const uintptr_t sp = (frame.rsp & ~static_cast<uintptr_t>(15)) - 8u;
    *reinterpret_cast<uintptr_t*>(sp) = lr;
    frame.rsp = sp;
    frame.rip = pc;
    frame.rflags = shizuku::arch::x86_64::policy::normalize_rflags(frame.rflags);
    frame.vector = shizuku::arch::x86_64::policy::kEntryMark;
  }

  static uintptr_t return_stub() {
    return reinterpret_cast<uintptr_t>(&shizuku_x86_64_return_stub);
  }

  static uintptr_t legacy_abi_probe_entry() {
    return reinterpret_cast<uintptr_t>(&shizuku_x86_64_desc_legacy_probe);
  }

  [[gnu::always_inline]] static inline uintptr_t frame_pc(
      const exception_frame_t& frame) {
    return frame.rip;
  }

  static uintptr_t frame_lr(const exception_frame_t& frame) {
    return frame.rsp != 0 ? *reinterpret_cast<const uintptr_t*>(frame.rsp) : 0;
  }

  static uintptr_t call_return_sp(const context_t& context) {
    return context.sp->rsp;
  }

  static constexpr uintptr_t record_return_sp(uintptr_t record) {
    return record - CALL_RECORD_OFFSET;
  }

  /* What a callee needs under its entry sp. */
  static constexpr uintptr_t callee_reserve_bytes() {
    return 2u * sizeof(exception_frame_t) + EXC_FRAME_MAX_BYTES +
           FAULT_CONTEXT_BYTES + CALL_HEADROOM;
  }

  /* An unprivileged activation must not make the kernel write above its window:
   * the records of its callers are there. */
  static uintptr_t record_ceiling(const context_t& context) {
    return context.privileged ? context.stack_ceiling : context.window_top;
  }

  static bool call_record_room_at(const context_t& context,
                                  uintptr_t return_sp) {
    return shizuku::arch::x86_64::policy::call_record_fits(
        return_sp, stack_limit(context), record_ceiling(context),
        CALL_RECORD_BYTES, callee_reserve_bytes());
  }

  static bool user_callee_room_at(const context_t& context,
                                  uintptr_t return_sp) {
    return shizuku::arch::x86_64::policy::call_record_fits(
        stack_window_top(return_sp), stack_limit(context), context.stack_ceiling,
        0, callee_reserve_bytes());
  }

  static bool call_entry_has_return_room(const context_t& context,
                                         uint32_t header_bytes) {
    const uintptr_t limit = stack_limit(context);
    if (context.sp == nullptr) {
      return false;
    }
    const uintptr_t frame_bytes = exc_frame_bytes(context);
    const uintptr_t unaligned =
        header_bytes + frame_bytes + HANDLER_STACK_ARG_BYTES;
    const uintptr_t total = (unaligned + 7u) & ~static_cast<uintptr_t>(7u);
    const uintptr_t dispatch_reserve = unaligned + EXC_FRAME_MAX_BYTES +
                                       FAULT_CONTEXT_BYTES + CALL_HEADROOM;
    const uintptr_t sp = context.sp->rsp;
    return shizuku::arch::x86_64::policy::call_record_fits(
        sp, limit, record_ceiling(context), 0, 2u * total + dispatch_reserve);
  }

  [[gnu::always_inline]] static exception_frame_t* call_resume_at(
      context_t& context,
      uintptr_t pc,
      uintptr_t sp,
      bool privileged,
      uintptr_t region_base,
      uintptr_t region_limit,
      bool scrub) {
    namespace gdt = shizuku::arch::x86_64::gdt;
    exception_frame_t* frame = &context.frame;
    /* A privileged callee's registers must not reach a U caller. */
    if (scrub || (!privileged && (frame->cs & 3ULL) == 0)) {
      frame->r15 = 0;
      frame->r14 = 0;
      frame->r13 = 0;
      frame->r12 = 0;
      frame->r11 = 0;
      frame->r10 = 0;
      frame->r9 = 0;
      frame->r8 = 0;
      frame->rdi = 0;
      frame->rsi = 0;
      frame->rbp = 0;
      frame->rcx = 0;
      frame->rbx = 0;
    }
    frame->rip = pc;
    frame->rsp = sp;
    frame->rflags = shizuku::arch::x86_64::policy::normalize_rflags(frame->rflags);
    frame->cs = privileged ? gdt::kKernelCs : gdt::kUserCs;
    frame->ss = privileged ? gdt::kKernelDs : gdt::kUserDs;
    context.sp = frame;
    context.privileged = privileged;
    context.region_base = region_base;
    context.region_limit = region_limit;
    return frame;
  }

  [[gnu::always_inline]] static inline bool context_privileged(
      const context_t& context) {
    return context.privileged;
  }

  static void set_priv(context_t& context, bool privileged) {
    namespace gdt = shizuku::arch::x86_64::gdt;
    context.privileged = privileged;
    if (context.sp != nullptr) {
      context.sp->cs = privileged ? gdt::kKernelCs : gdt::kUserCs;
      context.sp->ss = privileged ? gdt::kKernelDs : gdt::kUserDs;
    }
  }

  /* Masks interrupts around a kernel table update. CPL0 only (cli faults at
   * CPL3). The saved word is RFLAGS.IF, so nested sections stay masked. */
  static uint32_t irq_save() {
    const uint32_t previous = static_cast<uint32_t>(
        shizuku::arch::x86_64::cpu::read_rflags() & kRflagsIf);
    shizuku::arch::x86_64::cpu::cli();
    return previous;
  }
  static void irq_restore(uint32_t previous) {
    if ((previous & kRflagsIf) != 0) {
      shizuku::arch::x86_64::cpu::sti();
    }
  }
  static constexpr uint32_t kRflagsIf = 1U << 9;

  static void stack_limit_set(context_t& context, uintptr_t limit) {
    context.stack_limit = limit;
  }

  static uintptr_t stack_limit(const context_t& context) {
    return context.stack_limit;
  }

  static void set_region_window(context_t& context,
                                uintptr_t base,
                                uintptr_t limit) {
    context.region_base = base;
    context.region_limit = limit;
  }

  static bool cycle_counter_enable() { return true; }

  static uint32_t cycle_counter_read() {
    return static_cast<uint32_t>(shizuku::arch::x86_64::cpu::rdtsc());
  }

  static uint32_t cycle_counter_read_serialized() {
    asm volatile("lfence" ::: "memory");
    const uint32_t cycles =
        static_cast<uint32_t>(shizuku::arch::x86_64::cpu::rdtsc());
    asm volatile("lfence" ::: "memory");
    return cycles;
  }

  static bool cas32(volatile uint32_t* address,
                    uint32_t expected,
                    uint32_t desired) {
    return __atomic_compare_exchange_n(const_cast<uint32_t*>(address),
                                       &expected, desired, false,
                                       __ATOMIC_ACQUIRE, __ATOMIC_RELAXED);
  }

  static void store_release32(volatile uint32_t* address, uint32_t value) {
    __atomic_store_n(const_cast<uint32_t*>(address), value, __ATOMIC_RELEASE);
  }

  static uint32_t load_acquire32(volatile uint32_t* address) {
    return __atomic_load_n(const_cast<uint32_t*>(address), __ATOMIC_ACQUIRE);
  }

  [[gnu::always_inline]] static time_result get_time_us() {
    return shizuku::x86_64_abi::syscall_time(
        static_cast<uintptr_t>(shizuku::object_api::GET_TIME_US));
  }

  [[gnu::always_inline]] static syscall_result syscall(uintptr_t number,
                                                       uintptr_t a1 = 0,
                                                       uintptr_t a2 = 0,
                                                       uintptr_t a3 = 0,
                                                       uintptr_t a4 = 0) {
    return shizuku::x86_64_abi::syscall5(number, a1, a2, a3, a4);
  }

  [[gnu::always_inline]] static syscall_result syscall(uintptr_t number,
                                                       uintptr_t a1,
                                                       uintptr_t a2,
                                                       uintptr_t a3,
                                                       uintptr_t a4,
                                                       uintptr_t a5,
                                                       uintptr_t a6,
                                                       uintptr_t a7) {
    return shizuku::x86_64_abi::syscall8(number, a1, a2, a3, a4, a5, a6, a7);
  }

  static void prepare_thread_entry(context_t& context,
                                   uintptr_t stack_top,
                                   uintptr_t entry_pc,
                                   uintptr_t return_pc,
                                   uintptr_t argument) {
    namespace gdt = shizuku::arch::x86_64::gdt;
    context.frame = {};
    context.sp = &context.frame;
    context.stack_ceiling = stack_top;
    context.window_top = stack_top;
    const uintptr_t rsp = (stack_top & ~static_cast<uintptr_t>(15)) - 8u;
    *reinterpret_cast<uintptr_t*>(rsp) = return_pc;
    context.frame.rsp = rsp;
    context.frame.rip = entry_pc;
    context.frame.rdi = argument;
    context.frame.cs = context.privileged ? gdt::kKernelCs : gdt::kUserCs;
    context.frame.ss = context.privileged ? gdt::kKernelDs : gdt::kUserDs;
    context.frame.rflags = shizuku::arch::x86_64::policy::normalize_rflags(0);
  }

  static bool current_priv();

  /* The one place that decides which memory the kernel may touch on behalf of
   * CPL3 code. Stage D3 replaces the page predicate behind these two. */
  static bool user_range_allowed(uintptr_t address, uintptr_t bytes, bool write);
  static bool user_string_allowed(uintptr_t address, uintptr_t max_bytes);
  static bool caller_may_access(const context_t& context,
                                uintptr_t address,
                                uintptr_t bytes,
                                bool write) {
    return context.privileged || user_range_allowed(address, bytes, write);
  }
  /* A supervisor-only address for the unprivileged deny test. */
  static uintptr_t forbidden_probe_address() {
    return static_cast<uintptr_t>(
        shizuku::arch::x86_64::gdt::supervisor_probe_address());
  }
  /* bit0 = CPL3. Readable from any ring. */
  static uint32_t control_register() {
    uint16_t cs = 0;
    asm volatile("mov %%cs, %0" : "=r"(cs));
    return shizuku::arch::x86_64::policy::control_register_from_cs(cs);
  }
  static void install_syscall_gate();
  static void install_timer_gate();
  [[noreturn]] static void enter_thread_mode(uintptr_t stack_top,
                                             uintptr_t stack_limit,
                                             void (*entry)());
  static void timer_oneshot(uint32_t cycles);
  static void timer_cancel();
  static uint32_t timer_remaining(bool& wrapped);
  static void pend_context_switch();

  static uint32_t debug_reason_take();
  static void debug_step(bool on);
  static bool faulted_in_thread_mode(const context_t& context);
  static uint32_t fault_status();
  static uintptr_t fault_address();
  static void fault_status_clear();
};

static_assert(shizuku::concepts::arch_requires<x86_64>,
              "x86_64 must satisfy the arch concept");

}  // namespace shizuku::archs

#endif  // SHIZUKU_ARCH_X86_64_HPP_
