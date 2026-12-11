#ifndef SHIZUKU_ARMV8M_RESUME_HPP
#define SHIZUKU_ARMV8M_RESUME_HPP
#include "shizuku/hot.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/svc_inline_cnt.hpp"

namespace shizuku {

template <class Objects>
[[gnu::noinline]] inline SHIZUKU_SVC_RAM void armv8m_refresh_resume_grant(
    KERNEL::CONTEXT &context, uint32_t object, const Objects &objects) {
  // A suspended U activation's cached grant can outlive a revoke or update.
  const auto window = objects.return_region_in_trap(object);
  ARCH::set_region_window(context, window.base, window.limit);
}

// The only window/step preparation shared by SVC and PendSV. The caller has
// already selected the final activation/thread; intermediate unwind steps do
// not touch the hardware stack window.
// thread / core は呼び出し側がすでに引いた現在スレッドと core_num (SVC は入口で 1 度だけ構築する)。
// RefreshGrant = false は、直前に呼び先の窓を新しい写し (方法記述子か行) から張った call 段だけ (call 段が必ず積まれている)。
//   中断していた活性化へ戻る経路 (exit・PendSV) は、中断中の取り消しや GRANT_REGION を拾うため必ず読み直す。
template <class Arch>
concept writes_unprivileged_resume_at_once =
    requires(typename Arch::core_num core, uint32_t object, uintptr_t grant) {
      Arch::program_unprivileged_resume(core, object, object, object, grant, grant);
    };

template <class Arch>
concept restores_resume_image =
    requires(typename Arch::core_num core, uint32_t word, const typename Arch::context_t &context) {
      Arch::restore_unprivileged_resume(core, word, Arch::resume_image_of_returned(context));
    };

// FromRecord: exit の直後で、caller の再開の像が caller の記録の上にある (記録を積んだときの影)。
template <bool RefreshGrant = true, bool Measure = false, bool FromRecord = false, class Objects,
          class Arch = ARCH>
[[gnu::always_inline]] inline KERNEL::CONTEXT *armv8m_prepare_resume(
    KERNEL::THREAD &thread, ARCH::core_num core, const Objects &objects) {
  auto &kernel = kernel_instance;
  auto *context = thread.context;
  kernel.consume_pending_step(core);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (Measure) svc_inline_cnt::begin_mpu(core.index(), true);
#endif
  // 窓が要るのは非特権が走るときだけ。特権は PRIVDEFENA で窓に制限されない (stack 窓が覆わない
  // stack も特権には届く) ので、特権の再開では stack 窓を無効 (ARCH::PRIVILEGED_STACK_*) にする。
  // 無効は影の正規値 {0, 0} なので、特権 → 特権は影と同じで何も書かない。非特権の再開 (今が非特権) は
  // thread の窓 (呼び先なら shrink 済み)・data・MMIO・貸与の 4 region を影と比べずに丸ごと書く。
  // ★判定は context の特権だけで、前回の再開を覚える状態は持たない (非特権の経路に費用を足さない)。
  //   遷移ごとの stack 窓の扱いは m2m-switch-20261117/report1.md の「4 回目 (W1 の採用)」の表。
  if (ARCH::context_unprivileged(*context)) {
    if constexpr (FromRecord && restores_resume_image<Arch>) {
      // 像のあと窓が書かれていれば false で、下の再計算へ落ちる。context の貸与窓 (exit で {0, 0}) は
      // 次の再開 (exit・PendSV は読み直す / call は呼び先の窓で上書きする) まで読まれない。
      if (Arch::restore_unprivileged_resume(core, thread.stack_rbar,
                                            Arch::resume_image_of_returned(*context))) {
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
        if constexpr (Measure) svc_inline_cnt::end_mpu(core.index());
#endif
        return context;
      }
    }
    // Dispatch activations always resume privileged.
    const uint32_t object = RefreshGrant ? thread.identity_object() : thread.entered_call_object();
    if constexpr (RefreshGrant) armv8m_refresh_resume_grant(*context, object, objects);
    uint32_t stack_limit = thread.stack_rlar;
    if (thread.call_stack.depth != 0)
      stack_limit = ARCH::shrink_stack_limit(thread.stack_rlar, ARCH::record_return_sp(thread.call_stack.top));
    if constexpr (writes_unprivileged_resume_at_once<Arch>) {
      Arch::program_unprivileged_resume(core, thread.stack_rbar, stack_limit, object,
                                        context->region_base, context->region_limit);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
      if constexpr (Measure) svc_inline_cnt::end_mpu(core.index());
#endif
      return context;
    } else {
      ARCH::apply_grant_window(context->region_base, context->region_limit, core);
      ARCH::apply_stack_window(thread.stack_rbar, stack_limit, core);
      ARCH::switch_caller_protection(object, core);
    }
  } else {
    ARCH::apply_grant_window(context->region_base, context->region_limit, core);
    ARCH::apply_stack_window(ARCH::PRIVILEGED_STACK_RBAR, ARCH::PRIVILEGED_STACK_RLAR, core);
  }
  // 入場・復帰で張った窓と、ここまでの貸与窓・stack 窓の書込みを、例外復帰の前に 1 度で待つ。
  ARCH::mpu_sync(core);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (Measure) svc_inline_cnt::end_mpu(core.index());
#endif
  return context;
}

} // namespace shizuku
#endif
