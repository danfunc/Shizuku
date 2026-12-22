#ifndef SHIZUKU_ARMV8M_SVC_HPP
#define SHIZUKU_ARMV8M_SVC_HPP
#include "shizuku/armv8m_resume.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/service_profile.hpp"
#include "shizuku/svc_direct.hpp"
#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/cost_probe.hpp"
extern "C" void shizuku_svc_breakdown_probe(uint32_t, uint32_t, uint32_t);

namespace shizuku::armv8m_svc_detail {

static_assert(cost_probe::api_count == svc_direct_table_size);

[[gnu::always_inline]] inline void probe(uint32_t point, uint32_t exc_return, uint32_t api) {
  if constexpr (ARCH::SVC_BREAKDOWN_ENABLED)
    shizuku_svc_breakdown_probe(point, exc_return, api);
}
[[gnu::always_inline]] inline void probe_return(uint32_t exc_return, uint32_t api) {
  probe(3, exc_return, api); probe(4, exc_return, api);
  probe(5, exc_return, api); probe(6, exc_return, api);
}

struct profile_span {
  [[gnu::always_inline]] profile_span() {
    if constexpr (service_profile::enabled) shizuku_service_handler_begin();
  }
  [[gnu::always_inline]] ~profile_span() {
    if constexpr (service_profile::enabled) shizuku_service_handler_end();
  }
};

[[noreturn, gnu::noinline, gnu::cold]] static void corrupt_ledger() {
  KERNEL::BOARD::panic("call ledger count underflow");
}

// The trusted limit of the activation that issued this SVC (not supplied by PSP).
template <class Thread>
[[gnu::always_inline]] inline uint32_t stack_ceiling(const Thread &activation) {
  return activation.call_stack.depth != 0
      ? (uint32_t)ARCH::record_return_sp(activation.call_stack.top)
      : (activation.stack_rlar & ~31u) + 32u;
}

// The original thread is still current and still owns its state until PendSV's
// CTX_SAVE finishes. No READY publication can race that save.
[[gnu::always_inline]] inline void return_pended(KERNEL::CONTEXT *context, uintptr_t psp,
                                                 uint32_t exc_return, uint32_t api) {
  if (context->sp != reinterpret_cast<ARCH::exception_frame_t *>(psp))
    asm volatile("msr psp, %0" :: "r"(context->sp) : "memory");
  ARCH::pend_context_switch();
  probe_return(exc_return, api);
}

// Windows, privilege and PSP are re-applied only when the body changed the frame.
template <svc_direct_kind Kind = svc_direct_kind::GET_CURRENT>
[[gnu::always_inline]] inline void return_resumed(KERNEL::CONTEXT *context, KERNEL::THREAD &thread,
                                                  ARCH::core_num core, uint32_t exc_return, uint32_t api) {
  probe(3, exc_return, api);
  constexpr bool entered_call = Kind == svc_direct_kind::CALL_METHOD || Kind == svc_direct_kind::CALL_DESCRIPTOR;
  armv8m_prepare_resume<!entered_call, entered_call || Kind == svc_direct_kind::EXIT_METHOD,
                        Kind == svc_direct_kind::EXIT_METHOD>(thread, core, kernel_object_instance);
  probe(4, exc_return, api);
  // FPCA/SPSEL remain hardware-owned. Only nPRIV changes on an object switch.
  uint32_t next_control;
  asm volatile("mrs %0, control" : "=r"(next_control));
  next_control = (next_control & ~1u) | (context->control & 1u);
  probe(5, exc_return, api);
  // No ISB: the exception return that follows is a context synchronization event, and
  // CONTROL.nPRIV only matters to Thread mode (the handler stays privileged).
  if constexpr (Kind == svc_direct_kind::CALL_METHOD || Kind == svc_direct_kind::CALL_DESCRIPTOR) {
    // Direct CALL edits the stacked PC and LR at the entry PSP. It neither
    // switches threads nor changes the thread's stack limit.
    asm volatile("msr control, %0" :: "r"(next_control) : "memory");
  } else {
    asm volatile("msr psp, %0\nmsr psplim, %1\nmsr control, %2"
        :: "r"(context->sp), "r"(context->psplim), "r"(next_control) : "memory");
  }
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (Kind == svc_direct_kind::CALL_METHOD ||
                Kind == svc_direct_kind::CALL_DESCRIPTOR) {
    shizuku::svc_inline_cnt::finish_call(core.index(), thread.identity_object());
  } else if constexpr (Kind == svc_direct_kind::EXIT_METHOD) {
    shizuku::svc_inline_cnt::finish_exit(core.index(), thread.identity_object());
  }
#endif
  probe(6, exc_return, api);
}

// Native call/exit bodies update context.sp, never hardware PSP. Read the original
// PSP here, only on the scrub branch, instead of keeping it live through unwind.
[[gnu::noinline, gnu::cold]] static void pend_tail(
    KERNEL::CONTEXT *context, uint32_t exc_return, uint32_t api) {
  uintptr_t psp;
  asm volatile("mrs %0, psp" : "=r"(psp) :: "memory");
  return_pended(context, psp, exc_return, api);
}

// General path: every number, every caller. Anything the direct bodies decline
// (thread switches, kernel-object callers, dedicated parent handlers, the
// service gate, unknown numbers) ends up here.
// core_num は trap 入口で一度だけ構築され以後引き回される。
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void generic(uint32_t exc_return,
                                                                    ARCH::core_num core) {
  uintptr_t psp;
  uint32_t control;
  asm volatile("mrs %0, psp\nmrs %1, control" : "=r"(psp), "=r"(control) :: "memory");
  auto &kernel = kernel_instance;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  svc_inline_cnt::record_generic_hit(core.index());
#endif
  auto *context = kernel.current_thread_on(core.index()).context;
  const uint32_t api = reinterpret_cast<ARCH::exception_frame_t *>(psp)->r0;
  if constexpr (route_cost_probe_enabled)
    cost_probe::routes<true>::record(core.index(), cost_probe::route::generic, api);
  probe(0, exc_return, api);
  profile_span profile;
  context->sp = reinterpret_cast<ARCH::exception_frame_t *>(psp);
  context->exc_return = exc_return;
  context->control = control;
  context->stack_ceiling = stack_ceiling(kernel.current_thread_on(core.index()));
  const uintptr_t pc = context->sp->pc;
  const auto depth = kernel.current_thread_on(core.index()).call_stack.depth;
  ARCH::s_in_svc[core.index()] = true;
  probe(1, exc_return, api);
  kernel.svc_dispatch(context, core);
  probe(2, exc_return, api);
  ARCH::s_in_svc[core.index()] = false;

  if (ARCH::s_deferred_svc[core.index()] || ARCH::s_resume_scrub[core.index()]) {
    return_pended(context, psp, exc_return, api);
    return;
  }
  auto &thread = kernel.current_thread_on(core.index());
  if ((uintptr_t)context->sp == psp && context->sp->pc == pc &&
      context->control == control && thread.call_stack.depth == depth) {
    probe_return(exc_return, api);
    return;
  }
  return_resumed(context, thread, core, exc_return, api);
}

// Direct path (the counterpart of the C6 ecall_direct): the body of one API is
// expanded here and runs on the trapped frame. It skips svc_dispatch, the s_in_svc
// bookkeeping and the full context write, and re-applies the hardware windows only
// when the body actually moved the caller (pc / sp / control / depth).
// The context fields the in-place bodies read are written: sp, exc_return, control and,
// for calls, the activation's stack ceiling.
// A body that declines (FORWARD, e.g. the outermost method returning) and a caller that
// is not on the native route (kernel object itself, dedicated parent handler, the
// service gate) take the general path; the bodies change nothing before declining.
template <svc_direct_kind Kind>
[[gnu::always_inline]] inline void direct(uint32_t exc_return, uintptr_t psp, ARCH::core_num core) {
  constexpr bool is_call = Kind == svc_direct_kind::CALL_METHOD ||
                           Kind == svc_direct_kind::CALL_DESCRIPTOR;
  constexpr bool scrubs = Kind == svc_direct_kind::EXIT_METHOD ||
                          Kind == svc_direct_kind::FORWARD_CHILD_EXIT;
  constexpr bool moves_caller = is_call || scrubs;
  // CALL / EXIT use the lean body (adopted as the default). Profiling's destructor must still run
  // after the hardware resume, so that diagnostic configuration (and every other Kind) stays on the
  // original path, with its original lifetime.
  constexpr bool lean = !service_profile::enabled &&
      (is_call || Kind == svc_direct_kind::EXIT_METHOD);
  auto &kernel = kernel_instance;
  // core_num は trap 入口で一度だけ構築され以後引き回される。
  auto &thread = kernel.current_thread_on(core.index());
  auto *frame = reinterpret_cast<ARCH::exception_frame_t *>(psp);
  if (!kernel.svc_native_route_of(thread))
    return generic(exc_return, core);
  [[maybe_unused]] const uintptr_t pc = (!lean && moves_caller) ? frame->pc : 0;
  uint32_t control;
  asm volatile("mrs %0, control" : "=r"(control));
  const uint32_t api = frame->r0;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (is_call)
    shizuku::svc_inline_cnt::begin_call(core.index(), thread.identity_object(), api, control);
  else if constexpr (Kind == svc_direct_kind::EXIT_METHOD)
    shizuku::svc_inline_cnt::begin_exit(core.index(), thread.identity_object(), control);
#endif
  auto *context = thread.context;
  native::status result;
  [[maybe_unused]] bool caller_moved = false;
  {
    profile_span profile;
    probe(0, exc_return, api);
    context->sp = frame;
    context->exc_return = exc_return;
    context->control = control;
    if constexpr (is_call) context->stack_ceiling = stack_ceiling(thread);
    [[maybe_unused]] const auto depth = [&] {
      if constexpr (lean && is_call) return uint32_t{0};
      else return thread.call_stack.depth;
    }();
    probe(1, exc_return, api);
    if constexpr (Kind == svc_direct_kind::CALL_METHOD) {
      if constexpr (lean)
        caller_moved = native::try_call_method_in_place(
            kernel, thread, *context, kernel_object_instance, core);
      else
        native::call_method_in_place(kernel, thread, *context, kernel_object_instance, core);
      result = native::status::DONE;
    } else if constexpr (Kind == svc_direct_kind::CALL_DESCRIPTOR) {
      if constexpr (lean)
        caller_moved = native::try_call_descriptor_in_place(
            kernel, thread, *context, kernel_object_instance, core);
      else
        native::call_descriptor_in_place(kernel, thread, *context, kernel_object_instance, core);
      result = native::status::DONE;
    } else if constexpr (Kind == svc_direct_kind::EXIT_METHOD) {
      result = native::exit_in_place<KERNEL, KERNEL_OBJECT, false, lean>(
          kernel, kernel_object_instance, thread, *context, core);
    } else if constexpr (Kind == svc_direct_kind::FORWARD_CHILD_EXIT) {
      result = native::exit_in_place<KERNEL, KERNEL_OBJECT, true>(
          kernel, kernel_object_instance, thread, *context, core);
    } else if constexpr (Kind == svc_direct_kind::GET_CURRENT) {
      result = kernel.svc_get_current(context, core) ? native::status::DONE : native::status::FORWARD;
    } else if constexpr (Kind == svc_direct_kind::GET_CALLER) {
      result = kernel.svc_get_caller(context, core) ? native::status::DONE : native::status::FORWARD;
    } else if constexpr (Kind == svc_direct_kind::GET_TIME) {
      result = kernel.svc_get_time(context, core) ? native::status::DONE : native::status::FORWARD;
    } else {
      static_assert(Kind == svc_direct_kind::SET_BUDGET);
      result = kernel.svc_set_budget(context, core) ? native::status::DONE : native::status::FORWARD;
    }
    probe(2, exc_return, api);
    if (result == native::status::DONE) {
      if constexpr (route_cost_probe_enabled)
        cost_probe::routes<true>::record(core.index(), cost_probe::route::direct, api);
      if constexpr (!moves_caller) {
        // Only the reply registers changed: nothing to re-apply.
        probe_return(exc_return, api);
        return;
      } else {
        if constexpr (scrubs) {
          if (ARCH::s_resume_scrub[core.index()]) {
            if constexpr (lean) return pend_tail(context, exc_return, api);
            else {
              return_pended(context, psp, exc_return, api);
              return;
            }
          }
        }
        if constexpr (lean) {
          // CALL reports entry directly; no old depth survives its resolution.
          // EXIT on DONE either rejects unchanged or pops at least one record.
          if constexpr (Kind == svc_direct_kind::EXIT_METHOD)
            caller_moved = thread.call_stack.depth != depth;
          if (!caller_moved) {
            probe_return(exc_return, api);
            return;
          }
          return_resumed<Kind>(context, thread, core, exc_return, api);
          return;
        } else {
          if ((uintptr_t)context->sp == psp && frame->pc == pc &&
              context->control == control && thread.call_stack.depth == depth) {
            probe_return(exc_return, api);
            return;
          }
          return_resumed<Kind>(context, thread, core, exc_return, api);
          return;
        }
      }
    }
  }
  // The ledger was partly unwound: the same stop the general path reaches.
  if (result == native::status::CORRUPT) corrupt_ledger(); // cold, noreturn (same panic message)
  return generic(exc_return, core);
}

// One function per number. Each is an ordinary C++ exception function that the
// handler below jumps to with its own EXC_RETURN (passed as an argument, so the
// result does not depend on the compiler turning the call into a tail call).
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void call_method(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::CALL_METHOD>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void call_descriptor(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::CALL_DESCRIPTOR>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void exit_method(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::EXIT_METHOD>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void forward_child_exit(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::FORWARD_CHILD_EXIT>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void get_current(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::GET_CURRENT>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void get_time(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::GET_TIME>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void get_caller(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::GET_CALLER>(e, p, core);
}
[[gnu::noinline, gnu::noclone]] static SHIZUKU_SVC_RAM void set_budget(uint32_t e, uintptr_t p, ARCH::core_num core) {
  direct<svc_direct_kind::SET_BUDGET>(e, p, core);
}

} // namespace shizuku::armv8m_svc_detail

// The API number is in r0 of the stacked frame (`svc 0` carries no immediate), so the
// dispatch is one load and a jump table on the number; every path below is a tail call.
// The cases are written on the numbers (a table lookup first would add a flash read and a
// second range check); the asserts bind each of them to svc_direct_of, which the
// svc_attributes consistency check in svc_direct.hpp covers all 35 slots.
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD) == shizuku::svc_direct_kind::CALL_METHOD);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR) == shizuku::svc_direct_kind::CALL_DESCRIPTOR);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::EXIT_METHOD) == shizuku::svc_direct_kind::EXIT_METHOD);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::FORWARD_CHILD_EXIT) == shizuku::svc_direct_kind::FORWARD_CHILD_EXIT);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::GET_CURRENT_OBJECT) == shizuku::svc_direct_kind::GET_CURRENT);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::GET_CALLER_OBJECT) == shizuku::svc_direct_kind::GET_CALLER);
static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::SET_BUDGET) == shizuku::svc_direct_kind::SET_BUDGET);

namespace shizuku::armv8m_svc_detail {

[[gnu::always_inline]] inline void dispatch(uint32_t exc_return, uintptr_t psp, ARCH::core_num core) {
  switch (reinterpret_cast<ARCH::exception_frame_t *>(psp)->r0) {
  case (uint32_t)object_api::CALL_METHOD: return call_method(exc_return, psp, core);
  case (uint32_t)object_api::CALL_METHOD_DESCRIPTOR: return call_descriptor(exc_return, psp, core);
  case (uint32_t)object_api::EXIT_METHOD: return exit_method(exc_return, psp, core);
  case (uint32_t)object_api::FORWARD_CHILD_EXIT: return forward_child_exit(exc_return, psp, core);
  case (uint32_t)object_api::GET_CURRENT_OBJECT: return get_current(exc_return, psp, core);
  case (uint32_t)object_api::GET_TIME_US: return get_time(exc_return, psp, core);
  case (uint32_t)object_api::GET_CALLER_OBJECT: return get_caller(exc_return, psp, core);
  case (uint32_t)object_api::SET_BUDGET: return set_budget(exc_return, psp, core);
  default: return generic(exc_return, core);
  }
}

#if defined(__ARM_FP)
// s0-s31 を 0 にする。FPSCR は触らない (FPCA=0 からの最初の FP 命令で FPDSCR から作り直される)。
[[gnu::always_inline]] inline void clear_fp_registers() {
  asm volatile("vmov d0, %0, %0\n vmov d1, %0, %0\n vmov d2, %0, %0\n vmov d3, %0, %0\n"
               "vmov d4, %0, %0\n vmov d5, %0, %0\n vmov d6, %0, %0\n vmov d7, %0, %0\n"
               "vmov d8, %0, %0\n vmov d9, %0, %0\n vmov d10, %0, %0\n vmov d11, %0, %0\n"
               "vmov d12, %0, %0\n vmov d13, %0, %0\n vmov d14, %0, %0\n vmov d15, %0, %0\n"
               :: "r"(0) : "memory");
}
#endif

} // namespace shizuku::armv8m_svc_detail

#if defined(__ARM_FP)
// SVC を出した側が FPCA=1 (拡張フレーム) のときだけの経路。戻り値は復帰に使う EXC_RETURN。
// 性質: (1) 呼び先は基本フレーム (FPCA=0) で始まり s0-s31 は 0。(2) EXIT で callee の FP は
// caller に移らない。float / double の戻りだけ拡張フレームのまま s0 / s1 を渡す。
// (3) 活性化が変わったら、このコアの s0-s31 に前の活性化の値を残さない。
// 呼び出し段を積む・落とすのは SVC だけなので (期限切れはスレッド切替え、fault はスレッドの終了)、ここ 1 か所で足りる。
// dispatch の先は FPCA=0 の経路と同じ本体で、拡張フレームのまま段を移す。その後でフレームを直す。
extern "C" SHIZUKU_SVC_RAM __attribute__((used)) uint32_t shizuku_armv8m_svc_fp(uint32_t exc_return) {
  using namespace shizuku;
  using namespace shizuku::armv8m_svc_detail;
  // 遅延退避を、MPU の窓も EXC_RETURN も変える前に実体化する (LSPACT=0)。
  ARCH::lazy_fp_state::materialize();
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  const uint32_t entry_stamp = svc_inline_cnt::read_cyccnt();
#endif
  const ARCH::core_num core;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  svc_inline_cnt::record_svc_entry(core.index(), entry_stamp);
#endif
  uintptr_t psp;
  asm volatile("mrs %0, psp" : "=r"(psp));
  auto *frame = reinterpret_cast<ARCH::exception_frame_t *>(psp);
  auto &thread = kernel_instance.current_thread_on(core.index());
  auto *context = thread.context;
  const uint32_t depth = thread.call_stack.depth;
  const auto top = thread.call_stack.top;
  const bool fp_result = frame->r0 == (uint32_t)object_api::EXIT_METHOD &&
                         frame->r12 == RETURN_STUB_MARKER_FP;
  if (fp_result) frame->r12 = RETURN_STUB_MARKER; // 以降の経路は普通の return stub として扱う
  dispatch(exc_return, psp, core);
  // 同じ活性化へ戻るなら、拡張フレームのまま (FP の中身はそのまま)。
  if (thread.call_stack.depth == depth && thread.call_stack.top == top) return exc_return;
  if ((context->exc_return & 0x10u) == 0) {
    auto *words = reinterpret_cast<uint32_t *>(context->sp);
    if (fp_result && thread.call_stack.depth < depth) {
      // float / double の戻り: s0 / s1 (語 8, 9) 以外の s2-s15, FPSCR, 予約語を消す。
      for (unsigned i = 10; i < 26; ++i) {
        words[i] = 0;
        __asm__ volatile("" ::: "memory"); // memset (flash) 呼出しへ書き戻させない
      }
    } else {
      // 呼び先への入場、または呼び元への戻り: 8 語をこの活性化の SP の直下へ移し、基本フレームで復帰する。
      // 復帰後の SP は変わらない (拡張 104B の上端 = 基本フレームの上端、xPSR bit9 もそのまま)。
      constexpr unsigned fp_words = 18;
      for (unsigned i = 0; i < 8; ++i) words[fp_words + i] = words[i];
      for (unsigned i = 0; i < fp_words; ++i) {
        words[i] = 0;
        __asm__ volatile("" ::: "memory");
      }
      context->sp = reinterpret_cast<ARCH::exception_frame_t *>(words + fp_words);
      context->exc_return |= 0x10u;
      asm volatile("msr psp, %0" :: "r"(context->sp) : "memory");
    }
  }
  clear_fp_registers();
  return context->exc_return;
}
#endif

// The vector. A basic frame (FPCA=0) goes straight to the ordinary C++ handler with LR =
// EXC_RETURN untouched; an extended frame takes the FP function, which returns the
// EXC_RETURN to use (a plain C++ return cannot change it).
extern "C" SHIZUKU_SVC_RAM __attribute__((naked, used)) void shizuku_armv8m_svc_handler() {
#if defined(__ARM_FP)
  asm volatile("tst.w lr, #0x10\n"
               "bne.w shizuku_armv8m_svc_body\n"
               "push {r4, lr}\n"
               "mov r0, lr\n"
               "bl shizuku_armv8m_svc_fp\n"
               "add sp, #8\n"
               "bx r0\n");
#else
  asm volatile("b.w shizuku_armv8m_svc_body\n");
#endif
}

// A normal C++ exception function. The compiler preserves its own MSP frame and
// incoming return address. __builtin_return_address reads that original address
// even when the prologue has saved LR.
extern "C" SHIZUKU_SVC_RAM __attribute__((used)) void shizuku_armv8m_svc_body() {
  using namespace shizuku;
  using namespace shizuku::armv8m_svc_detail;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  const uint32_t entry_stamp = svc_inline_cnt::read_cyccnt();
#endif
  const ARCH::core_num core;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  svc_inline_cnt::record_svc_entry(core.index(), entry_stamp);
#endif
  const uint32_t exc_return = (uint32_t)(uintptr_t)__builtin_return_address(0);
  uintptr_t psp;
  asm volatile("mrs %0, psp" : "=r"(psp));
  return dispatch(exc_return, psp, core);
}

// SDK versions use either spelling in their stored vector table. Strong Thumb
// aliases put the ordinary C++ handler itself in that table as well as in the
// RAM vector installed by board::init; these aliases add no executable veneer.
asm(".global isr_svcall\n"
    ".thumb_set isr_svcall, shizuku_armv8m_svc_handler\n"
    ".global SVC_Handler\n"
    ".thumb_set SVC_Handler, shizuku_armv8m_svc_handler\n");
#endif
