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
  const auto window = objects.return_region(object);
  ARCH::set_region_window(context, window.base, window.limit);
}

// 貸与窓が書き換わった後、このコアで走り続けている activation の MPU を書き直す (doorbell の
// ハンドラから呼ぶ)。復帰だけに任せると、SVC も PendSV も通らない非特権 object に旧い窓が残る。
// 非特権に割り込んだときは PendSV の非特権の再開と同じく現在行から引き直す (開く側も届く)。
// 特権に割り込んだときは、MPU の region 5 が開いている場合だけ触る。context の窓が閉じている
// activation (dispatch など) は閉じたままにし、開き直さない。
// どちらでもなければ current_thread を引かない (このコアがまだ thread を走らせていないことがある)。
// SVC / PendSV はこのハンドラと重ならないので、thread の台帳は落ち着いている。
template <class Current, class Objects>
inline void armv8m_refresh_running_grant(bool unprivileged, Current &&current_thread,
                                         ARCH::core_num core, const Objects &objects) {
  if (!unprivileged &&
      ARCH::s_programmed_region[core.index()][ARCH::GRANT_REGION_INDEX].rlar == 0)
    return;
  auto &thread = current_thread();
  auto &context = *thread.context;
  if (unprivileged || context.region_limit != 0)
    armv8m_refresh_resume_grant(context, thread.identity_object(), objects);
  ARCH::apply_grant_window(context.region_base, context.region_limit, core);
  ARCH::mpu_sync(core);
}

// The only window/step preparation shared by SVC and PendSV. The caller has
// already selected the final activation/thread; intermediate unwind steps do
// not touch the hardware stack window.
// thread / core は呼び出し側がすでに引いた現在スレッドと core_num (SVC は入口で 1 度だけ構築する)。
// RefreshGrant = false は、直前に呼び先の窓を新しい写し (方法記述子か行) から張った call 段だけ (call 段が必ず積まれている)。
//   中断していた活性化へ戻る経路 (exit・PendSV) は、中断中の取り消しや GRANT_REGION を拾うため必ず読み直す。
template <bool RefreshGrant = true, bool Measure = false, class Objects>
[[gnu::always_inline]] inline KERNEL::CONTEXT *armv8m_prepare_resume(
    KERNEL::THREAD &thread, ARCH::core_num core, const Objects &objects) {
  auto &kernel = kernel_instance;
  auto *context = thread.context;
  kernel.consume_pending_step(core);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (Measure) svc_inline_cnt::begin_mpu(core.index(), true);
#endif
  // 窓が要るのは非特権が走るときだけ。特権は PRIVDEFENA で窓に制限されない (region 2 が覆わない
  // stack も特権には届く) ので、特権の再開では Region 2 を無効 (ARCH::PRIVILEGED_STACK_*) にする。
  // 無効は影の正規値 {0, 0} なので、特権 → 特権は影と同じで何も書かない。非特権の再開 (今が非特権) は
  // 従来どおり thread の窓 (呼び先なら shrink 済み) を張る — 非特権が絡む遷移は必ず影と比べて張り直す。
  // ★判定は context の特権だけで、前回の再開を覚える状態は持たない (非特権の経路に費用を足さない)。
  //   遷移ごとの Region 2 の扱いは m2m-switch-20261117/report1.md の「4 回目 (W1 の採用)」の表。
  // 閉じた窓の特権復帰は素通しする: stack 窓 (Region 2) と貸与窓 (Region 5) がどちらも無効で、
  // 戻り先にも貸与が無ければ、書く値は影と同じで、待つ書込みも無い (直前の復帰が dsb を済ませて
  // いる)。直前が U だった復帰は Region 2 が有効なので、必ず下の経路を通る。
  // Region 2 を先に見る (U → 特権で増えるのはこの 1 語の判定だけになる)。
  bool sync = true;
  if (ARCH::context_unprivileged(*context)) {
    // Dispatch activations always resume privileged.
    const uint32_t object = RefreshGrant ? thread.identity_object() : thread.entered_call_object();
    if constexpr (RefreshGrant) armv8m_refresh_resume_grant(*context, object, objects);
    ARCH::apply_grant_window(context->region_base, context->region_limit, core);
    uint32_t stack_limit = thread.stack_rlar;
    if (thread.call_stack.depth != 0) {
      const uintptr_t ceiling = ARCH::record_return_sp(thread.call_stack.top);
      const uintptr_t full_ceiling = (thread.stack_rlar & ~uintptr_t(31)) + 32;
      if ((ceiling & 31u) != 0 || ceiling > full_ceiling ||
          ceiling <= (thread.stack_rbar & ~uintptr_t(31)))
        KERNEL::BOARD::panic("invalid in-place stack ceiling");
      stack_limit = ARCH::shrink_stack_limit(thread.stack_rlar, ceiling);
    }
    ARCH::apply_stack_window(thread.stack_rbar, stack_limit, core);
    ARCH::switch_caller_protection(object, core);
  } else if (ARCH::s_programmed_region[core.index()][ARCH::REGION_STACK].rlar == 0 &&
             ARCH::s_programmed_region[core.index()][ARCH::GRANT_REGION_INDEX].rlar == 0 &&
             context->region_limit == 0) {
    sync = false;
  } else {
    ARCH::apply_grant_window(context->region_base, context->region_limit, core);
    ARCH::apply_stack_window(ARCH::PRIVILEGED_STACK_RBAR, ARCH::PRIVILEGED_STACK_RLAR, core);
  }
  // 入場・復帰で張った窓と、ここまでの貸与窓・stack 窓の書込みを、例外復帰の前に 1 度で待つ。
  if (sync)
    ARCH::mpu_sync(core);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
  if constexpr (Measure) svc_inline_cnt::end_mpu(core.index());
#endif
  return context;
}

} // namespace shizuku
#endif
