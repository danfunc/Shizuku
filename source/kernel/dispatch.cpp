// ===========================================================================
//  svc の受け口とプリミティブ — カーネルの中核 (DESIGN §6.2 / §7 / §8 / §9)
// ===========================================================================
//  ここは**カーネルの svc ハンドラ** (例外文脈で走る機構)。カーネルオブジェクトが
//  持つ**オブジェクトランドの svc ハンドラ** (スレッドモードで走る方針側) とは
//  別概念で、ここでは後者を「登録された entry」としてしか扱わない。
//
//  ★経路は ledger の実行主体で決まる (I-1):
//      PLAIN / HANDLER → 登録済み親ハンドラへ dispatch
//      登録済み KOBJ  → KOBJ 本人が kernel primitive を解釈
//    種別は特権 call ledger から読み、遷移させるのはカーネルだけ:
//    CALL では呼び先の申告 (call_request::callee_kind) を載せ、トランポリンでは
//    HANDLER を載せ、戻るときは ledger の段を pop する。
//    オブジェクト側からは書けないので偽装できない。
//
//  ★★2026-09-05: ここは長らく「ID 0 = カーネルオブジェクト」の決め打ちで動いて
//    いた (第 2 世代にあった種別フィールドが削除された退行)。種別を独立した値と
//    して復活させ、判定を種別に戻したのがこの版。採らなかった案を残しておく:
//    (1) **段数のパリティ**: 「ハンドラ = カーネルオブジェクト」を仮定しており、
//        **一般オブジェクトがハンドラを務める構成 (マルチ ABI) で崩れる**。
//        マルチ ABI はこの系の主張そのものなので採れない。冒頭にあった I-1 の
//        「パリティで決まる」という記述はその意味で誤りだった。
//        ※ 実測ではパリティでも自己テストは通った (96 passed / 3 failed で既定と
//          一致、費用も誤差内) が、**ハンドラが 1 つしか居ないから通っただけ**で
//          正しさの証明にはならない。
//    (2) **カーネル内に属性表を置いて ID で引く** (参照実装の形): D1 を緩めた今は
//        禁じ手ではないが、カーネルがオブジェクト空間の大きさを知る必要が出る。
//        種別は呼び出しのたびに kobj が申告すれば足りるので、表は持たない。
//    ★ID で代用しないことが要点。ID は名前であって役ではなく、決め打つと kobj を
//      差し替えることも多重化することもできない。
//
//  ★RETURN を解釈できるのは登録済み KOBJ だけ。各 dispatch 先には呼出し鎖の
//    unwind floor を第 5 引数で渡し、exit API は絶対戻り深さ d を指定する。
#if __has_include("shizuku/config.hpp")
#include "shizuku/kernel.hpp"
#endif
#include "shizuku/object_api.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/svc_attributes.hpp"
#include "shizuku/native_call.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/stack_budget.hpp"
#include <array>

#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
extern "C" void shizuku_boot_trace_phase(uint32_t);
extern "C" void shizuku_boot_trace_push(uint32_t);
extern "C" void shizuku_boot_trace_push_context(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, uint32_t);
extern "C" void shizuku_boot_trace_primitive_number(uint32_t);
extern "C" void shizuku_boot_trace_call_enter(uint32_t, uint32_t);
extern "C" void shizuku_boot_trace_call_leave(uint32_t, uint32_t);
extern "C" void shizuku_boot_trace_return_enter(uint32_t, uint32_t);
extern "C" void shizuku_boot_trace_return_leave(uint32_t, uint32_t);
extern "C" void shizuku_boot_trace_primitive_stage(uint32_t);
#endif

namespace shizuku {

template <class K, class Core>
[[gnu::always_inline]] inline typename K::THREAD &current_thread_for(K &k, Core core) {
  if constexpr (arch_has_core_num<typename K::ARCH>) {
    return k.current_thread_on(core.index());
  } else {
    return k.current_thread();
  }
}

template <class K, class Core>
[[gnu::always_inline]] inline uint32_t current_thread_id_for(const K &k, Core core) {
  if constexpr (arch_has_core_num<typename K::ARCH>) {
    return k.current_thread_id_on(core.index());
  } else {
    return k.current_thread_id();
  }
}

template <class K, class Core>
[[gnu::always_inline]] inline bool grant_active_for(const K &k, Core core) {
  if constexpr (arch_has_core_num<typename K::ARCH>) {
    return k.grant_active_on(core.index());
  } else {
    return k.grant_active();
  }
}

template <class A, class Core>
[[gnu::always_inline]] inline void dispatch_switch_caller_protection(
    uint32_t caller_object, Core core) {
  if constexpr (A::HAS_OBJECT_PROTECTION) {
    if constexpr (arch_has_core_num<A>) {
      A::switch_caller_protection(caller_object, core);
    } else {
      A::switch_caller_protection(caller_object);
    }
  } else {
    (void)caller_object;
    (void)core;
  }
}

template <class A, class Frame, class Context, class Core>
[[gnu::always_inline]] inline void dispatch_switch_callee_protection(
    Context &context, Frame &frame, uint32_t callee_object, bool privileged, Core core) {
  if constexpr (A::HAS_OBJECT_PROTECTION) {
    if constexpr (arch_has_core_num<A>) {
      A::switch_callee_protection(context, frame, callee_object, privileged, core);
    } else {
      A::switch_callee_protection(context, frame, callee_object, privileged);
    }
  } else {
    (void)context;
    (void)frame;
    (void)callee_object;
    (void)privileged;
    (void)core;
  }
}

template <class A, class B, class Core>
[[gnu::always_inline]] inline uint32_t dispatch_core_index(Core core) {
  if constexpr (arch_has_core_num<A>) {
    return core.index();
  } else {
    return B::core_num();
  }
}

// trap 内で直接処理する API の種別 (密な連番)。番号 → 種別の表引きで O(1) に振り分ける。
// 表は svc_attributes の mode == handler の集合と一致することを static_assert で縛る。
enum class trap_api : uint8_t {
  NONE = 0,
  GET_CURRENT,
  GET_CALLER,
  YIELD,
  EXIT_METHOD,
  FORWARD_CHILD_EXIT,
  CALL_METHOD,
  RUN_FOR,
  SET_BUDGET,
  CALL_DESCRIPTOR,
  GET_TIME,
};
inline constexpr auto trap_api_table = [] {
  std::array<trap_api, 35> t{};
  t[(unsigned)object_api::GET_TIME_US] = trap_api::GET_TIME;
  t[(unsigned)object_api::GET_CURRENT_OBJECT] = trap_api::GET_CURRENT;
  t[(unsigned)object_api::GET_CALLER_OBJECT] = trap_api::GET_CALLER;
  t[(unsigned)object_api::YIELD] = trap_api::YIELD;
  t[(unsigned)object_api::EXIT_METHOD] = trap_api::EXIT_METHOD;
  t[(unsigned)object_api::FORWARD_CHILD_EXIT] = trap_api::FORWARD_CHILD_EXIT;
  t[(unsigned)object_api::CALL_METHOD] = trap_api::CALL_METHOD;
  t[(unsigned)object_api::RUN_FOR] = trap_api::RUN_FOR;
  t[(unsigned)object_api::SET_BUDGET] = trap_api::SET_BUDGET;
  t[(unsigned)object_api::CALL_METHOD_DESCRIPTOR] = trap_api::CALL_DESCRIPTOR;
  return t;
}();
constexpr trap_api trap_api_of(uintptr_t id) {
  return id < trap_api_table.size() ? trap_api_table[id] : trap_api::NONE;
}
// svc_attributes の handler 集合と表が食い違わないこと。権限検査を FORWARD_CHILD_EXIT だけで
// 行うので、それ以外の handler API は権限制限なし (unprivileged_allowed・authority なし) であること。
constexpr bool trap_api_table_consistent() {
  for (unsigned id = 0; id < trap_api_table.size(); ++id) {
    const auto *a = svc_attribute_for(id);
    const bool handler = a != nullptr && a->mode == svc_mode::handler;
    if (handler != (trap_api_table[id] != trap_api::NONE)) return false;
    if (handler && id != (unsigned)object_api::FORWARD_CHILD_EXIT &&
        (a->permission != svc_permission::unprivileged_allowed ||
         a->authority != svc_authority::none))
      return false;
  }
  return true;
}
static_assert(trap_api_table_consistent(),
              "trap_api_table must match svc_attributes (mode == handler)");

// ISA 層の例外入口が退避先・復帰先として使う文脈。dispatch が現在スレッドを
// 差し替えれば、そのまま切替になる (退避後と復帰前の 2 回呼ばれる)。
template <> SHIZUKU_SVC_RAM KERNEL::CONTEXT *KERNEL::current_context() {
  return m_current_thread[BOARD::core_num()]->context;
}

template <> void KERNEL::set_object_handler(uintptr_t entry_pc,
                                            uint32_t object_id) {
  // Publish the new denial before changing the handler, and clear the old one
  // afterwards. Lock-free CALL_METHOD can see both rows denied during the switch.
  kernel_object_instance.table_lock();
  uint32_t previous_object = m_object_svc_handler_object;
  while (previous_object != object_id) {
    kernel_object_instance.set_native_handler_denial(object_id, true);
    if constexpr (!KERNEL_OBJECT::DIRECT_DESCRIPTORS)
      break;
    // 新しい handler を公開する前に、取り消した記述子の呼出しが抜けるのを待つ (錠の外で)。
    kernel_object_instance.table_unlock();
    KERNEL_OBJECT::grace_period<KERNEL_OBJECT::DIRECT_DESCRIPTORS>::synchronize();
    kernel_object_instance.table_lock();
    // 錠を外した間に別の付替えや対象の CREATE_OBJECT(REPLACE) が入ると、旧 handler の ID も
    // 拒否の旗も古くなる。どちらも変わっていないときだけ公開し、変わっていたらやり直す。
    const uint32_t current = m_object_svc_handler_object;
    const bool unchanged = current == previous_object &&
                           kernel_object_instance.native_handler_denied(object_id);
    previous_object = current;
    if (unchanged)
      break;
  }
  m_object_svc_handler = entry_pc;
  m_object_svc_handler_object = object_id;
  if (previous_object != object_id)
    kernel_object_instance.set_native_handler_denial(previous_object, false);
  kernel_object_instance.table_unlock();
  if (m_threads != nullptr) {
    for (uint32_t i = 0; i < m_thread_count; ++i) {
      THREAD &t = m_threads[i].thread;
      if (t.call_stack.depth == 0) {
        t.native_route = is_native_activation(
            t.base_kind, t.base_object, t.base_handler_object, t.base_handler_entry);
      } else {
        const auto &top = t.ledger_top();
        t.native_route = is_native_activation(
            top.kind, top.object, top.handler_object, top.handler_entry);
      }
    }
  }
}

template <> SHIZUKU_SVC_RAM uintptr_t KERNEL::current_object(uint32_t thread_id) const {
  if (thread_id >= m_thread_count)
    return (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
  const THREAD &thread = m_threads[thread_id].thread;
  return thread.identity_object();
}

template <> SHIZUKU_SVC_RAM uintptr_t KERNEL::caller_object(uint32_t thread_id) const {
  if (thread_id >= m_thread_count)
    return (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
  const THREAD &thread = m_threads[thread_id].thread;
  return thread.call_stack.call_count != 0
             ? thread.call_caller_object()
             : (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
}


#if defined(SHIZUKU_DEEP_DIAG)
extern "C" { volatile uint32_t shizuku_push_diag[6]; volatile uint32_t shizuku_push_diag_n; volatile uint32_t shizuku_push_diag_kind; volatile uint32_t shizuku_push_diag_reject_kind; }
#endif

template <>
SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::call_frame_push(KERNEL::THREAD &thread, KERNEL::CONTEXT *context,
                             KERNEL::FRAME **frame) {
  if (arch_call_in_place<ARCH>()) {
    // ヘッダ枠方式: frame はコピーせず、caller の枠に書くだけ。via / floor はヘッダの参考値で、
    // 呼び出し側が台帳へ書いたあとに合わせる (ここでは 0)。
    return header_push_of<ARCH>(thread, *context, **frame, 0, 0);
  }
  const uint32_t frame_bytes = ARCH::exc_frame_bytes(*context);
  const uint32_t stack_arg_bytes = ARCH::HANDLER_STACK_ARG_BYTES;
  uint32_t total = (uint32_t)sizeof(call_frame_header) + frame_bytes +
                   stack_arg_bytes;
  total = (total + 7u) & ~7u; // 8B 境界を保つ
  // 呼び出し元の生スタック境界。元の例外フレームはこのすぐ下に居る。
  const uintptr_t caller_stack = (uintptr_t)context->sp + frame_bytes;
  const uintptr_t snapshot = caller_stack - total; // 呼び先の復帰 SP / stack arg area
  const uintptr_t header_address = snapshot + stack_arg_bytes;
  const uintptr_t callee_frame = snapshot - frame_bytes;
  if (thread.ledger == nullptr || thread.call_stack.depth >= thread.ledger_capacity) {
#if defined(SHIZUKU_DEEP_DIAG)
    // 台帳超過は diag[0..5] と _n に触れない (意味を変えないため)。経路だけ残す。
    shizuku_push_diag_reject_kind = 0x100 | shizuku_push_diag_kind;
#endif
    return false; // 台帳容量超過は呼び出し側が NO_STACK にする
  }

  // スタック下限の手前で止める。ここで false を返せば呼び出し側がエラーを返すので、
  // スタック不足が無音ロックアップにならない (I-9)。
  // ★★余白は**この構造体の大きさから算術で出す** (2026-09-05)。ARCH::CALL_HEADROOM
  //   という固定値だけを見ていた頃は、ヘッダに 1 語足すと余白がその分だけ痩せ、
  //   「NO_STACK を返すはずが PSPLIM の UsageFault で無言ロックアップ」に化けた。
  //   ★実測: 種別フィールドを足した最初の試み (2026-09-05) が実機で起動しなく
  //     なった原因はこれ。**中身に関係なくヘッダを 1 語太らせるだけで同じように
  //     死ぬ**ことを詰め物で確認した (call_ladder のスタック掘り切りで固まり、
  //     フォールト報告すら出ない = 一番情報の少ない壊れ方)。
  //   呼び先が最低 1 回はカーネルを呼び返せること = ハンドラへのトランポリンを
  //   もう 1 枚積めること、なので**その 1 枚ぶんは構造から計算して足す**。
  //   ARCH::CALL_HEADROOM に残るのは「ハンドラ連鎖の C フレーム」の見積もりだけで、
  //   カーネルの幾何が変わってもそちらは動かなくてよい。
  //   ★2026-10-05: 上の 1 枚ぶんに加え、呼び先で fault が起きた場合に積まれる
  //     量も算術で足す。ハードが積む最大の例外フレーム (FPU 拡張 104B) と、fault
  //     入口の CTX_SAVE が退避する文脈。これが無いと、トランポリンは積めるのに
  //     その後の fault 入口が PSPLIM を割り、フォールト報告すら出ず lockup した。
  const uintptr_t reserve = kernel_reserve_bytes<ARCH>(
      (uintptr_t)sizeof(call_frame_header) + frame_bytes + stack_arg_bytes);
  const uintptr_t limit = ARCH::stack_limit(*context);
  // stack_has_below に載せ替えていない: 桁あふれしない形は比較が 1 つ増え、RP2040 の CALL 経路が伸びる。
  if (limit != 0 && callee_frame < limit + reserve) {
#if defined(SHIZUKU_DEEP_DIAG)
    shizuku_push_diag[0] = (uint32_t)callee_frame; shizuku_push_diag[1] = (uint32_t)limit;
    shizuku_push_diag[2] = (uint32_t)reserve; shizuku_push_diag[3] = (uint32_t)sizeof(call_frame_header);
    shizuku_push_diag[4] = (uint32_t)thread.call_stack.depth; shizuku_push_diag[5] = ++shizuku_push_diag_n;
    shizuku_push_diag_reject_kind = shizuku_push_diag_kind;
#endif
    return false;
  }

  call_frame_header *header = (call_frame_header *)header_address;
  header->prev = thread.call_stack.top;
  header->total_bytes = total;
  header->frame_bytes = frame_bytes;
  // ★識別情報は非特権から届かない特権 ledger に置く。ここには復帰用文脈だけを残す。
  header->saved = *context; // sp を含めて丸ごと (= 元フレームの位置も記録される)

  // ★戻りの権威を特権台帳に記録 (Plan §5)
  // in-place 経路を持つ arch (RISC-V) は native_call.hpp 側の台帳が権威なので触らない。
  if constexpr (ARCH::HAS_OBJECT_PROTECTION && !arch_call_in_place<ARCH>()) {
    const uintptr_t caller_pc = (context->sp != nullptr) ? ARCH::frame_pc(*context->sp) : 0;
    if (!THREAD::ledger_accessor::record_caller_return_authority(
            thread, thread.call_stack.depth,
            caller_pc,
            (uintptr_t)context->sp,
            !is_context_unprivileged(context) ? 1 : 0,
            (uint16_t)thread.call_stack.call_count,
            0))
      return false;
  }

  // ★元の例外フレームは動かさない (I-3)。下へ複製するのは書き換え用の作業コピー。
  __builtin_memcpy((void *)callee_frame, (const void *)context->sp, frame_bytes);
  context->sp = (FRAME *)callee_frame;
  // 作業コピーは 8B 境界に置いてあるので、復帰時の追加調整を消しておく (I-4)。
  ARCH::normalize_frame(*context->sp);
  // ★幾何の検算: 呼び先が復帰した直後の SP が退避域の底と厳密に一致すること。
  //   ここがズレるとヘッダを踏み潰して無言で壊れる (実機で踏んだ落とし穴)。
  //   破れたらカーネル自身の不変条件の破れなので panic してよい (D12)。
  if (ARCH::psp_after_return(*context) != snapshot)
    BOARD::panic("call frame geometry mismatch");

  *frame = context->sp;
  thread.call_stack.top = header_address;
  thread.call_stack.depth++;
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_push_context(
      (uint32_t)callee_frame,
      (uint32_t)m_current[BOARD::core_num()],
      thread.call_stack.depth,
      thread.current_object,
      thread.current_kind,
      thread.current_handler_object);
#endif
  return true;
}

template <>
SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::call_frame_pop(KERNEL::THREAD &thread, KERNEL::CONTEXT *context,
                            KERNEL::FRAME **frame, bool restore, bool scrub,
                            core_arg_t<ARCH> core) {
  if constexpr (THREAD::IN_PLACE) {
    // 最内ヘッダへのポインタ (top) は持たない。落とす段があるかは深さで見る。
    if (thread.call_stack.depth == 0)
      return false;
  } else {
    if (thread.call_stack.top == 0 || thread.call_stack.depth == 0)
      return false;
  }
  if (arch_call_in_place<ARCH>()) {
    // ヘッダ枠方式: ヘッダから caller の識別・pc・特権を読み、最後の 1 段だけ caller の
    // 再開フレームを caller の SP の直下に作る (a0/a1 以外は素通し。scrub のときは出口が消す)。
    // frame のコピーも戻しも無い。
    // (call の段の識別の戻しと underflow の検査は trap 内の EXIT_METHOD と共有: native_call.hpp)
    if (!native::pop_in_place<KERNEL>(kernel_object_instance, thread, *context, *frame, restore, scrub, core))
      BOARD::panic("call ledger count underflow");
    return true;
  }
  // 落とす段が call の段 (LEDGER_CALL / LEDGER_DESCRIPTOR_CALL) か。identity の復元が要る。
  const bool is_call =
      thread.call_stack.depth > 0 &&
      (thread.ledger[thread.call_stack.depth - 1].via == LEDGER_CALL ||
       thread.ledger[thread.call_stack.depth - 1].via == LEDGER_DESCRIPTOR_CALL);
  if (is_call && thread.call_stack.call_count == 0)
    BOARD::panic("call ledger count underflow");
  // ★幾何は push 時に記録した値を読み戻す。再計算しない (I-5)。
  // 元の例外フレームは退避域の中に元の位置のまま生きているので、文脈を丸ごと
  // 戻すだけで復帰先が正しく決まる (書き戻しも再配置も不要)。
  const call_frame_header *header = (const call_frame_header *)thread.call_stack.top;
  const uintptr_t previous = header->prev;
  *context = header->saved;

  // ★戻りの PC/SP/特権は user stack 上の header ではなく特権台帳 (Plan §5)。窓は復帰先の現在行から解決する。
  if constexpr (ARCH::HAS_OBJECT_PROTECTION && !arch_call_in_place<ARCH>()) {
    uintptr_t ret_pc = 0;
    uintptr_t ret_sp = 0;
    bool ret_privileged = false;
    // 記録が読めないときは panic。header の値で黙って続けると権威が user stack に戻る。
    if (!THREAD::ledger_accessor::restore_caller_return_authority(
            thread, thread.call_stack.depth - 1,
            ret_pc, ret_sp, ret_privileged))
      BOARD::panic("call return authority missing");

    // 台帳の値を権威として強制反映 (user stack の header からの読み戻し値は上書き)
    context->sp = (FRAME *)ret_sp;
    ARCH::set_priv(*context, ret_privileged);
    ARCH::set_entry(*context->sp, ret_pc, ARCH::frame_lr(*context->sp));

  }

  *frame = context->sp;
  if (is_call) {
    thread.call_stack.call_count--;
    const uint32_t restore_index = thread.call_stack.call_count;
    thread.call_stack.current_call_object = thread.call_stack.caller_object;
    thread.call_stack.current_call_generation = thread.call_stack.caller_generation;
    thread.call_stack.caller_object =
        thread.call_stack.identity[restore_index].previous_caller_object;
    thread.call_stack.caller_generation =
        thread.call_stack.identity[restore_index].previous_caller_generation;
  }
  const uint8_t caller_via = thread.call_stack.depth > 1
      ? thread.ledger[thread.call_stack.depth - 2].via
      : 0;
  const bool caller_is_dispatch = caller_via == LEDGER_DISPATCH;
  thread.call_stack.top = previous;
  thread.call_stack.depth--;
  if (restore) {
    thread.native_route = is_native_activation(
        thread.current_kind(), thread.current_object(),
        thread.current_handler_object(), thread.current_handler_entry());
  }

  // 戻り窓は保存値を使わず、直前 activation と caller object の現在行から解決する。
  const uint32_t caller_obj = thread.call_stack.call_count == 0
      ? thread.base_object
      : thread.call_stack.current_call_object;
  // 戻り先が特権なら窓は要らない (特権は窓に制限されない)。非特権のときだけ、同じ窓なら省いて戻す。
  const auto window = native::resolve_return_region_window(
      kernel_object_instance, caller_via, LEDGER_DISPATCH, caller_obj);
  ARCH::set_region_window(*context, window.base, window.limit);
  if (!caller_is_dispatch && is_context_unprivileged(context))
    dispatch_switch_caller_protection<ARCH>(caller_obj, core);
  return true;
}

template <>
SHIZUKU_HOT SHIZUKU_SVC_RAM void KERNEL::call_unwind(KERNEL::THREAD &thread, KERNEL::CONTEXT *context,
                                     KERNEL::FRAME **frame, uintptr_t count,
                                     core_arg_t<ARCH> core) {
  // 途中の段は再開しない。最後に落とす段の caller だけが走り出す。2 段以上を一度に落とす
  // 巻き戻しは callee が自分の意思で戻らないので、再開の出口でレジスタを消す (scrub)。
  const bool scrub = count > 1;
  for (uintptr_t index = 0; index < count; ++index)
    call_frame_pop(thread, context, frame, index + 1 == count, scrub, core);
}

// 通常 CALL と方法記述子の直接 call が共有する前半。台帳段を via (LEDGER_CALL か
// LEDGER_DESCRIPTOR_CALL) で積み、戻りの床を積む前の深さに置く。呼び先の入口・引数・保護は
// 呼び出し側が決める。
template <>
SHIZUKU_HOT SHIZUKU_SVC_RAM kernel_error KERNEL::enter_call(KERNEL::THREAD &thread, KERNEL::CONTEXT *context,
                                KERNEL::FRAME **frame,
                                const call_request &request, uint8_t via,
                                core_arg_t<ARCH> core) {
  // ★偽装防止 (指摘4): 一般 call_request から KERNEL_OBJECT 種別や
  //   m_object_svc_handler_object を名乗ることは拒否する。
  if (request.callee_kind == (uint32_t)object_kind::KERNEL_OBJECT ||
      request.callee_object == m_object_svc_handler_object) {
    return kernel_error::BAD_REQUEST;
  }
  if constexpr (!THREAD::IN_PLACE) {
    if (thread.call_stack.call_count >= KERNEL_OBJECT::MAX_DEPTH)
      return kernel_error::NO_STACK;
  }
  const uint32_t unwind_floor = thread.call_stack.depth;
  if (!arch_call_in_place<ARCH>()) {
    // 呼び先の普通の return は svc_dispatch 経由でもう 1 枚 call_frame_push する。
    // その 1 枚ぶんの余白を CALL 時に先取りする (全 arch 共通。2026-10-21 実機で
    // RV32 の OBJECT_DEEP が最深で return を断られ 0xE005 停止したため)。
    // identity の退避先は固定配列 (ARM)。ヘッダ枠方式 (RV32) は上限なし (MAX_DEPTH は上で検査)。
    if (thread.call_stack.call_count >= THREAD::CALL_IDENTITY_CAPACITY)
      return kernel_error::NO_STACK;
    if (!ARCH::call_entry_has_return_room(*context, sizeof(call_frame_header)))
      return kernel_error::NO_STACK;
  }
  // 4A: 最後の 1 枠 (ledger_capacity - 1) は return dispatch 専用に先取り予約する。
  if constexpr (THREAD::IN_PLACE) {
    // 記録は caller の stack 枠: 枠の余白の検査は header_push_of が 1 本で行う。
    if (!header_push_of<ARCH>(thread, *context, **frame, via, unwind_floor))
      return kernel_error::NO_STACK;
  } else {
    if (unwind_floor > UINT16_MAX || thread.ledger == nullptr ||
        unwind_floor + 1u >= thread.ledger_capacity ||
        !call_frame_push(thread, context, frame))
      return kernel_error::NO_STACK;
  }
  if (!arch_call_in_place<ARCH>())
    thread.call_stack.identity[thread.call_stack.call_count] = {
        thread.call_stack.caller_object, thread.call_stack.caller_generation};
  auto &entry = thread.ledger_top_mut();
  if constexpr (THREAD::IN_PLACE) {
    // 明示特殊化の本体は template ではなく、捨てた枝も型検査される (RP2040 の台帳項目には generation が無い)。
    // 記録の書出しは dependent な native:: の template に包む。
    native::write_call_record(thread, entry, request, via, unwind_floor);
    thread.native_route = (request.parent_handler_entry == 0 ||
                           request.parent_handler_object == m_object_svc_handler_object);
    return kernel_error::OK;
  }
  entry.object = request.callee_object;
  entry.handler_object = request.parent_handler_object;
  entry.handler_entry = request.parent_handler_entry;
  entry.kind = (uint8_t)request.callee_kind;
  entry.via = via;
  entry.unwind_floor = (uint16_t)unwind_floor;
  thread.call_stack.caller_object = thread.call_stack.call_count == 0
                                        ? thread.base_object
                                        : thread.call_stack.current_call_object;
  thread.call_stack.caller_generation = thread.call_stack.call_count == 0
                                            ? thread.call_stack.base_object_generation
                                            : thread.call_stack.current_call_generation;
  thread.call_stack.current_call_object = request.callee_object;
  thread.call_stack.current_call_generation = request.callee_generation;
  thread.call_stack.call_count++;
  thread.native_route = (request.parent_handler_entry == 0 ||
                         request.parent_handler_object == m_object_svc_handler_object);
  return kernel_error::OK;
}

template <>
SHIZUKU_SVC_RAM kernel_error KERNEL::do_call(KERNEL::THREAD &thread, KERNEL::CONTEXT *context,
                             KERNEL::FRAME **frame,
                             const call_request &request,
                             core_arg_t<ARCH> core) {
  if (request.entry_pc == 0)
    return kernel_error::BAD_REQUEST;
  if (!ARCH::region_range_representable(request.region_base, request.region_limit))
    return kernel_error::BAD_REQUEST;
#if defined(SHIZUKU_DEEP_DIAG)
  shizuku_push_diag_kind = 1; // do_call 経由の push
#endif
  const bool callee_privileged = (request.protection & PROTECTION_UNPRIVILEGED) == 0;
  if (!native::fixed_window_callee_fits<ARCH>(thread, *context, callee_privileged))
    return kernel_error::NO_STACK;
  const kernel_error error = enter_call(thread, context, frame, request, LEDGER_CALL, core);
  if (error != kernel_error::OK)
    return error;
  native::enter_fixed_window<ARCH>(thread, *context, **frame, callee_privileged);
  // 戻り口は常にカーネルの 1 本。撃つ svc は同じでも、そこから出たときの**種別**で
  // 「プリミティブとしての巻き戻し」か「メソッドが戻った知らせ」かが決まる
  // (発行側が戻り口を選ぶ必要は無い)。
  native::set_callee_entry<ARCH>(**frame, request.entry_pc, request.callee_object);
  ARCH::set_args(**frame, request.args);
  ARCH::set_priv(*context, (request.protection & PROTECTION_UNPRIVILEGED) == 0);
  ARCH::set_region_window(*context, request.region_base, request.region_limit);
  dispatch_switch_callee_protection<ARCH>(*context, **frame, request.callee_object,
                                         (request.protection & PROTECTION_UNPRIVILEGED) == 0, core);
  return kernel_error::OK;
}

// ---------------------------------------------------------------------------
//  svc の処理を呼び出し元の立場と番号ごとに分けたもの。svc_dispatch はこれらを順に
//  判定して呼ぶ薄い振り分けで、arch の例外入口 (RV32) は番号の表から同じ関数へ直接入る
//  (svc_native_route と svc_entry を使う)。どちらから入っても結果は同じ。
// ---------------------------------------------------------------------------

// 呼び出し元が root KernelObject 宛ての native API を撃てる立場か (svc_native_route) は
//   kernel.hpp に inline で置く: kobj 本人を除き、未登録または root 宛てを native とする。

// CHECKS_USER_POINTERS の arch は、非特権の呼び手が渡した範囲を読む前に判定へ通す。
namespace {
template <class A, class Context>
[[gnu::always_inline]] inline bool caller_may_read(const Context &context, uintptr_t address, uintptr_t bytes) {
  if constexpr (A::CHECKS_USER_POINTERS)
    return A::caller_may_access(context, address, bytes, false);
  else
    return true;
}
} // namespace

// 呼び出し元が登録済み kernel object 本人のとき: 番号は primitive の番号空間 (CALL / RETURN /
// SWITCH / GRANT)。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM void KERNEL::svc_primitive(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  THREAD &thread = current_thread_for(*this, core);
  FRAME *frame = context->sp;
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_phase(411);
#endif
  const uintptr_t number = ARCH::arg(*frame, 0);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_primitive_number((uint32_t)number);
#endif
  switch ((primitive)number) {
  case primitive::CALL: {
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_call_enter((uint32_t)context->sp, (uint32_t)frame);
#endif
    const call_request *pointer = (const call_request *)ARCH::arg(*frame, 1);
    if (pointer == nullptr) {
      ARCH::set_result(*frame, (uintptr_t)kernel_error::BAD_REQUEST, 0);
      break;
    }
    if constexpr (ARCH::CHECKS_USER_POINTERS) {
      if (!caller_may_read<ARCH>(*context, (uintptr_t)pointer, sizeof(call_request))) {
        ARCH::set_result(*frame, (uintptr_t)kernel_error::BAD_REQUEST, 0);
        break;
      }
    }
    const call_request request = *pointer;
    const kernel_error error = do_call(thread, context, &frame, request, core);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_call_leave((uint32_t)context->sp, (uint32_t)frame);
#endif
    if (error != kernel_error::OK)
      ARCH::set_result(*frame, (uintptr_t)error, 0);
    break;
  }
  case primitive::RETURN: {
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_return_enter((uint32_t)context->sp, (uint32_t)frame);
#endif
    uintptr_t count = ARCH::arg(*frame, 1);
    const uintptr_t value = ARCH::arg(*frame, 2);
    const uintptr_t error = ARCH::arg(*frame, 3);
    const uint32_t depth = thread.call_stack.depth;
    const uintptr_t target_arg = ARCH::arg(*frame, 4);
    const uint32_t floor = current_unwind_floor();
    uint32_t target_depth;
    if (target_arg == RETURN_STUB_MARKER) {
      const auto request = resolve_return_stub(depth);
      target_depth = request.target_depth;
      count = request.count;
    } else if (target_arg > UINT32_MAX) {
      ARCH::set_result(*frame, (uintptr_t)kernel_error::DEPTH_MISMATCH,
                       depth);
      break;
    } else {
      target_depth = (uint32_t)target_arg;
    }
    const kernel_error validation = validate_return_depth(
        depth, floor, target_depth, count);
    if (validation != kernel_error::OK) {
      ARCH::set_result(*frame, (uintptr_t)validation, depth);
      break;
    }
    call_unwind(thread, context, &frame, count, core);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_return_leave((uint32_t)context->sp, (uint32_t)frame);
#endif
    ARCH::set_result(*frame, error, value);
    break;
  }
  case primitive::SWITCH: {
    if (native::defer_thread_switch<ARCH>(core)) return;
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_primitive_stage(417);
#endif
    const kernel_error error = do_switch((uint32_t)ARCH::arg(*frame, 1));
    ARCH::set_result(*frame, (uintptr_t)error, 0);
    break;
  }
  case primitive::GRANT: {
    if (native::defer_thread_switch<ARCH>(core)) return;
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
    shizuku_boot_trace_primitive_stage(418);
#endif
    const uint32_t target = (uint32_t)ARCH::arg(*frame, 1);
    const uint32_t cycles = (uint32_t)ARCH::arg(*frame, 2);
    ARCH::set_result(*frame, (uintptr_t)kernel_error::OK,
                     (uintptr_t)grant_end::YIELDED);
    const kernel_error error = do_grant(target, cycles);
    if (error != kernel_error::OK)
      ARCH::set_result(*frame, (uintptr_t)error, 0);
    break;
  }
  case primitive::WAIT_IRQ: {
    if constexpr (TASK_COUNT == 1) { // 受付を持てない板 (コードも残さない)
      ARCH::set_result(*frame, (uintptr_t)kernel_error::BAD_REQUEST, SOURCE_NONE);
    } else {
      if (native::defer_thread_switch<ARCH>(core)) return;
      irq_wait(*frame, dispatch_core_index<ARCH, BOARD>(core));
    }
    break;
  }
  case primitive::DONATE: {
    if constexpr (TASK_COUNT == 1) {
      ARCH::set_result(*frame, (uintptr_t)kernel_error::BAD_REQUEST, 0);
    } else {
      if (native::defer_thread_switch<ARCH>(core)) return;
      const uint32_t target = (uint32_t)ARCH::arg(*frame, 1);
      ARCH::set_result(*frame, (uintptr_t)kernel_error::OK, 0);
      const kernel_error error = task_donate(target, dispatch_core_index<ARCH, BOARD>(core));
      if (error != kernel_error::OK)
        ARCH::set_result(*frame, (uintptr_t)error, 0);
    }
    break;
  }
  case primitive::YIELD: {
    if (native::defer_thread_switch<ARCH>(core)) return;
    if (TASK_COUNT > 1 && task_end_donation(dispatch_core_index<ARCH, BOARD>(core))) {
      ARCH::set_result(*frame, (uintptr_t)kernel_error::OK, 1);
      break;
    }
    const bool lent = grant_active_for(*this, core);
    ARCH::set_result(*frame, (uintptr_t)kernel_error::OK, (uintptr_t)lent);
    if (lent)
      grant_unwind(grant_end::YIELDED);
    break;
  }
  default:
    BOARD::panic("unknown kernel primitive");
    break;
  }
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_primitive_stage(425);
#endif
}

// ---- trap 内で直接処理する native API (O(1)、待たない、ループしない) --------------------
// 前提: svc_native_route() (未登録または root 宛て、呼び出し元は kobj 本人でない)。
// 戻り値 true = 処理した (応答を書いた)、false = kobj へ回す。

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_get_current(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  ARCH::set_result(*context->sp, (uintptr_t)object_error::OK,
                   current_object(current_thread_id_for(*this, core)));
  return true;
}

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_get_time(KERNEL::CONTEXT *context, core_arg_t<ARCH>) {
  native::get_time<BOARD, ARCH>(*context->sp);
  return true;
}

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_get_caller(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  ARCH::set_result(*context->sp, (uintptr_t)object_error::OK,
                   caller_object(current_thread_id_for(*this, core)));
  return true;
}

// YIELD (8): CPU を渡してくれた相手 (grant 段の先頭の貸し手) へ返す。O(1)。
//   grant_unwind(YIELDED) で貸し手の応答 (OK, YIELDED) が書かれ、自分の応答 (OK, 0) は
//   次に実行権を貰って再開したときのために先に置いておく。
//   grant 段が無い (貸し手が居ない = 起点のスレッド) ときは、起点のスレッドがスケジューラ役
//   なので従来どおり kobj の schedule() へ転送する (false)。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_yield(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  // 代理実行で走っている持ち主の YIELD は「解放した」の合図 (頼んだ側へ戻る)。
  if (TASK_COUNT > 1 && m_donations[dispatch_core_index<ARCH, BOARD>(core)] != 0) {
    if (native::defer_thread_switch<ARCH>(core)) return true;
    // ★応答は「処理した」と決まってから書く。false なら番号の引数を残したまま下へ進む。
    FRAME *frame = context->sp;
    if (task_end_donation(dispatch_core_index<ARCH, BOARD>(core))) {
      ARCH::set_result(*frame, (uintptr_t)object_error::OK, 0);
      return true;
    }
  }
  if (!grant_active_for(*this, core)) {
    // 高い task の根の YIELD は「待ちに入る」(schedule() は優先度 0 の task の根からだけ)。
    const uint32_t c = dispatch_core_index<ARCH, BOARD>(core);
    if (m_priority[c] == 0)
      return false;
    ARCH::set_result(*context->sp, (uintptr_t)object_error::OK, 0);
    m_task_request[c][m_priority[c]].until_us = 0;
    m_task_request[c][m_priority[c]].wait = 1;
    m_task_requests[c] = 1;
    ARCH::pend_context_switch();
    return true;
  }
  if (native::defer_thread_switch<ARCH>(core)) return true;
  ARCH::set_result(*context->sp, (uintptr_t)object_error::OK, 0);
  grant_unwind(grant_end::YIELDED);
  return true;
}

// EXIT_METHOD (2) / FORWARD_CHILD_EXIT (27): 戻り先の絶対深さ d を検証して
//   current_depth - d 段を落とす。27 は専用 HANDLER からだけ (parent_ledger 権限)。
//   a1 = d, a2 = value, a3 = error。非 KOBJ の return stub (a4 = RETURN_STUB_MARKER、2 のみ) は
//   d を持たないので、台帳の unwind floor (= 呼び先を積む前の深さ) を d とする。
//   検査は primitive RETURN と同じ (validate_return_depth)。弾いたら 1 枚も落とさず
//   UNWIND_REJECTED + kernel_error を呼び出し元へ返す (従来の exit_method の reply と同じ)。
//   従来は dispatch 段が 1 枚積まれていたため d == current_depth も通ったが、今は段が
//   無いので d >= current_depth は DEPTH_MISMATCH で弾く。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_exit(KERNEL::CONTEXT *context, bool forward, core_arg_t<ARCH> core) {
  THREAD &thread = current_thread_for(*this, core);
  // ヘッダ枠方式 (RV32) の本体は native_call.hpp (例外入口が 1 関数に展開するものと同じ)。
  if (arch_call_in_place<ARCH>()) {
    const native::status result =
        forward ? native::exit_in_place<KERNEL, KERNEL_OBJECT, true>(
                      *this, kernel_object_instance, thread, *context, core)
                : native::exit_in_place<KERNEL, KERNEL_OBJECT, false>(
                      *this, kernel_object_instance, thread, *context, core);
    if (result == native::status::CORRUPT)
      BOARD::panic("call ledger count underflow");
    return result == native::status::DONE;
  }
  FRAME *frame = context->sp;
  if (forward) {
    // 出どころ確認。発行元の段 (台帳の最上段、dispatch 段は積まれていない) が専用 HANDLER で、
    // root kobj 本人ではないこと。従来の forward_child_exit は dispatch 段の 1 つ下
    // (ledger_entry(thread, 1)) を見ていた。
    const bool from_handler =
        thread.call_stack.depth != 0 &&
        thread.ledger_top().kind == (uint8_t)object_kind::HANDLER &&
        thread.ledger_top().object != m_object_svc_handler_object;
    if (!svc_permission_allows((uintptr_t)object_api::FORWARD_CHILD_EXIT,
                               !is_context_unprivileged(context), false,
                               from_handler)) {
      ARCH::set_result(*frame, (uintptr_t)object_error::NOT_PRIVILEGED, 0);
      return true;
    }
  }
  const uint32_t depth = thread.call_stack.depth;
  const uint32_t floor = current_unwind_floor();
  const bool from_stub = !forward && ARCH::arg(*frame, 4) == RETURN_STUB_MARKER;
  const uintptr_t d = from_stub ? (uintptr_t)floor : ARCH::arg(*frame, 1);
  // スレッドの最外のメソッドが戻ったとき (d == 0 かつ呼出し段なし) は「スレッドの
  // 終わり」で、次のスレッドの選び方に踏み込むので kobj の exit_thread に任せる
  // (EXIT_THREAD が trap 内に入るまでは従来経路)。
  if (d == 0 && thread.call_stack.call_count == 0)
    return false;
  const uint32_t target = (uint32_t)d;
  const uintptr_t count = target < depth ? depth - target : 0;
  const kernel_error validation =
      validate_return_depth(depth, floor, target, count);
  if (validation != kernel_error::OK) {
    ARCH::set_result(*frame, (uintptr_t)object_error::UNWIND_REJECTED,
                     (uintptr_t)validation);
    return true;
  }
  const uintptr_t value = ARCH::arg(*frame, 2);
  const uintptr_t error = ARCH::arg(*frame, 3);
  call_unwind(thread, context, &frame, count, core);
  ARCH::set_result(*frame, error, value);
  return true;
}

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_exit_method(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  return svc_exit(context, false, core);
}

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_forward_child_exit(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  return svc_exit(context, true, core);
}

// CALL_METHOD (4): a1 = オブジェクト ID, a2 = メソッド番号, a3 = 引数。
//   kobj の中継 (call_method → primitive CALL) をやめ、m_objects[id].methods[method] を
//   O(1) で引いて呼び先へ直接入る。台帳段は本当の呼び出し元の上に積まれるので、
//   呼び先から見た GET_CALLER_OBJECT は呼び出し元そのものになる。
//   エラーの種類・順序は BAD_OBJECT → NOT_PRIVILEGED → BAD_METHOD → UNDECLARED_METHOD →
//   NO_STACK。応答は (error, 0)。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_call_method(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  THREAD &thread = current_thread_for(*this, core);
  // ヘッダ枠方式 (RV32) の本体は native_call.hpp (例外入口が 1 関数に展開するものと同じ)。
  if (arch_call_in_place<ARCH>()) {
    native::call_method_in_place(*this, thread, *context, kernel_object_instance, core);
    return true;
  }
  FRAME *frame = context->sp;
  call_request request{};
  const object_error lookup = kernel_object_instance.method_call_request(
      ARCH::arg(*frame, 1), ARCH::arg(*frame, 2), thread.identity_object(), request);
  if (lookup != object_error::OK) {
    ARCH::set_result(*frame, (uintptr_t)lookup, 0);
    return true;
  }
  if (thread.call_stack.call_count >= KERNEL_OBJECT::MAX_DEPTH) {
    ARCH::set_result(*frame, (uintptr_t)object_error::NO_STACK, 0);
    return true;
  }
  request.args[0] = ARCH::arg(*frame, 3);
  const kernel_error entered = do_call(thread, context, &frame, request, core);
  // 入れなかったときは台帳に段が残らない (frame もそのまま = 呼び出し元の svc フレーム)。
  if (entered != kernel_error::OK)
    ARCH::set_result(*frame, (uintptr_t)(entered == kernel_error::NO_STACK
                                             ? object_error::NO_STACK
                                             : object_error::BAD_OBJECT),
                     0);
  return true;
}

// RUN_FOR (9): a1 = スレッド ID, a2 = クロック数。GRANT をそのまま撃つ。
//   応答は貸し手が戻ったときに grant_unwind が (OK, grant_end) で書く。先に既定値
//   (OK, YIELDED) を置いておく点は primitive GRANT と同じ。貸せなかったときの
//   変換は従来どおり: GRANT_TOO_SMALL → NO_TIME (こちらに配れる持ち分が無い。
//   NOT_RUNNABLE と区別しないとスケジューラが空回りする)、それ以外 → NOT_RUNNABLE。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_run_for(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  if (native::defer_thread_switch<ARCH>(core)) return true;
  FRAME *frame = context->sp;
  // 引数は応答の既定値を置く前に読む (応答は同じ a0/a1 に載る)。
  const uint32_t target = (uint32_t)ARCH::arg(*frame, 1);
  const uint32_t cycles = (uint32_t)ARCH::arg(*frame, 2);
  ARCH::set_result(*frame, (uintptr_t)object_error::OK, (uintptr_t)grant_end::YIELDED);
  const kernel_error granted = do_grant(target, cycles);
  if (granted != kernel_error::OK)
    ARCH::set_result(*frame,
                     (uintptr_t)(granted == kernel_error::GRANT_TOO_SMALL
                                     ? object_error::NO_TIME
                                     : object_error::NOT_RUNNABLE),
                     0);
  return true;
}

// SET_BUDGET (12): a1 = スレッド ID, a2 = クロック数。範囲外は黙って何もしない。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_set_budget(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  FRAME *frame = context->sp;
  kernel_object_instance.set_budget(ARCH::arg(*frame, 1), ARCH::arg(*frame, 2));
  ARCH::set_result(*frame, (uintptr_t)object_error::OK, 0);
  return true;
}

// CALL_METHOD_DESCRIPTOR (33): 記述子の世代照合と台帳段 (via = LEDGER_DESCRIPTOR_CALL)。
//   直接経路の本体は native_call.hpp (例外入口が 1 関数に展開する
//   ものと同じ)。ヘッダ枠方式でない ARCH (ARM) は do_call 経由 (引数は a2 の 1 個だけ)。
//   Region grants can change after descriptor creation. The live trusted window is used,
//   while keeping authorization out of the O(1) call path.
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM bool KERNEL::svc_call_descriptor(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  if (!arch_call_in_place<ARCH>()) {
    // ヘッダ枠方式でない ARCH (ARM): 記述子の検査は同じ (index・持ち主の世代・呼び先の version)、
    //   入場は CALL_METHOD と同じ do_call を通す。引数は a2 → 呼び先の a0 (ARM の svc ABI は
    //   a0..a4 だけなので a3 以降は載せない)。
    THREAD &thread = current_thread_for(*this, core);
    FRAME *frame = context->sp;
    KERNEL_OBJECT::descriptor_snapshot desc;
    const auto lookup = kernel_object_instance.resolve_method_descriptor(
        thread.identity_object(), (uint32_t)ARCH::arg(*frame, 1), thread.identity_generation(),
        desc);
    if (lookup != object_error::OK) {
      ARCH::set_result(*frame, (uintptr_t)lookup, 0);
      return true;
    }
    if (thread.call_stack.call_count >= KERNEL_OBJECT::MAX_DEPTH) {
      ARCH::set_result(*frame, (uintptr_t)object_error::NO_STACK, 0);
      return true;
    }
    call_request request =
        kernel_object_instance.callee_request(desc.view.id, desc.target_entry);
    request.args[0] = ARCH::arg(*frame, 2);
    const kernel_error entered = do_call(thread, context, &frame, request, core);
    if (entered != kernel_error::OK)
      ARCH::set_result(*frame, (uintptr_t)(entered == kernel_error::NO_STACK
                                               ? object_error::NO_STACK
                                               : object_error::BAD_DESCRIPTOR),
                       0);
    return true;
  }
#if defined(SHIZUKU_DEEP_DIAG)
  shizuku_push_diag_kind = 3; // CALL_METHOD_DESCRIPTOR 経路 (riscv のみ)
#endif
  native::call_descriptor_in_place(*this, current_thread_for(*this, core), *context, kernel_object_instance, core);
  return true;
}

// 親ハンドラ (root KernelObject か専用ハンドラ) への配送: dispatch 段を積み、親ハンドラの
// 入口へ svc の引数を渡して入る。kobj へ回す thread mode の API と、専用の親ハンドラ宛ての
// raw svc (全番号、無加工) がここを通る。
template <> SHIZUKU_HOT SHIZUKU_SVC_RAM void KERNEL::svc_forward(KERNEL::CONTEXT *context, bool service_gate, core_arg_t<ARCH> core) {
  THREAD &thread = current_thread_for(*this, core);
  FRAME *frame = context->sp;
  const bool root_fallback = service_gate || thread.current_handler_entry() == 0;
  const uintptr_t target_entry = root_fallback ? m_object_svc_handler : thread.current_handler_entry();
  const uint32_t target_object = root_fallback ? m_object_svc_handler_object : thread.current_handler_object();
  const bool to_root = (target_object == m_object_svc_handler_object);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_phase(412);
#endif
  const uint32_t unwind_floor = thread.call_stack.depth
                                    ? thread.ledger_top().unwind_floor
                                    : 0;
#if defined(SHIZUKU_DEEP_DIAG)
  shizuku_push_diag_kind = 2; // svc_dispatch の通常 CALL 経路
#endif
  if (unwind_floor > UINT16_MAX ||
      !(arch_call_in_place<ARCH>()
            ? header_push_of<ARCH>(thread, *context, *frame, LEDGER_DISPATCH, unwind_floor)
            : call_frame_push(thread, context, &frame))) {
    // ★この拒否は object_api の呼出しへの答え。object 版 NO_STACK で返し、呼出し元が
    //   「どちらの push で断られたか」を区別しなくて済むようにする (KERNEL_ERROR_MARK は
    //   語彙を持たないエラー用に残す)。
    ARCH::set_result(*frame, (uintptr_t)object_error::NO_STACK, 0);
    return;
  }

#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_phase(413);
#endif

  auto &entry = thread.ledger_top_mut();
  entry.object = target_object;
  entry.kind = to_root ? (uint8_t)object_kind::KERNEL_OBJECT
                       : (uint8_t)object_kind::HANDLER;
  entry.via = LEDGER_DISPATCH;
  // 親ハンドラ自身の親ハンドラは root kernel object。root 自身の親は自身。
  // ★制約 (2026-09-12): 専用ハンドラの親ハンドラは常に Root Kernel Object に設定されるため、
  //   現在の実装における専用ハンドラ階層は「Child → Dedicated Handler → Root」の 1 段限定である。
  //   無制限のハンドラ多段ネストはサポートしない (独立監査指摘)。
  entry.handler_object = m_object_svc_handler_object;
  entry.handler_entry = m_object_svc_handler;
  entry.unwind_floor = (uint16_t)unwind_floor;
  thread.native_route = !to_root;

  uintptr_t args[5];
  for (unsigned index = 0; index < 4; ++index)
    args[index] = ARCH::arg(*frame, index);
  // A return stub cannot know its parent's absolute depth. Its private marker
  // turns the legacy one-pop notification into a return to the actor's floor.
  if (args[0] == (uintptr_t)primitive::RETURN &&
      ARCH::arg(*frame, 4) == RETURN_STUB_MARKER)
    args[1] = unwind_floor;
  args[4] = unwind_floor;

  ARCH::set_entry(*frame, target_entry, ARCH::return_stub());
  ARCH::set_handler_args(*frame, args,
                         ARCH::psp_after_return(*context));
  ARCH::set_priv(*context, true);
  ARCH::set_region_window(*context, 0, 0);
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_phase(414);
#endif
}

template <> SHIZUKU_HOT SHIZUKU_SVC_RAM void KERNEL::svc_dispatch(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
#if defined(SHIZUKU_RP2040) && defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
  shizuku_boot_trace_phase(410);
#endif
  THREAD &thread = current_thread_for(*this, core);
  FRAME *frame = context->sp;
  // Only this privileged internal gate bypasses parent routing. The public
  // objectland raw-SVC path below, including colliding numbers, is unchanged.
  const bool service_gate = ARCH::at_service_gate(*frame);
  if (service_gate) {
    if (is_context_unprivileged(context)) {
      ARCH::set_result(*frame, (uintptr_t)object_error::NOT_PRIVILEGED, 0);
      return;
    }
    const auto id = ARCH::arg(*frame, 0);
    if (id != (uintptr_t)object_api::YIELD && id != (uintptr_t)object_api::RUN_FOR &&
        id != (uintptr_t)object_api::SLEEP_US) {
      ARCH::set_result(*frame, (uintptr_t)object_error::UNKNOWN_API, 0);
      return;
    }
  }

  // ★「kernel object 本人であるか」の厳格判定 (指摘3, 指摘4)。
  //   単なる HANDLER ではなく、登録済み kernel object (種別 KERNEL_OBJECT かつ
  //   ID が m_object_svc_handler_object) だけが kernel primitive を直接解釈できる。
  if (!service_gate && thread.current_kind() == (uint32_t)object_kind::KERNEL_OBJECT &&
      thread.current_object() == m_object_svc_handler_object) {
    svc_primitive(context, core);
    return;
  }

  // 親ハンドラへの直接ディスパッチ (O(1)、テーブル検索ゼロ、同期例外中の再帰なし)。
  const uint32_t target_object = service_gate ? m_object_svc_handler_object : thread.current_handler_object();
  const bool to_root = service_gate || thread.current_handler_entry() == 0 ||
                       target_object == m_object_svc_handler_object;

  // 宛先が信頼された root KernelObject かつ mode == svc_mode::handler の同期・有界 native API
  // は trap 内で直接処理し、dispatch frame を積まずに即時復帰する。
  //
  // 重要 (Luna レビュー指摘 1):
  // 移行対象外の mode == svc_mode::thread は、trap 内で先行して属性・権限検査を行わず、
  // 既存の KOBJ actor dispatch 経路へそのまま通す (先行拒絶の禁止)。
  // また、専用親ハンドラ宛て (to_root == false) の raw SVC は全 ID で親ハンドラへ無加工配送される。
  if (to_root) {
    // 番号 → 密な種別の表引き (O(1))。その種別の switch は密な連番なのでジャンプ表になる。
    // RV32 の例外入口はこの振り分けを使わず、同じ番号の表から各 svc_* へ直接入る。
    switch (trap_api_of(ARCH::arg(*frame, 0))) {
    case trap_api::NONE:
      break;
    case trap_api::GET_CURRENT:
      svc_get_current(context, core);
      return;
    case trap_api::GET_TIME:
      svc_get_time(context, core);
      return;
    case trap_api::GET_CALLER:
      svc_get_caller(context, core);
      return;
    case trap_api::YIELD:
      if (svc_yield(context, core)) return;
      break;
    case trap_api::EXIT_METHOD:
      if (svc_exit_method(context, core)) return;
      break;
    case trap_api::FORWARD_CHILD_EXIT:
      if (svc_forward_child_exit(context, core)) return;
      break;
    case trap_api::CALL_METHOD:
      svc_call_method(context, core);
      return;
    case trap_api::RUN_FOR:
      svc_run_for(context, core);
      return;
    case trap_api::SET_BUDGET:
      svc_set_budget(context, core);
      return;
    case trap_api::CALL_DESCRIPTOR:
      svc_call_descriptor(context, core);
      return;
    }
  }

  svc_forward(context, service_gate, core);
}

// 最低優先度の遅延例外 = 実行権の強制巻き取り。ここへ来た時点で全ての割り込みは
// 捌けており、syscall の途中でもない (優先度規約が保証する)。
// ★発火が余分でも壊れないようにガードは自己安定型にしてある — 早期復帰と期限が
//   競っても「もう貸していない / まだ期限前」なら何もしないで戻るだけ。
template <> SHIZUKU_SVC_RAM void KERNEL::pendsv_dispatch(KERNEL::CONTEXT *context, core_arg_t<ARCH> core) {
  // CTX_SAVE has completed before any current/state/claim mutation. Replaying a
  // deferred SVC here keeps the outgoing thread pinned until its registers are
  // safe, including YIELD's publication of READY on the other core.
  const auto scrub = []<class A, class B, class Context, class Core>(Context *context, Core core_val) {
    if constexpr (A::HAS_RESUME_SCRUB) {
      A::scrub_on_resume(*context, dispatch_core_index<A, B>(core_val));
    }
  };
  (void)scrub.template operator()<ARCH, BOARD>(context, core);
  const auto replay = []<class A, class Core>(Core core_val) {
    if constexpr (arch_has_core_num<A>) {
      return A::take_deferred_svc(core_val);
    } else if constexpr (requires { A::take_deferred_svc(); }) {
      return A::take_deferred_svc();
    } else {
      return false;
    }
  };
  if (replay.template operator()<ARCH>(core)) {
    svc_dispatch(context, core);
  }
  const uint32_t core_idx = dispatch_core_index<ARCH, BOARD>(core);
  task_take_requests(core_idx);
  task_state &task = current_task(core_idx);
  grant_charge_on(core_idx);
  // 高い task の根が終わった (EXIT_THREAD) ら task を廃止する。
  if (m_priority[core_idx] != 0 && task.lender == 0 &&
      current_thread_for(*this, core).is_state(THREAD::state_t::TERMINATED)) {
    task.flags = 0;
    task_drop_donations(core_idx, m_priority[core_idx]);
    // 文脈はこの PendSV の入口で退避済み。持ち主を残すと記憶が回収できない。
    __atomic_store_n(&m_lend[current_thread_id_for(*this, core)].owner, (uint8_t)0, __ATOMIC_RELEASE);
  }
  // 走っている間に (別コアから) 止められた高い task の根。締切を過ぎた眠りを回し続けさせない。
  if (m_priority[core_idx] != 0 && task.lender == 0 &&
      current_thread_for(*this, core).is_state(THREAD::state_t::SUSPENDED))
    task.flags = (uint8_t)(task.flags | TASK_HELD);
  task_service(core_idx);
  const bool expired =
      task.lender != 0 && deadline_passed(m_lend[task.lender - 1u], task.used);
  // ★時計を引く側 (m_donor) のずれも乗り換えとして扱う。代理を頼んだ側が上限を使い切り、今の task が
  //   そのまま最高になると m_priority は変わらない。放っておくと次の補充まで下限の刻みを張り続け、
  //   SysTick とこの PendSV がコアの時間の大半を取る。
  const uint32_t chosen = task_select(core_idx);
  const bool preempt = chosen != m_priority[core_idx] || chosen != m_donor[core_idx];
  if (!expired && !preempt) {
    m_switch_pending[core_idx] = false;
    arm_timer();
    task_program_alarm(core_idx);
    return;
  }
  // ★借り手がオブジェクトランドのハンドラの中に居るか、このコアが共有表の錠を持っているなら、
  //   取り上げを見送る。kernel object の実行中でも錠の外なら取り上げる (sleep_us や schedule() の
  //   空回りに期限が効くように)。取り上げた kobj のスレッドはこのコアに固定する (grant_unwind)。
  if (current_thread_for(*this, core).current_kind() == (uint32_t)object_kind::HANDLER ||
      m_table_held[core_idx]) {
    // 時計を期限の少し手前へ戻し、一番内側だけに次の見回りまでの時間を与える。外側と同じ期限なら
    // この段を外すときに時計を期限へ戻すので (LEND_GRACE)、外側も続けて切れる。
    if (expired) {
      lend_record &innermost = m_lend[task.lender - 1u];
      innermost.flags |= LEND_GRACE;
      task.used = innermost.deadline - GRANT_RETRY_CYCLES;
    }
    m_switch_pending[core_idx] = preempt;
    arm_timer();
    task_program_alarm(core_idx);
    return;
  }
  m_switch_pending[core_idx] = false;
  if (expired)
    grant_unwind(grant_end::EXPIRED);
  task_reschedule(core_idx);
}

} // namespace shizuku

// 戻り口の巻き戻しが弾かれたときの落ち先。
//   a0 = kernel_error, a1 = 実際の深さ
// ★panic しない。段数の申告はオブジェクト側の責任なので、間違えた者だけが止まるべきで、
//   系全体を道連れにするのは方針として誤り (I-9)。記録を残してこのスレッドを隔離する。
// ★ここへ来る典型的な原因は「スタックが尽きて戻ることすらできない」なので、
//   **印字してはいけない** — printf は数百バイト使うので、その場で PSPLIM を
//   割って HardFault になり、一番情報の少ない壊れ方をする (実際に踏んだ)。
//   記録だけ残して止まり、報告は余裕のある側 (フォールトハンドラや他スレッド) に任せる。
extern "C" {
volatile uintptr_t shizuku_return_stub_failure_error;
volatile uintptr_t shizuku_return_stub_failure_depth;
volatile uint32_t shizuku_return_stub_failure_count;
}

extern "C" [[noreturn]] void shizuku_return_stub_failed(uintptr_t error,
                                                        uintptr_t depth) {
  shizuku_return_stub_failure_error = error;
  shizuku_return_stub_failure_depth = depth;
  shizuku_return_stub_failure_count = shizuku_return_stub_failure_count + 1;
  // TODO(Phase 2b): SWITCH を撃って他スレッドへ譲り、このスレッドだけを隔離する。
  while (true) {
  }
}
