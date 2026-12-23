// ===========================================================================
//  スレッドと実行権 — 生成 / バトンパス / 時限つきの貸し出し (DESIGN §10)
// ===========================================================================
//  ★資源の貸し借りは 1 つの形しか使わない (DESIGN §10.1):
//      持つ者が貸す / 外側の値でクランプ / 積んで戻りで pop /
//      超過は超過した者にだけ当たる (系は死なない)
//    ここでは CPU 時間にそれを当てる。同じ形をメモリ・I/O にも後で当てる。
//  ★期限は quantum ではない。正常時は期限より十分早く返すので発火せず、その限り
//    「返さない限り処理は原子」という協調の性質は保たれる (§10.2)。期限は
//    「1 つの暴走が全系を凍らせない」ための安全網。
#if __has_include("shizuku/config.hpp")
#include "shizuku/kernel.hpp"
#endif
#include "shizuku/hot.hpp"
#include "shizuku/cost_probe.hpp"

#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
extern "C" void shizuku_selftest_fault_phase(uint32_t, uint32_t);
#endif
namespace shizuku {

namespace {
// in-place でない ARCH (RP2040) の、HAS_OBJECT_PROTECTION のときの戻り先の退避用レコード。
// in-place の構成 (RP2350 / C6 / C5) は記録を caller の stack に置くので .bss を一切消費しない:
// 配列は static inline メンバーで、使う (odr-use する) 特殊化 <false> の分しか確保されない。
// スレッド数は configs/kit.bzl の SHIZUKU_THREAD_COUNT (32) に整合させる。
template <bool IN_PLACE> struct thread_return_storage {
  static constexpr size_t kThreads = 32;
  static constexpr size_t kDepth = 34;
  alignas(8) static inline caller_return_record records[kThreads][kDepth] = {};
  static caller_return_record *get(size_t index) { return records[index]; }
};
template <> struct thread_return_storage<true> {
  static constexpr size_t kThreads = 0;
  static caller_return_record *get(size_t) { return nullptr; }
};
}

// 実装より前に使う (do_switch が grant_unwind を、grant_unwind が arm_timer を呼ぶ)
// ので、特殊化の宣言を先に置く。無いと暗黙の実体化が先に起きる。
template <> void KERNEL::grant_unwind(grant_end);
template <> void KERNEL::arm_timer();
template <> void KERNEL::grant_charge();
template <> void KERNEL::grant_charge_on(uint32_t);
template <> bool KERNEL::claim(uint32_t, kernel_error &);
template <> kernel_error KERNEL::do_grant(uint32_t, uint64_t);
template <> void KERNEL::set_recovery_thread(uint32_t);
template <> void KERNEL::set_thread_storage(void *, uintptr_t);
template <> void KERNEL::release(uint32_t);
template <> bool KERNEL::terminate_if_idle(uint32_t);
template <> KERNEL::spawn_result KERNEL::reserve_thread();
template <> void KERNEL::fault_dispatch(KERNEL::CONTEXT *);
template <> void KERNEL::debug_dispatch(KERNEL::CONTEXT *);
template <> void KERNEL::suspend(uint32_t);
template <> void KERNEL::resume(uint32_t);
template <> void KERNEL::arm_step(uint32_t);
template <> void KERNEL::consume_pending_step_slow(core_arg_t<ARCH>);
template <> void KERNEL::task_alarm_fired();
template <> void KERNEL::task_program_alarm(uint32_t);
template <> void KERNEL::task_unhold(uint32_t, uint32_t);
template <> void KERNEL::task_kicked();
template <> uint32_t KERNEL::irq_pop(uint32_t, uint32_t);
template <> void KERNEL::irq_push(uint32_t, uint32_t);
template <> void KERNEL::irq_fired(uint32_t);
template <> void KERNEL::irq_wait(KERNEL::FRAME &, uint32_t);
template <> kernel_error KERNEL::task_donate(uint32_t, uint32_t);
template <> bool KERNEL::task_end_donation(uint32_t);
template <> void KERNEL::task_set_donate(uint32_t, uint32_t, uint32_t);
template <> bool KERNEL::task_drop_donations(uint32_t, uint32_t);
template <> bool KERNEL::task_limit_ok(uint32_t, uint32_t) const;
template <> void KERNEL::receiver_restart(uint32_t, const KERNEL::task_queue &);
template <> void KERNEL::task_reschedule(uint32_t);
template <> void KERNEL::set_thread_ledger(uint32_t, KERNEL::call_ledger_entry *, uint32_t,
                                           uint32_t, uint32_t, uint32_t, uintptr_t, uint32_t);
// task のアラームと別コアへの知らせは、板が宣言すれば使う (weak の既定は置かない: LTO の像で
// 既定が呼ぶ側に畳み込まれ、板の実装が消えた)。
//   has_task_alarm()      : アラームの有無
//   task_alarm(deadline)  : time_us の時刻に撃つ (0 は取り消し)。撃ったら task_alarm_fired() を呼ぶ
//   task_kick(core)       : core に知らせる。受けたら task_kicked() を呼ぶ。無ければ次の PendSV まで遅れる
namespace {
// 割り込みを止めて固定する区間 (板が持てばそれ、無ければ arch)。
template <class B, class A> struct irq_guard {
  irq_guard() {
    if constexpr (requires { B::irq_save(); }) saved = B::irq_save();
    else if constexpr (requires { A::irq_save(); }) saved = A::irq_save();
  }
  ~irq_guard() {
    if constexpr (requires { B::irq_save(); }) B::irq_restore(saved);
    else if constexpr (requires { A::irq_save(); }) A::irq_restore(saved);
  }
  irq_guard(const irq_guard &) = delete;
  irq_guard &operator=(const irq_guard &) = delete;
  uint32_t saved = 0;
};
template <class B> bool board_has_task_alarm() {
  if constexpr (requires { B::has_task_alarm(); })
    return B::has_task_alarm();
  else
    return false;
}
template <class B> void board_task_alarm(uint64_t deadline_us) {
  if constexpr (requires { B::task_alarm(deadline_us); })
    B::task_alarm(deadline_us);
}
template <class B> void board_task_kick(uint32_t core) {
  if constexpr (requires { B::task_kick(core); })
    B::task_kick(core);
}
// ★明示特殊化の中の if constexpr は捨てられないので、板の口は依存テンプレートで呼ぶ。
template <class B> bool board_irq_attach(uint32_t irq) {
  if constexpr (requires { B::irq_attach(irq); }) return B::irq_attach(irq);
  else return false;
}
template <class B> void board_irq_detach(uint32_t irq) {
  if constexpr (requires { B::irq_detach(irq); }) B::irq_detach(irq);
}
template <class B> void board_irq_mask(uint32_t irq) {
  if constexpr (requires { B::irq_mask(irq); }) B::irq_mask(irq);
}
template <class B> void board_irq_unmask(uint32_t irq) {
  if constexpr (requires { B::irq_unmask(irq); }) B::irq_unmask(irq);
}
template <class B> void board_irq_clear_pending(uint32_t irq) {
  if constexpr (requires { B::irq_clear_pending(irq); }) B::irq_clear_pending(irq);
}
} // namespace

// ---- 貸してもらった記憶をスレッド表として据える ----------------------------
// ★所有はオブジェクトランド、保護はここで検査する。カーネルの簿記が非特権から
//   届く場所にあると、非特権オブジェクトが他スレッドの文脈を書き換えられてしまう —
//   「気をつける」では守れないので、組み立ての時点で弾く。
template <> void KERNEL::set_thread_storage(void *memory, uintptr_t bytes) {
  const uintptr_t base = (uintptr_t)memory;
  if (base >= BOARD::unprivileged_floor())
    BOARD::panic("thread storage must be out of reach of unprivileged objects");
  m_threads = (thread_record *)base;
  m_thread_count = (uint32_t)(bytes / thread_record_bytes());
  if (m_thread_count >= 0xffffu)
    BOARD::panic("thread storage too large"); // 貸し出しの記録は番号 + 1 を 16 bit で持つ
  if (m_thread_count == 0)
    BOARD::panic("thread storage too small");
  for (uint32_t index = 0; index < m_thread_count; ++index) {
    m_threads[index].thread = THREAD{};
    m_threads[index].context = CONTEXT{};
    m_threads[index].thread.context = &m_threads[index].context;
    if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
      using returns = thread_return_storage<THREAD::IN_PLACE>;
      if (index < returns::kThreads) {
        m_threads[index].thread.return_records = returns::get(index);
      }
    }
  }
  // 貸し出しの記録の表はスレッド表の後ろ (thread_record_bytes がこの分を含む)。
  m_lend = (lend_record *)(base + (uintptr_t)m_thread_count * sizeof(thread_record));
  for (uint32_t index = 0; index < m_thread_count; ++index)
    m_lend[index] = lend_record{};
  for (uint32_t core = 0; core < CORE_COUNT; ++core) {
    for (uint32_t priority = 0; priority < TASK_COUNT; ++priority) {
      m_tasks[core][priority] = task_state{};
      m_task_request[core][priority].wake = 0;
      m_task_request[core][priority].wait = 0;
      m_task_request[core][priority].until_us = 0;
      m_task_request[core][priority].unhold = 0;
    }
    m_alarm[core] = 0;
    for (uint32_t priority = 0; priority < TASK_COUNT; ++priority)
      m_queue[core][priority] = {(uint8_t)SOURCE_NONE, (uint8_t)SOURCE_NONE,
                                 (uint8_t)SOURCE_NONE, 0, 0, 0, 0};
    for (uint32_t index = 0; index < SOURCE_COUNT; ++index)
      m_sources[core][index] = irq_source{};
    for (uint32_t irq = 0; irq < (IRQ_COUNT ? IRQ_COUNT : 1); ++irq)
      m_irq_map[core][irq] = 0;
    m_donor[core] = 0;
    m_donations[core] = 0;
    m_tasks[core][0].flags = TASK_CREATED | TASK_READY;
    m_priority[core] = 0;
    m_task_requests[core] = 0;
    m_switch_pending[core] = false;
  }

  // 現在のスレッドのキャッシュを新しい表に張り直す (m_current は init で 0)。
  for (uint32_t core = 0; core < CORE_COUNT; ++core)
    m_current_thread[core] = m_current[core] < m_thread_count ? &m_threads[m_current[core]].thread
                                                                : &m_threads[0].thread;
}

template <> void KERNEL::set_thread_ledger(
    uint32_t id, KERNEL::call_ledger_entry *memory, uint32_t capacity,
    uint32_t object, uint32_t kind, uint32_t handler_object,
    uintptr_t handler_entry, uint32_t object_generation) {
  if (id >= m_thread_count || memory == nullptr || capacity == 0 ||
      (uintptr_t)memory >= BOARD::unprivileged_floor())
    BOARD::panic("call ledger must be privileged memory");
  // 入場の検査 (enter_in_place) はこの 2 つを前提に 16 bit の unwind_floor と台帳なしを調べない:
  //   capacity <= UINT16_MAX、台帳なし (ledger == nullptr) のとき capacity == 0。
  if (capacity > UINT16_MAX)
    BOARD::panic("call ledger capacity exceeds 16-bit depth");
  THREAD &thread = m_threads[id].thread;
  if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
    using returns = thread_return_storage<THREAD::IN_PLACE>;
    if (id < returns::kThreads) {
      thread.return_records = returns::get(id);
    }
  }
  thread.ledger = memory;
  thread.ledger_capacity = capacity;
  thread.call_stack = {};
  thread.reset_windows();
  thread.base_object = object;
  thread.call_stack.base_object_generation = object_generation;
  thread.base_kind = kind;
  thread.base_handler_object = handler_object;
  thread.base_handler_entry = handler_entry;
  thread.native_route = is_native_activation(kind, object, handler_object, handler_entry);
}

// ---- スレッドの生成 (スレッドモードから呼ぶ C++ API。syscall ではない) ------
template <>
KERNEL::spawn_result KERNEL::spawn(const KERNEL::spawn_request &request) {
  if (request.stack_base == 0 || request.stack_bytes < 256)
    return {kernel_error::NO_MEMORY, 0};
  // 窓で表せない stack の非特権スレッドは作らない (黙って窓なし = stack に触れない状態にしない)。
  if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
    if ((request.protection & PROTECTION_UNPRIVILEGED) != 0 &&
        ARCH::encode_stack_window(request.stack_base, request.stack_base + request.stack_bytes).rlar == 0)
      return {kernel_error::BAD_REQUEST, 0};
  }
  if (!ARCH::region_range_representable(request.region_base, request.region_limit))
    return {kernel_error::BAD_REQUEST, 0};
  // ★「空いているか見てから作る」は 2 コアで TOCTOU になる。CAS で枠を予約してから
  //   中身を書く (参照実装はここで二重初期化検査に引っかかり panic していた = I-9 違反)。
  uint32_t index = m_thread_count;
  for (uint32_t candidate = 1; candidate < m_thread_count; ++candidate) {
    if (ARCH::cas32(&m_threads[candidate].thread.state,
                    (uint32_t)THREAD::state_t::UNINITIALIZED,
                    (uint32_t)THREAD::state_t::RESERVED)) {
      index = candidate;
      break;
    }
  }
  if (index == m_thread_count)
    return {kernel_error::NO_THREAD, 0};

  THREAD &thread = m_threads[index].thread;
  thread.context = &m_threads[index].context;
  *thread.context = CONTEXT{};
  thread.call_stack = {};
  if (request.ledger == nullptr || request.ledger_capacity == 0)
    BOARD::panic("spawn without call ledger");
  set_thread_ledger(index, request.ledger,
                    request.ledger_capacity, request.object_id, request.kind,
                    request.parent_handler_object, request.parent_handler_entry,
                    request.object_generation);
  // ★既定は**全コア**。core0 固定を既定にすると「渡す機構が効いている」ことを
  //   確かめられない (決めた通りに動いただけになる)。固定したい相手は明示する。
  thread.affinity = request.affinity == 0
                        ? (uint32_t)((1u << CORE_COUNT) - 1u)
                        : request.affinity;
  ARCH::stack_limit_set(*thread.context,
                        (request.stack_base + 7) & ~(uintptr_t)7);
  // thread が実際に走る stack 領域 (M でも U でも同じ)。U callee の窓はこの中の caller SP の下から切り出す。
  // 窓機構を持たない arch (ARM など) では何もしない。
  thread.set_stack_bounds(request.stack_base, request.stack_base + request.stack_bytes);
  if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
    const auto stack_win = ARCH::encode_stack_window(request.stack_base, request.stack_base + request.stack_bytes);
    thread.stack_rbar = stack_win.rbar;
    thread.stack_rlar = stack_win.rlar;
  }
  ARCH::set_priv(*thread.context,
                 (request.protection & PROTECTION_UNPRIVILEGED) == 0);
  ARCH::set_region_window(*thread.context, request.region_base,
                          request.region_limit);
  // 最初の 1 回は「例外から復帰してきた」ように見せかける必要があるので、
  // 例外フレームを自分で組み立てる。戻り口は普通の呼び出しと同じ 1 本
  // (スレッドの入口が return したときは戻り先が無いので、受け取ったカーネル
  //  オブジェクトが終了させる)。
  ARCH::prepare_thread_entry(*thread.context,
                             request.stack_base + request.stack_bytes,
                             request.entry_pc, ARCH::return_stub(),
                             request.argument);
  // ★READY は最後に release で公開する。ここまでの初期化が全部見えてから他コアが
  //   claim できるようにするため (先に公開すると途中初期化のまま走り出せる)。
  // parked は誰にも拾われない状態で置く (task の根にする受付)。
  ARCH::store_release32(&thread.state, (uint32_t)(request.parked ? THREAD::state_t::PREEMPTED
                                                                 : THREAD::state_t::READY));
  return {kernel_error::OK, index};
}

// 走らせずに枠だけ取る。★spawn と同じ CAS で取るので、他コアと競っても二重取りに
//   ならない。採用する側が RUNNING にするまで RESERVED のまま = 誰にも拾われない。
template <> KERNEL::spawn_result KERNEL::reserve_thread() {
  for (uint32_t candidate = 1; candidate < m_thread_count; ++candidate) {
    if (ARCH::cas32(&m_threads[candidate].thread.state,
                    (uint32_t)THREAD::state_t::UNINITIALIZED,
                    (uint32_t)THREAD::state_t::RESERVED)) {
      m_threads[candidate].thread.context = &m_threads[candidate].context;
      return {kernel_error::OK, candidate};
    }
  }
  return {kernel_error::NO_THREAD, 0};
}

template <> void KERNEL::terminate(uint32_t thread) {
  if (thread >= m_thread_count)
    return;
  ARCH::store_release32(&m_threads[thread].thread.state,
                        (uint32_t)THREAD::state_t::TERMINATED);
}

// ★READY からのみ終了させる。**「他人を終わらせてよい唯一の瞬間」を CAS で
//   取る**ための口 (D55)。状態を見てから書く形にすると、見た直後に他コアが
//   claim して走り出せる (見る/書くの間が空く) ので、判定と確定を 1 命令に
//   畳んでいる。
// ★READY を選ぶ理由: do_switch は**文脈の退避が済んでから** READY を書き、
//   m_current は既に別の相手へ移っている。つまりこの系で READY は
//   「どのコアもこの足場を使っていない」と同義。RUNNING (他コアが走行中)、
//   WAIT_GRANT (貸し手として巻き取り待ち)、SUSPENDED (デバッガが止めている)
//   のどれからも取らない。
template <> bool KERNEL::terminate_if_idle(uint32_t thread) {
  if (thread >= m_thread_count || thread == 0)
    return false;
  return ARCH::cas32(&m_threads[thread].thread.state,
                     (uint32_t)THREAD::state_t::READY,
                     (uint32_t)THREAD::state_t::TERMINATED);
}

// 枠を返す。記憶そのものを返すのは貸し主 (オブジェクトランド) の仕事で、
// ここは「もう誰も使っていない」ことにするだけ。
template <> void KERNEL::release(uint32_t thread) {
  if (thread >= m_thread_count || thread == 0)
    return;
  if (m_threads[thread].thread.state !=
      (uint32_t)THREAD::state_t::TERMINATED)
    return;
  // ★状態を空きへ戻す**前に**世代を進める。逆順にすると、空きを見た他コアが
  //   枠を取ってから世代が動くことになり、新しい住人の世代が一瞬古いままになる。
  m_threads[thread].thread.generation++;
  m_threads[thread].thread.ledger = nullptr;
  m_threads[thread].thread.ledger_capacity = 0;
  m_threads[thread].thread.call_stack = {};
  m_threads[thread].thread.native_route = false;
  // 貸して待っている段の記録は鎖の一部なので消さない (巻き取りが読む)。
  if ((m_lend[thread].flags & LEND_LENT) == 0)
    m_lend[thread] = lend_record{};
  ARCH::store_release32(&m_threads[thread].thread.state,
                        (uint32_t)THREAD::state_t::UNINITIALIZED);
}

// ---- 実行権の受け渡し -------------------------------------------------------
// READY → RUNNING を CAS で取る。これが「2 コアが同じ文脈を走らせない」根。
template <> SHIZUKU_SVC_RAM bool KERNEL::claim(uint32_t thread, kernel_error &error) {
  if (thread >= m_thread_count) {
    error = kernel_error::NOT_READY;
    return false;
  }
  if ((m_threads[thread].thread.affinity & (1u << BOARD::core_num())) == 0) {
    error = kernel_error::BAD_AFFINITY;
    return false;
  }
  if (!ARCH::cas32(&m_threads[thread].thread.state, (uint32_t)THREAD::state_t::READY,
                   (uint32_t)THREAD::state_t::RUNNING)) {
    error = kernel_error::NOT_READY;
    return false;
  }
  // ★owner は claim の CAS の**後**で置く。前に置くと、CAS に負けたコアが他コアの鎖のスレッドの
  //   owner を上書きする。CAS と owner の間に見えるのは「RUNNING で owner = 0」だけで、resume は
  //   SUSPENDED しか動かさないので、この隙で READY が作られることは無い。
  const uint32_t core = BOARD::core_num();
  __atomic_store_n(&m_lend[thread].owner, owner_code(core, m_priority[core]), __ATOMIC_RELEASE);
  return true;
}

// SWITCH = GRANT(target, 無制限)。自分が持っている CPU 予算の全部を渡す: 外側に貸し手が
// 居て期限があればその残りが (do_grant が外側の残りでクランプする)、起点のスレッドや
// kernel object のように予算が無制限なら無制限で渡る。渡した側は WAIT_GRANT で待ち、
// 借り手の YIELD (grant_unwind) か期限切れで戻ってくる。
// ★以前の「借り手が撃つと対象を無視して貸し手へ返す」「起点が撃つと READY に戻るだけの
//   バトン渡し」は無くなった。借り手の SWITCH(C) は C への又貸し (A→B→C) になる。
//   貸し手へ返したいときは SWITCH(貸し手) か YIELD。
template <> SHIZUKU_SVC_RAM kernel_error KERNEL::do_switch(uint32_t target) {
  return do_grant(target, GRANT_UNLIMITED);
}

template <>
SHIZUKU_SVC_RAM kernel_error KERNEL::do_grant(uint32_t target, uint64_t cycles) {
  const uint32_t core = BOARD::core_num();
  const uint32_t current = m_current[core];
  if (target == current)
    return kernel_error::OK; // 自分へ貸すのは何もしないのと同じ
  task_state &task = current_task(core);
  const uint8_t owner = owner_code(core, m_priority[core]);
  // ★祖先へ貸す = そこまで返す。祖先 (この鎖の貸し手) を指した貸付け (A → B → A など) は、祖先まで
  //   返却して終わる。新しい段は積まず、渡した量は使わない。途中の貸し手には YIELDED が返る。
  //   返した先の祖先が自分の持ち時間も使い切っていれば、巻き取りの通常の規則で更に外へ EXPIRED が
  //   連鎖する (grant_unwind の中)。ここで止めるのは「祖先の段を外したら」であって「走るのが祖先に
  //   なったら」ではない — 後者だと連鎖で祖先を通り越したあと、時間の残る段まで全部戻してしまう。
  //   祖先かどうかは owner と LENT で分かる (探索しない)。
  if (target < m_thread_count && m_lend[target].owner == owner &&
      (m_lend[target].flags & LEND_LENT) != 0) {
    do
      grant_unwind(grant_end::YIELDED);
    while ((m_lend[target].flags & LEND_LENT) != 0);
    return kernel_error::OK;
  }
  // ★外側の残りを読む前に、今の刻みで使ったぶんを時計へ足す。足さずに読むと
  //   「外側はまだ丸ごと残っている」ことになり、又貸しで実質延長できてしまう。
  grant_charge();
  // ★期限は外側の残りで丸める (I-7)。借りたものを又貸しで延長できない。
  bool limited = false;
  uint32_t left = 0;
  if (task.lender != 0) {
    const lend_record &outer = m_lend[task.lender - 1u];
    if ((outer.flags & LEND_HAS_DEADLINE) != 0) {
      const int32_t rest = (int32_t)(outer.deadline - task.used);
      limited = true;
      left = rest > 0 ? (uint32_t)rest : 0u;
    }
  }
  if (cycles != GRANT_UNLIMITED) {
    const uint32_t asked =
        cycles > MAX_LEND_CYCLES ? MAX_LEND_CYCLES : (uint32_t)cycles;
    if (!limited || asked < left)
      left = asked;
    limited = true;
  }
  // ★タイマが正直に数えられる最小を下回るなら**貸さずに断る**。装填には下限が
  //   あり (装填直後の発火は取りこぼす)、下限へ丸め上げて貸すと借り手は
  //   **貸された以上に走れる** — 外側でクランプしている意味が消える。
  //   ★claim より前に判定する。先に claim すると、断るときに相手を READY へ
  //     戻す後始末が要る (戻し忘れると走れるスレッドが黙って消える)。
  if (limited && left < ARCH::TIMER_MIN_CYCLES)
    return kernel_error::GRANT_TOO_SMALL;
  kernel_error error = kernel_error::OK;
  if (!claim(target, error))
    return error;
  lend_record &mine = m_lend[current];
  mine.outer = task.lender;
  mine.deadline = task.used + left;
  mine.flags = (uint8_t)(LEND_LENT | (limited ? LEND_HAS_DEADLINE : 0u));
  __atomic_store_n(&mine.owner, owner, __ATOMIC_RELEASE);
  task.lender = (uint16_t)(current + 1u);
  // 貸し手は WAIT_GRANT。READY ではないので他コアに拾われず、復帰はこのコアの
  // 巻き取り経路 (期限 or 早期復帰) だけになる。
  m_threads[current].thread.set_state(THREAD::state_t::WAIT_GRANT);
  set_current(core, target);
  arm_timer();
  return kernel_error::OK;
}

// 貸した実行権を巻き取る。期限切れ (EXPIRED) と早期復帰 (YIELDED) の共通経路。
// 1 段戻し、戻った先の持ち時間も尽きていれば続けて戻す (同じ期限の段が重なれば、その段数ぶん回る)。
template <> SHIZUKU_SVC_RAM void KERNEL::grant_unwind(grant_end reason) {
  const uint32_t core = BOARD::core_num();
  task_state &task = current_task(core);
  if (task.lender == 0)
    return;
  grant_charge(); // 巻き取る前に、今の刻みで使ったぶんを時計へ足す
  // ★再帰にしない: 段数の上限はスレッド数まで伸びるので、例外スタックが段数に比例してはいけない。
  while (true) {
    const uint32_t borrower = m_current[core];
    const uint32_t lender = task.lender - 1u;
    lend_record &record = m_lend[lender];
    // 終わる途中 (terminate の後、返す前) で期限が来た借り手は、返したのと同じに扱う。
    if (m_threads[borrower].thread.is_state(THREAD::state_t::TERMINATED))
      reason = grant_end::YIELDED;
    // 見送りで時計を巻き戻していた段を外すときは、時計をその段の期限 (= 使い切り) へ戻す。
    if ((record.flags & LEND_GRACE) != 0)
      task.used = record.deadline;
    task.lender = record.outer;
    record.flags = 0;
    // 貸し手が待っていた syscall の戻り値を書く (a0 は貸した時点で OK 済み)。
    ARCH::set_result(*m_threads[lender].thread.context->sp, (uintptr_t)kernel_error::OK,
                     (uintptr_t)reason);
    // ★★貸し手が**止められている**なら RUNNING へ戻さない (D54)。戻すと
    //   デバッガの停止が無かったことになる (「止めたのに走り続ける」の経路の
    //   1 つがこれだった)。状態を残しておけば、次に schedule() が候補を選ぶとき
    //   READY でないので拾われない。貸し手の owner は残す (ここで走り出すので、
    //   resume が READY にしてはいけない)。
    // ★current を移してから状態を読む (別コアの resume は状態を書いてから current を読み直す)。
    set_current(core, lender);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (!m_threads[lender].thread.is_state(THREAD::state_t::SUSPENDED)) {
      m_threads[lender].thread.set_state(THREAD::state_t::RUNNING);
    } else if (m_priority[core] != 0) {
      // 高い task の貸し手が止められていた: task ごと止まりにして、下の task へ譲る。
      // (優先度 0 は下が無いので、今までどおりそのまま走る。)
      task.flags = (uint8_t)(task.flags | TASK_HELD);
      ARCH::pend_context_switch();
    }
    // 借り手を返す。走り終えていたらそのまま (終了させたスレッドを生き返らせない)。
    // ★順序: m_current を移す → owner を消す (release) → READY を release で公開する。
    //   別コアが READY を claim した時点で owner = 0 と新しい m_current が見えているので、claim 側が
    //   置く owner をここの 0 が後から潰すことは無い。resume は owner = 0 を見たら READY にしてよい。
    //   WAIT_GRANT の借り手は、別コアの resume が古い m_current を読んで置いたもの (走っていた
    //   スレッドは貸していない) なので、同じく READY にする。
    __atomic_store_n(&m_lend[borrower].owner, (uint8_t)0, __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // 同じく、owner を書いてから状態を読む
    if (m_threads[borrower].thread.is_state(THREAD::state_t::RUNNING) ||
        m_threads[borrower].thread.is_state(THREAD::state_t::WAIT_GRANT))
      ARCH::store_release32(&m_threads[borrower].thread.state,
                            (uint32_t)THREAD::state_t::READY);
    // 外側へ張り替える (空なら止める。使い切っていれば続けてもう一段巻き取る)。
    if (task.lender == 0) {
      ARCH::timer_cancel();
      m_armed[core] = 0;
      return;
    }
    if (!deadline_passed(m_lend[task.lender - 1u], task.used))
      break;
    reason = grant_end::EXPIRED;
  }
  arm_timer();
}

// 今の刻みで使ったぶんを task 時計へ足す (段数に依らない)。
// ★何度呼んでも壊れない: 足したあと m_armed を「まだ足していない残り」に
//   更新するので、続けて呼べば 2 回目は 0 を足す。
template <> SHIZUKU_SVC_RAM void KERNEL::grant_charge() {
  grant_charge_on(BOARD::core_num());
}

template <> SHIZUKU_SVC_RAM void KERNEL::grant_charge_on(uint32_t core) {
  // ★PendSV からも呼ばれるので SysTick (timer_expired) を塞ぐ。残りを読んでから m_armed を書くまでに
  //   入られると、同じ刻みを 2 度引くか、引いた分を戻してしまう。
  irq_guard<BOARD, ARCH> guard;
  task_state &task = current_task(core);
  if (m_armed[core] == 0)
    return;
  bool wrapped = false;
  const uint32_t left = ARCH::timer_remaining(wrapped);
  // 折り返していた = 刻みは撃ち切った。多めに数える側へ倒す (少なく数えると
  // 貸した実行権が予定より長く握られる)。
  const uint32_t ran = (wrapped || left == 0) ? m_armed[core] : m_armed[core] - left;
  task.used += ran;
  task_state &payer = m_tasks[core][m_donor[core]];
  if (payer.cap != 0)
    payer.left -= (int32_t)ran;
  m_armed[core] = wrapped ? 0 : left;
}

// 一番内側の残りをタイマへ装填する。★換算が要らない — 期限もタイマもクロックで
// 数えているので、そのまま載る。µs で持っていたときは装填のたびに clk_sys で
// 割り戻していて、その clk_sys が変わらない保証は無かった。
template <> SHIZUKU_SVC_RAM void KERNEL::arm_timer() {
  // ★m_armed を書いてからタイマを動かすまでに前の刻みの SysTick が入ると、新しい刻みを丸ごと引く。
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  const task_state &task = current_task(core);
  bool wanted = false;
  uint32_t chunk = 0xffffffffu;
  if (task.lender != 0 && (m_lend[task.lender - 1u].flags & LEND_HAS_DEADLINE) != 0) {
    const int32_t rest = (int32_t)(m_lend[task.lender - 1u].deadline - task.used);
    chunk = rest > 0 ? (uint32_t)rest : 0u;
    wanted = true;
  }
  const task_state &payer = m_tasks[core][m_donor[core]];
  if (payer.cap != 0) {
    const uint32_t left = payer.left > 0 ? (uint32_t)payer.left : 0u;
    if (left < chunk)
      chunk = left;
    wanted = true;
  }
  if (m_switch_pending[core]) {
    // 見送った乗り換えの見直し (錠を放す所の起票が本線で、これは保険)。
    if (!wanted || chunk == 0 || chunk > GRANT_RETRY_CYCLES)
      chunk = GRANT_RETRY_CYCLES;
    wanted = true;
  }
  if (!wanted) {
    // 貸し出し無し、または期限なし (SWITCH)。取り上げる相手が居ないのでタイマは要らない。
    ARCH::timer_cancel();
    m_armed[core] = 0;
    return;
  }
  // タイマは幅が有限なので、長い貸しは刻んで継ぎ足す (期限自体は変わらない)。
  if (chunk > ARCH::TIMER_MAX_CYCLES)
    chunk = ARCH::TIMER_MAX_CYCLES;
  // 装填直後に発火する設定は取りこぼすので下限がある。残りがこれ未満のときは
  // わずかに超過して返ることになる (下限ぶんの誤差は仕様として飲む)。
  if (chunk < ARCH::TIMER_MIN_CYCLES)
    chunk = ARCH::TIMER_MIN_CYCLES;
  m_armed[core] = chunk;
  ARCH::timer_oneshot(chunk);
}

template <> kernel_error KERNEL::task_create(uint32_t priority, uint32_t thread) {
  irq_guard<BOARD, ARCH> guard; // コアを固定し、PendSV に途中の task を見せない
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT || thread >= m_thread_count ||
      (m_tasks[core][priority].flags & TASK_CREATED) != 0)
    return kernel_error::BAD_REQUEST;
  if ((m_threads[thread].thread.affinity & (1u << core)) == 0)
    return kernel_error::BAD_AFFINITY;
  if (!ARCH::cas32(&m_threads[thread].thread.state, (uint32_t)THREAD::state_t::READY,
                   (uint32_t)THREAD::state_t::PREEMPTED) &&
      !(m_threads[thread].thread.is_state(THREAD::state_t::PREEMPTED) &&
        m_lend[thread].owner == 0)) // spawn_request::parked で置いたもの
    return kernel_error::NOT_READY;
  __atomic_store_n(&m_lend[thread].owner, owner_code(core, priority), __ATOMIC_RELEASE);
  task_state &task = m_tasks[core][priority];
  task = task_state{};
  task.running = (uint16_t)thread;
  // 並び (head / tail) は残す: 前の task の源が並んでいれば、そのまま取り出される。
  m_queue[core][priority].current = (uint8_t)SOURCE_NONE;
  task_set_donate(core, priority, 0);
  m_queue[core][priority].entry = 0;
  __atomic_thread_fence(__ATOMIC_RELEASE); // 中身を書いてから作成済みにする
  task.flags = TASK_CREATED;
  return kernel_error::OK;
}

template <> kernel_error KERNEL::task_ready(uint32_t priority) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT ||
      (m_tasks[core][priority].flags & TASK_CREATED) == 0)
    return kernel_error::BAD_REQUEST;
  m_task_request[core][priority].wake = 1;
  __atomic_thread_fence(__ATOMIC_RELEASE); // 個別の旗 → まとめの旗 (取る側は逆順に見る)
  m_task_requests[core] = 1;
  ARCH::pend_context_switch();
  return kernel_error::OK;
}

template <> void KERNEL::task_unhold(uint32_t core, uint32_t priority) {
  m_task_request[core][priority].unhold = 1;
  __atomic_thread_fence(__ATOMIC_SEQ_CST); // 状態語 → 個別の旗 → まとめの旗
  m_task_requests[core] = 1;
  if (core == BOARD::core_num())
    ARCH::pend_context_switch();
  else
    board_task_kick<BOARD>(core);
}
extern "C" void shizuku_kernel_task_kicked() { kernel_instance.task_kicked(); }
template <> void KERNEL::task_kicked() {
  if (m_task_requests[BOARD::core_num()] != 0)
    ARCH::pend_context_switch();
}

template <> void KERNEL::task_take_requests(uint32_t core) {
  if (m_task_requests[core] == 0)
    return;
  // ★先に消してから調べる: この後に立った依頼は、立てた側の起票でもう一度来る。
  m_task_requests[core] = 0;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  for (uint32_t priority = 1; priority < TASK_COUNT; ++priority)
    if ((m_tasks[core][priority].flags & TASK_IN_WAIT) != 0 &&
        m_queue[core][priority].head != SOURCE_NONE)
      m_tasks[core][priority].flags = (uint8_t)(m_tasks[core][priority].flags | TASK_READY);
  for (uint32_t priority = 1; priority < TASK_COUNT; ++priority) {
    task_state &task = m_tasks[core][priority];
    task_request &request = m_task_request[core][priority];
    // 待ち → 起こし の順に処理する (同じ回に両方あれば走れる状態が残る)。
    if (request.wait != 0) {
      request.wait = 0;
      if ((task.flags & TASK_WAKE_PENDING) != 0)
        task.flags = (uint8_t)(task.flags & ~TASK_WAKE_PENDING);
      else {
        task.flags = (uint8_t)(task.flags & ~TASK_READY);
        task.wake_us = request.until_us;
      }
    }
    if (request.wake != 0) {
      request.wake = 0;
      if ((task.flags & TASK_CREATED) == 0)
        continue;
      task.wake_us = 0;
      // 止まっている task への起こしは ready にするだけで、止まりは解かない。
      if ((task.flags & (TASK_HELD | TASK_READY)) == TASK_READY)
        task.flags = (uint8_t)(task.flags | TASK_WAKE_PENDING);
      task.flags = (uint8_t)(task.flags | TASK_READY);
    }
    // 起こしの後に解く (同じ回の起こしが「止まっていた間の分」のまま扱われるように)。
    if (request.unhold != 0) {
      request.unhold = 0;
      task.flags = (uint8_t)(task.flags & ~TASK_HELD);
    }
  }
}

// ★ARMv6-M には CLZ が無い。高々 7 回の比較で選ぶ (段数にもスレッド数にも依らない)。
template <> uint32_t KERNEL::task_select(uint32_t core) const {
  for (uint32_t priority = TASK_COUNT - 1; priority != 0; --priority)
    if ((m_tasks[core][priority].flags & (TASK_CREATED | TASK_READY | TASK_HELD)) ==
            (TASK_CREATED | TASK_READY) &&
        !task_throttled(m_tasks[core][priority]))
      return priority;
  return 0;
}

template <> void KERNEL::task_switch(uint32_t core, uint32_t priority) {
  // 時計を締めてタイマを止める。降りる task の鎖・期限・時計はこのまま (内側の期限も進まない)。
  grant_charge_on(core);
  ARCH::timer_cancel();
  m_armed[core] = 0;
  task_state &from = current_task(core);
  const uint32_t outgoing = m_current[core];
  from.running = (uint16_t)outgoing;
  THREAD &out = m_threads[outgoing].thread;
  if (out.is_state(THREAD::state_t::RUNNING))
    ARCH::store_release32(&out.state, (uint32_t)THREAD::state_t::PREEMPTED);
  task_state &to = m_tasks[core][priority];
  const uint32_t incoming = to.running;
  m_priority[core] = (uint8_t)priority;
  set_current(core, incoming);
  __atomic_thread_fence(__ATOMIC_SEQ_CST); // current を移してから状態を読む (resume と対)
  if (m_threads[incoming].thread.is_state(THREAD::state_t::PREEMPTED))
    m_threads[incoming].thread.set_state(THREAD::state_t::RUNNING);
}

template <> void KERNEL::task_reschedule(uint32_t core) {
  while (true) {
    const uint32_t chosen = task_select(core);
    uint32_t next = chosen;
    // 代理実行: donate をたどる (高々 TASK_COUNT 段)。相手が走れないなら代理を解き、頼んだ側が
    // 走って取り直す。
    if (m_donations[core] != 0) {
      for (uint32_t depth = 0; depth < TASK_COUNT && m_queue[core][next].donate != 0; ++depth) {
        const uint32_t to = m_queue[core][next].donate - 1u;
        const uint8_t flags = m_tasks[core][to].flags;
        if ((flags & (TASK_CREATED | TASK_READY | TASK_HELD)) != (TASK_CREATED | TASK_READY)) {
          task_set_donate(core, next, 0);
          break;
        }
        next = to;
      }
    }
    if (next != m_priority[core]) {
      task_state &task = m_tasks[core][next];
      // 降りている間に running が止められていた / 終わらされた task は載せない。
      const auto &thread = m_threads[task.running].thread;
      if (next != 0 && thread.is_state(THREAD::state_t::SUSPENDED)) {
        task.flags = (uint8_t)(task.flags | TASK_HELD);
        continue;
      }
      // 根が終わっていた task は載せずに廃止する。
      const bool finished = thread.is_state(THREAD::state_t::TERMINATED);
      if (next != 0 && task.lender == 0 && finished) {
        task.flags = 0;
        __atomic_store_n(&m_lend[task.running].owner, (uint8_t)0, __ATOMIC_RELEASE);
        task_drop_donations(core, next);
        continue;
      }
      task_switch(core, next);
      // 終わる途中で降りていた借り手は走らせず、貸し手へ返す。
      // (貸し手の居ない優先度 0 は、次の相手を選ぶところまで本人が走る。)
      if (finished && task.lender != 0)
        grant_unwind(grant_end::YIELDED);
    } else {
      grant_charge_on(core); // 上限を引く側が変わる前に締める
    }
    m_donor[core] = (uint8_t)chosen;
    // 待っていた受付を載せた: 一番古い源を 1 件、WAIT_IRQ の戻り値に書く。
    task_state &task = current_task(core);
    if (next != 0 && (task.flags & TASK_IN_WAIT) != 0 && task.lender == 0) {
      const uint32_t index = irq_pop(core, next);
      if (index == SOURCE_NONE) {
        task.flags = (uint8_t)(task.flags & ~TASK_READY);
        continue;
      }
      task.flags = (uint8_t)(task.flags & ~TASK_IN_WAIT);
      ARCH::set_result(*m_threads[m_current[core]].context.sp, (uintptr_t)kernel_error::OK,
                       (uintptr_t)(core * SOURCE_COUNT + index));
    }
    break;
  }
  arm_timer();
  task_program_alarm(core);
}

// ---- 割り込みと NOTIFY の源 (段 4) -------------------------------------------
extern "C" void shizuku_kernel_irq_fired(uint32_t irq) { kernel_instance.irq_fired(irq); }

template <> kernel_error KERNEL::task_receiver(uint32_t priority, uintptr_t entry,
                                               uintptr_t stack_base, uintptr_t stack_bytes) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT ||
      (m_tasks[core][priority].flags & TASK_CREATED) == 0 || entry == 0)
    return kernel_error::BAD_REQUEST;
  task_queue &queue = m_queue[core][priority];
  queue.entry = entry;
  queue.stack_base = stack_base;
  queue.stack_top = stack_base + stack_bytes;
  return kernel_error::OK;
}

template <> uint32_t KERNEL::task_kind(uint32_t priority) const {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority >= TASK_COUNT || (m_tasks[core][priority].flags & TASK_CREATED) == 0)
    return 0;
  return m_queue[core][priority].entry != 0 ? 2u : 1u;
}

template <> void KERNEL::receiver_restart(uint32_t index, const task_queue &queue) {
  THREAD &thread = m_threads[index].thread;
  set_thread_ledger(index, thread.ledger, thread.ledger_capacity, thread.base_object,
                    thread.base_kind, thread.base_handler_object, thread.base_handler_entry,
                    thread.call_stack.base_object_generation);
  *thread.context = CONTEXT{};
  ARCH::stack_limit_set(*thread.context, (queue.stack_base + 7) & ~(uintptr_t)7);
  ARCH::set_priv(*thread.context, true);
  ARCH::set_region_window(*thread.context, 0, 0);
  ARCH::prepare_thread_entry(*thread.context, queue.stack_top, queue.entry,
                             ARCH::return_stub(), 0);
  thread.set_state(THREAD::state_t::PREEMPTED);
}

template <> uint32_t KERNEL::pin_current() {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  THREAD &thread = m_threads[m_current[core]].thread;
  const uint32_t previous = thread.affinity;
  thread.affinity = 1u << core;
  return previous;
}
template <> void KERNEL::unpin_current(uint32_t affinity) {
  irq_guard<BOARD, ARCH> guard;
  m_threads[m_current[BOARD::core_num()]].thread.affinity = affinity;
}

template <> int KERNEL::irq_register(uint32_t irq, uint32_t owner, uint32_t priority, bool edge) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT ||
      (m_tasks[core][priority].flags & TASK_CREATED) == 0)
    return -1;
  uint32_t index = 0;
  while (index < SOURCE_COUNT && m_sources[core][index].flags != 0)
    ++index;
  if (index == SOURCE_COUNT)
    return -1;
  if (irq != IRQ_NONE &&
      (irq >= IRQ_COUNT || m_irq_map[core][irq] != 0 || !board_irq_attach<BOARD>(irq)))
    return -1;
  m_sources[core][index] = {(uint16_t)owner, (uint8_t)priority, (uint8_t)irq,
                            (uint8_t)(SOURCE_USED | (edge ? SOURCE_EDGE : 0u)),
                            (uint8_t)SOURCE_NONE};
  if (irq != IRQ_NONE) {
    m_irq_map[core][irq] = (uint8_t)(index + 1u);
    board_irq_unmask<BOARD>(irq);
  }
  return (int)(core * SOURCE_COUNT + index);
}

template <> kernel_error KERNEL::irq_unregister(uint32_t id) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (id >= CORE_COUNT * SOURCE_COUNT)
    return kernel_error::BAD_REQUEST;
  if (id / SOURCE_COUNT != core)
    return kernel_error::BAD_AFFINITY;
  const uint32_t index = id % SOURCE_COUNT;
  irq_source &source = m_sources[core][index];
  if ((source.flags & (SOURCE_USED | SOURCE_DELETE)) != SOURCE_USED)
    return kernel_error::BAD_REQUEST;
  if (source.irq != IRQ_NONE) {
    board_irq_mask<BOARD>(source.irq);
    board_irq_clear_pending<BOARD>(source.irq);
    board_irq_detach<BOARD>(source.irq);
    m_irq_map[core][source.irq] = 0;
    source.irq = (uint8_t)IRQ_NONE;
  }
  if ((source.flags & SOURCE_QUEUED) != 0 || m_queue[core][source.task].current == index)
    source.flags |= SOURCE_DELETE;
  else
    source.flags = 0;
  return kernel_error::OK;
}

template <> void KERNEL::irq_push(uint32_t core, uint32_t index) {
  irq_source &source = m_sources[core][index];
  if ((source.flags & SOURCE_QUEUED) != 0)
    return; // 並んでいる間の重ねがけは 1 件にまとまる
  source.flags |= SOURCE_QUEUED;
  source.next = (uint8_t)SOURCE_NONE;
  task_queue &queue = m_queue[core][source.task];
  if (queue.head == SOURCE_NONE)
    queue.head = (uint8_t)index;
  else
    m_sources[core][queue.tail].next = (uint8_t)index;
  queue.tail = (uint8_t)index;
}

template <> uint32_t KERNEL::irq_pop(uint32_t core, uint32_t priority) {
  while (true) {
    irq_guard<BOARD, ARCH> guard; // 削除待ちを捨てるときも、1 件ごとに割り込み禁止を解く
    task_queue &queue = m_queue[core][priority];
    const uint32_t index = queue.head;
    if (index == SOURCE_NONE)
      return SOURCE_NONE;
    irq_source &source = m_sources[core][index];
    queue.head = source.next;
    source.flags = (uint8_t)(source.flags & ~SOURCE_QUEUED);
    if ((source.flags & SOURCE_DELETE) != 0) {
      source.flags = 0;
      continue;
    }
    queue.current = (uint8_t)index;
    return index;
  }
}

template <> kernel_error KERNEL::irq_notify(uint32_t id, uint32_t caller) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (id >= CORE_COUNT * SOURCE_COUNT)
    return kernel_error::BAD_REQUEST;
  if (id / SOURCE_COUNT != core)
    return kernel_error::BAD_AFFINITY;
  const uint32_t index = id % SOURCE_COUNT;
  const irq_source &source = m_sources[core][index];
  if ((source.flags & (SOURCE_USED | SOURCE_DELETE)) != SOURCE_USED || source.owner != caller)
    return kernel_error::BAD_REQUEST;
  if (source.irq != IRQ_NONE)
    board_irq_mask<BOARD>(source.irq); // IRQ の源も、並んでいる間は塞ぐ
  irq_push(core, index);
  m_task_requests[core] = 1;
  ARCH::pend_context_switch();
  return kernel_error::OK;
}

template <> void KERNEL::irq_fired(uint32_t irq) {
  if (irq >= IRQ_COUNT)
    return;
  {
    irq_guard<BOARD, ARCH> guard;
    const uint32_t core = BOARD::core_num();
    board_irq_mask<BOARD>(irq); // 先に塞ぐ (持ち主の無い IRQ で回り続けない)
    const uint32_t mapped = m_irq_map[core][irq];
    if (mapped == 0)
      return;
    irq_push(core, mapped - 1u);
    m_task_requests[core] = 1;
  }
  ARCH::pend_context_switch();
}

template <> void KERNEL::irq_wait(FRAME &frame, uint32_t core) {
  const uint32_t priority = m_priority[core];
  task_state &task = current_task(core);
  if (priority == 0 || task.lender != 0) {
    ARCH::set_result(frame, (uintptr_t)kernel_error::BAD_REQUEST, SOURCE_NONE);
    return;
  }
  {
    // 直前の源の塞ぎを外す (並び直しているなら外さない。取り出して処理した後で外す)。
    irq_guard<BOARD, ARCH> guard;
    task_queue &queue = m_queue[core][priority];
    const uint32_t done = queue.current;
    queue.current = (uint8_t)SOURCE_NONE;
    if (done != SOURCE_NONE) {
      irq_source &source = m_sources[core][done];
      if ((source.flags & SOURCE_QUEUED) == 0) {
        if ((source.flags & SOURCE_DELETE) != 0) {
          source.flags = 0;
        } else if (source.irq != IRQ_NONE && (source.flags & SOURCE_BLOCKED) == 0) {
          if ((source.flags & SOURCE_EDGE) == 0)
            board_irq_clear_pending<BOARD>(source.irq); // レベル: 要因を消した後の残りを捨てる
          board_irq_unmask<BOARD>(source.irq);
        }
      }
    }
  }
  const uint32_t index = irq_pop(core, priority);
  if (index != SOURCE_NONE) {
    ARCH::set_result(frame, (uintptr_t)kernel_error::OK,
                     (uintptr_t)(core * SOURCE_COUNT + index));
    return;
  }
  // 空: 待ちに入って降りる。この後に届いた分は、割り込み側の起票で PendSV が ready にする。
  ARCH::set_result(frame, (uintptr_t)kernel_error::OK, SOURCE_NONE);
  task.flags = (uint8_t)((task.flags | TASK_IN_WAIT) & ~TASK_READY);
  task_reschedule(core);
}

template <> kernel_error KERNEL::task_donate(uint32_t thread, uint32_t core) {
  if (thread >= m_thread_count)
    return kernel_error::BAD_REQUEST;
  const uint32_t owner = __atomic_load_n(&m_lend[thread].owner, __ATOMIC_ACQUIRE);
  if (owner == 0 || ((owner - 1u) >> 3) != core || ((owner - 1u) & 7u) == m_priority[core])
    return kernel_error::NOT_READY; // このコアの別の task が持つスレッドだけ (他は今の貸し出しで)
  task_set_donate(core, m_priority[core], ((owner - 1u) & 7u) + 1u);
  task_reschedule(core);
  return kernel_error::OK;
}

template <> bool KERNEL::task_end_donation(uint32_t core) {
  if (m_donations[core] == 0)
    return false;
  const bool proxy = m_donor[core] != m_priority[core];
  if (!task_drop_donations(core, m_priority[core]))
    return false;
  // 終わる途中のスレッドは、ここで降ろすと後で続きから走る。false を返して、呼び手に
  // 貸し手へ返す (grant_unwind) か task の廃止をさせる。代理を頼んだ側へは PendSV で戻る。
  if (m_threads[m_current[core]].thread.is_state(THREAD::state_t::TERMINATED)) {
    ARCH::pend_context_switch();
    return false;
  }
  const uint32_t before = m_priority[core];
  task_reschedule(core);
  return proxy || m_priority[core] != before;
}

template <> void KERNEL::task_set_donate(uint32_t core, uint32_t priority, uint32_t value) {
  m_queue[core][priority].donate = (uint8_t)value;
  uint8_t any = 0;
  for (uint32_t p = 0; p < TASK_COUNT; ++p)
    any |= m_queue[core][p].donate;
  m_donations[core] = any != 0 ? 1 : 0;
}

template <> bool KERNEL::task_drop_donations(uint32_t core, uint32_t target) {
  bool dropped = false;
  if (m_donations[core] != 0)
    for (uint32_t priority = 0; priority < TASK_COUNT; ++priority)
      if (m_queue[core][priority].donate == target + 1u) {
        task_set_donate(core, priority, 0);
        dropped = true;
      }
  return dropped;
}

extern "C" void shizuku_kernel_task_alarm_fired() { kernel_instance.task_alarm_fired(); }

template <> void KERNEL::task_alarm_fired() {
  m_task_requests[BOARD::core_num()] = 1;
  ARCH::pend_context_switch();
}

template <> kernel_error KERNEL::task_set_limit(uint32_t priority, uint32_t cap, uint32_t period_us) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT || !task_limit_ok(cap, period_us))
    return kernel_error::BAD_REQUEST;
  task_state &task = m_tasks[core][priority];
  if ((task.flags & (TASK_CREATED | TASK_READY)) != TASK_CREATED)
    return kernel_error::BAD_REQUEST;
  task.period_us = period_us;
  task.left = (int32_t)cap;
  task.replenish_us = BOARD::time_us() + period_us;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  task.cap = cap;
  return kernel_error::OK;
}

template <> bool KERNEL::task_limit_ok(uint32_t cap, uint32_t period_us) const {
  return cap == 0 || (cap <= MAX_LEND_CYCLES && period_us != 0 && board_has_task_alarm<BOARD>());
}

template <> uint32_t KERNEL::task_abandon(uint32_t priority) {
  irq_guard<BOARD, ARCH> guard;
  const uint32_t core = BOARD::core_num();
  if (priority == 0 || priority >= TASK_COUNT ||
      (m_tasks[core][priority].flags & (TASK_CREATED | TASK_READY)) != TASK_CREATED)
    return 0;
  for (uint32_t index = 0; index < SOURCE_COUNT; ++index)
    if (m_sources[core][index].flags != 0 && m_sources[core][index].task == priority)
      return 0;
  const uint32_t thread = m_tasks[core][priority].running;
  m_tasks[core][priority].flags = 0;
  m_queue[core][priority].entry = 0;
  __atomic_store_n(&m_lend[thread].owner, (uint8_t)0, __ATOMIC_RELEASE);
  return thread;
}

template <> bool KERNEL::task_sleep(uint64_t until_us) {
  const uint32_t core = BOARD::core_num();
  const uint32_t priority = m_priority[core];
  if (priority == 0 || !board_has_task_alarm<BOARD>())
    return false;
  task_request &request = m_task_request[core][priority];
  request.until_us = until_us;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  request.wait = 1;
  __atomic_thread_fence(__ATOMIC_RELEASE);
  m_task_requests[core] = 1;
  ARCH::pend_context_switch(); // ここで降りる。起きたら戻ってくる
  return true;
}

template <> void KERNEL::task_service(uint32_t core) {
  uint64_t now = 0; // 時刻は要るときだけ読む
  for (uint32_t priority = 1; priority < TASK_COUNT; ++priority) {
    task_state &task = m_tasks[core][priority];
    if ((task.flags & TASK_CREATED) == 0 || (task.cap == 0 && task.wake_us == 0))
      continue;
    if (now == 0)
      now = BOARD::time_us();
    if (task.cap != 0 && now >= task.replenish_us) {
      // 周期の頭で全量補充。超過分 (負) は差し引く。
      task.left = (int32_t)task.cap + (task.left < 0 ? task.left : 0);
      task.replenish_us += ((now - task.replenish_us) / task.period_us + 1u) * task.period_us;
    }
    if (task.wake_us != 0 && now >= task.wake_us) {
      task.wake_us = 0;
      task.flags = (uint8_t)(task.flags | TASK_READY);
    }
  }
}

template <> void KERNEL::task_program_alarm(uint32_t core) {
  uint64_t next = 0;
  const auto earlier = [&next](uint64_t at) {
    if (next == 0 || at < next)
      next = at;
  };
  for (uint32_t priority = 1; priority < TASK_COUNT; ++priority) {
    const task_state &task = m_tasks[core][priority];
    if ((task.flags & TASK_CREATED) == 0)
      continue;
    if (task.wake_us != 0)
      earlier(task.wake_us);
    // 補充の時刻が要るのは、使い切って待っている task と、走っている task (周期の頭をまたぐ)。
    if (task.cap != 0 && (priority == m_priority[core] || priority == m_donor[core] ||
                          (task_throttled(task) && (task.flags & TASK_READY) != 0)))
      earlier(task.replenish_us);
  }
  // 時刻があれば毎回張り直す (遠い締切を途中で撃つ板があるので、同じ時刻でも省けない)。
  if (next != 0 || m_alarm[core] != 0) {
    m_alarm[core] = next;
    board_task_alarm<BOARD>(next);
  }
}

// タイマ例外 (優先度は syscall より下、切替より上)。ここでは**切替を起票するだけ**で、
// 実際の切替は最低優先度の遅延例外で起こす — これが 1 コア内の相互排除を無償で
// 与える規約 (DESIGN §14.5.1)。
template <> void KERNEL::timer_expired() {
  const uint32_t core = BOARD::core_num();
  m_faults.systick = cost_probe::saturating_increment(m_faults.systick); // 診断: SysTick の回数 (全コア合算)
  const task_state &task = current_task(core);
  const task_state &payer = m_tasks[core][m_donor[core]];
  if (task.lender == 0 && task.cap == 0 && payer.cap == 0 && !m_switch_pending[core]) {
    ARCH::timer_cancel(); // 早期復帰と競合した後の遅れて来た発火
    m_armed[core] = 0;
    return;
  }
  // ここへ来た時点で刻みは撃ち切っている (COUNTFLAG が立つので grant_charge が
  // 丸ごと足す)。期限前なら次の刻みを装填するだけ。
  grant_charge();
  if (m_switch_pending[core] || task_throttled(payer) ||
      (task.lender != 0 && deadline_passed(m_lend[task.lender - 1u], task.used))) {
    ARCH::timer_cancel();
    m_armed[core] = 0; // 溜まっていた前の刻みの発火なら残りがある。止めたタイマは 0 と読め、PendSV が全部引く
    ARCH::pend_context_switch();
  } else {
    arm_timer(); // 刻みの継ぎ足し
  }
}

template <> void KERNEL::set_recovery_thread(uint32_t thread) {
  m_recovery_thread = thread;
}

// 保護違反やスタック上限違反の受け口。
// ★系を止めない。落ちたのは 1 本のスレッドなので、そのスレッドだけを止めて他は
//   走り続けさせる (I-9 / DESIGN §11.2.4「違反しても系は止まらない」)。
//   ここを「全部止める」にすると、1 つのオブジェクトの誤りが全系を道連れにする —
//   それは資源管理で「超過した者にだけ当たる」と決めたことと矛盾する。
// そのスレッドだけ止める。★TERMINATED と違って文脈は生きたままなので、
//   レジスタを見て書き換えてから再開できる。走っているスレッドを止めた場合、
//   切り替えるのは呼び出し側の仕事 (ここは状態を変えるだけ)。
template <> void KERNEL::suspend(uint32_t thread) {
  if (thread >= m_thread_count)
    return;
  ARCH::store_release32(&m_threads[thread].thread.state,
                        (uint32_t)THREAD::state_t::SUSPENDED);
}

// 止めたスレッドを走れる状態へ戻す。★SUSPENDED のものだけ — 終わったスレッドを
//   生き返らせない。
// ★貸し出しの鎖の中 (owner が非 0) のスレッドは READY にしない。READY は誰でも claim できるので、
//   待っている貸し手が二重に走る。走っている (そのコアの current) なら RUNNING、待っているなら
//   WAIT_GRANT へ戻す。別コアの巻き取りと重なったときのために、書いた後で owner と current を
//   読み直して合わせる (巻き取り側は「書いてから状態を読む」。両側の fence で取りこぼしが無い)。
template <> void KERNEL::resume(uint32_t thread) {
  if (thread >= m_thread_count)
    return;
  uint32_t *state = &m_threads[thread].thread.state;
  uint32_t from = (uint32_t)THREAD::state_t::SUSPENDED;
  if (*state != from)
    return;
  while (true) {
    const uint32_t owner = __atomic_load_n(&m_lend[thread].owner, __ATOMIC_ACQUIRE);
    auto next = THREAD::state_t::READY;
    if (owner != 0) {
      const uint32_t core = (owner - 1u) >> 3, priority = (owner - 1u) & 7u;
      const task_state &task = m_tasks[core][priority];
      if (__atomic_load_n(&m_current[core], __ATOMIC_ACQUIRE) == thread)
        next = THREAD::state_t::RUNNING;
      else if (m_priority[core] != priority && task.running == thread)
        next = THREAD::state_t::PREEMPTED; // 降りている task の running
      else
        next = THREAD::state_t::WAIT_GRANT;
    }
    if ((uint32_t)next == from || !ARCH::cas32(state, from, (uint32_t)next) ||
        next == THREAD::state_t::READY) {
      // 止まりになっていた task は、持ち主のコアに依頼して解く (flags を書くのはそのコアだけ)。
      // HELD かどうかはここでは読まない: 相手のコアがこれから立てるところかもしれない。
      if (owner != 0 && ((owner - 1u) & 7u) != 0)
        task_unhold((owner - 1u) >> 3, (owner - 1u) & 7u);
      return;
    }
    from = (uint32_t)next;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
  }
}

// ---- 自己ホスト型デバッグの受け口 ------------------------------------------
// ★フォールトとまったく同じ形にしてある。違うのは「終わらせる」か「止める」かだけ
//   で、切り替えの経路は共有する (経路を増やさない)。
template <> void KERNEL::debug_dispatch(KERNEL::CONTEXT *context) {
  const uint32_t core = BOARD::core_num();
  const uint32_t thread = m_current[core];
  if (thread < m_thread_count && m_threads[thread].thread.is_debug_protected) {
    // デバッガ自身がブレークポイントを踏んだ場合は無視して継続
    // (そうしないとデッドロックや無限ループになる)
    return;
  }

  m_debug.count++;
  m_debug.thread = thread;
  m_debug.pc = ARCH::frame_pc(*context->sp);
  m_debug.reason = ARCH::debug_reason_take();

  // ★1 命令実行の指示は使い切りにする。消さないと、再開した先で延々と止まり続ける。
  ARCH::debug_step(false);

  // ★カーネル自身の中で止まったら、そこから先へ進めない (止めるスレッドが無い)。
  //   デバッガはスレッドモードのコードだけを相手にする。
  if (!ARCH::faulted_in_thread_mode(*context)) {
    BOARD::diag_printf("[DEBUG] event inside the kernel: pc=%08lx dfsr=%08lx\n",
                       (unsigned long)m_debug.pc, (unsigned long)m_debug.reason);
    return; // 何もせず戻る (止めたら系ごと動かなくなる)
  }

  suspend(thread);

  // 借り手として走っていたなら貸し手へ返す。そうでなければ復帰先へ渡す。
  // ★フォールトと同じ判断 — 「このコアで次に誰を走らせるか」は 1 か所で決める。
  if (current_task(core).lender != 0) {
    grant_unwind(grant_end::EXPIRED);
    return;
  }
  // 高い task の根は、task ごと止まりにして次の task へ譲る (resume で起こし直す)。
  if (m_priority[core] != 0) {
    current_task(core).flags = (uint8_t)(current_task(core).flags | TASK_HELD);
    task_reschedule(core);
    return;
  }
  kernel_error error = kernel_error::OK;
  if (m_recovery_thread < m_thread_count && claim(m_recovery_thread, error)) {
    set_current(core, m_recovery_thread);
    __atomic_store_n(&m_lend[thread].owner, (uint8_t)0, __ATOMIC_RELEASE); // 止めた側はもうこのコアに居ない
    return;
  }
  // ★渡す先が無いなら**止めるのをやめる**。フォールトと違ってデバッグ事象は
  //   「続けられる」ので、ここで panic するのは過剰。かといって止めたまま戻ると
  //   同じ場所へ復帰して延々と止まり続ける (生きたまま何も進まない)。
  //   記録は残っているので、止められなかったことは後から分かる。
  resume(thread);
  m_debug.reason |= DEBUG_NOT_STOPPED;
}

// ★★1 命令だけ実行させたい対象を予約する。ここでは MON_STEP を立てない
//   (理由はヘッダのコメント通り)。単に「次にこの文脈へ復帰するときに立てて」
//   と書き置くだけ。
template <> void KERNEL::arm_step(uint32_t thread) {
  ARCH::store_release32(&m_step_target, thread);
}

namespace {
template <class A, class B, class Core>
[[gnu::always_inline]] inline uint32_t step_core_index(Core core) {
  if constexpr (arch_has_core_num<A>) {
    return core.index();
  } else {
    (void)core;
    return B::core_num();
  }
}
} // namespace

// ISA 層の CTX_RESTORE から**あらゆる復帰経路**で毎回呼ばれる。復帰しようと
// している文脈がちょうど予約した相手のときだけ、ここで初めて MON_STEP を
// 立てる — こうすると「次の 1 命令」が確実に対象自身の命令になる。
// ★CAS で消費する: 2 コアが同時に別の文脈を復帰させても、この予約を
//   誤って 2 回消費したり、無関係な文脈へ誤爆したりしない。
template <> SHIZUKU_SVC_RAM void KERNEL::consume_pending_step_slow(core_arg_t<ARCH> core) {
  const uint32_t thread = m_current[step_core_index<ARCH, BOARD>(core)];
  if (ARCH::cas32(&m_step_target, thread, NO_STEP_TARGET))
    ARCH::debug_step(true);
}

template <> void KERNEL::fault_dispatch(KERNEL::CONTEXT *context) {
  const uint32_t core = BOARD::core_num();
  const uint32_t thread = m_current[core];
  const uint32_t status = ARCH::fault_status();
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(10, thread);
#endif

  // ★触ろうとした先は**消す前に**読む。違反の記録を消すと同時に無効になるので、
  //   順序を逆にすると意味のない値を報告してしまう (実際それで嘘の値が出た)。
  const uintptr_t address = ARCH::fault_address();
  const uintptr_t pc = ARCH::frame_pc(*context->sp);
  m_faults.count++;
  m_faults.pc = pc;
  m_faults.status = status;
  m_faults.thread = thread;
  m_faults.address = address;
  if constexpr (ARCH::HAS_CFSR_FAULT_STATUS) {
    const auto klass = cost_probe::classify_cfsr(status);
    if (klass.memmanage) m_faults.memmanage = cost_probe::saturating_increment(m_faults.memmanage);
    if (klass.busfault) m_faults.busfault = cost_probe::saturating_increment(m_faults.busfault);
    if (klass.usagefault) m_faults.usagefault = cost_probe::saturating_increment(m_faults.usagefault);
    if (klass.hardfault) m_faults.hardfault = cost_probe::saturating_increment(m_faults.hardfault);
  }
  ARCH::fault_status_clear();
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(11, current_task(core).lender);
#endif


  // ★止めても直らないのは「カーネル自身が落ちた」場合だけ。スレッドモードで
  //   落ちたのなら、そのスレッドを止めれば系は続けられる。
  if (!ARCH::faulted_in_thread_mode(*context)) {
    BOARD::diag_printf("[FAULT] kernel itself faulted: pc=%08lx cfsr=%08lx\n",
                       (unsigned long)pc, (unsigned long)status);
    BOARD::panic("fault in kernel context");
  }
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(12, 0);
#endif


  BOARD::diag_printf("[FAULT] thread %lu stopped: pc=%08lx addr=%08lx "
                     "cfsr=%08lx sp=%08lx (系は継続)\n",
                     (unsigned long)thread, (unsigned long)pc,
                     (unsigned long)address,
                     (unsigned long)status, (unsigned long)(uintptr_t)context->sp);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(13, 0);
#endif


  ARCH::store_release32(&m_threads[thread].thread.state,
                        (uint32_t)THREAD::state_t::TERMINATED);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(14, 0);
#endif


  // このコアの今の task への代理は、走っていたスレッドが落ちたら終わり。
  if (TASK_COUNT > 1 && task_drop_donations(core, m_priority[core]))
    ARCH::pend_context_switch();
  // 借り手として走っていたなら、貸し手へ返すのが自然な復帰先 (貸した側は
  // 「期限が来た」のと同じ形で戻ってくる)。
  if (current_task(core).lender != 0) {
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
    shizuku_selftest_fault_phase(15, 0);
#endif
    grant_unwind(grant_end::EXPIRED);
    return;
  }
  // 高い task の根が落ちたら task を廃止して、次の task へ。
  if (m_priority[core] != 0) {
    const uint32_t priority = m_priority[core];
    task_queue &queue = m_queue[core][priority];
    // ★ここへ来るのは貸し手の居ない段 = task の根だけ (借り手は上で返した)。running は降りた時の
    //   値が残るので、根の判定には使わない。
    if (queue.entry != 0 && queue.current != SOURCE_NONE) {
      // ★fault した源だけ塞いだままにし、受付を同じ stack で作り直す。他の源は進む。
      //   いったん降りて (窓などはいつもの乗り換えで載せ直す) から作り直す。
      {
        irq_guard<BOARD, ARCH> guard;
        m_sources[core][queue.current].flags |= SOURCE_BLOCKED;
        queue.current = (uint8_t)SOURCE_NONE;
        task_set_donate(core, priority, 0);
      }
      task_state &task = current_task(core);
      task.flags = (uint8_t)(task.flags & ~TASK_READY);
      m_threads[thread].thread.set_state(THREAD::state_t::RUNNING);
      task_reschedule(core); // PREEMPTED にはならない (RUNNING なら task_switch が置く)
      receiver_restart(thread, queue);
      m_task_request[core][priority].wake = 1;
      m_task_requests[core] = 1;
      ARCH::pend_context_switch();
      return;
    }
    current_task(core).flags = 0;
    m_queue[core][priority].entry = 0;
    __atomic_store_n(&m_lend[thread].owner, (uint8_t)0, __ATOMIC_RELEASE);
    task_reschedule(core);
    return;
  }
  // そうでなければ、あらかじめ教えられている復帰先へ渡す。誰に渡すかは方針なので
  // カーネルは選ばない — 教えられていないなら渡す先が無い。
  kernel_error error = kernel_error::OK;
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(16, m_recovery_thread);
#endif
  if (m_recovery_thread < m_thread_count && claim(m_recovery_thread, error)) {
    set_current(core, m_recovery_thread);
    __atomic_store_n(&m_lend[thread].owner, (uint8_t)0, __ATOMIC_RELEASE); // 止めた側はもうこのコアに居ない
    return;
  }
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(17, m_recovery_thread);
#endif
  BOARD::diag_printf("[FAULT] 渡す先が無い (recovery=%lu)\n",
                     (unsigned long)m_recovery_thread);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_fault_phase(18, m_recovery_thread);
#endif

  BOARD::panic("no thread to run after fault");
}

} // namespace shizuku
