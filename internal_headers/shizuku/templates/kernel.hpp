#ifndef SHIZUKU_TEMPLATES_KERNEL_HPP
#define SHIZUKU_TEMPLATES_KERNEL_HPP
#include <cstdint>
#include "shizuku/kernel_abi.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/core_num.hpp"
#include "shizuku/templates/thread.hpp"

namespace shizuku::selftest {
// host 試験が task 時計と貸し出しの記録を直接読み書きするための口 (tests/task_grant_test.cpp)。
struct task_test_access;
}  // namespace shizuku::selftest

namespace shizuku {
namespace templates {

// f(このコアの番号) を、途中で別コアへ移らないようにして呼ぶ。板が irq_save を持てばそれを使う (試験用)。
template <class B, class A, bool MULTI, class F> auto pinned_read(F &&f) {
  if constexpr (MULTI && requires { B::irq_save(); }) {
    const auto saved = B::irq_save();
    auto result = f(B::core_num());
    B::irq_restore(saved);
    return result;
  } else if constexpr (MULTI && requires { A::irq_save(); }) {
    const auto saved = A::irq_save();
    auto result = f(B::core_num());
    A::irq_restore(saved);
    return result;
  } else {
    return f(B::core_num());
  }
}

// ===========================================================================
//  カーネル — 機構だけを持つ層 (docs/record/kernel_v2_record.typ D1 / DESIGN §7)
// ===========================================================================
//  カーネルが知ること: スレッド / 文脈 / 特権 call ledger / 呼び出しフレームの push・pop /
//    実行権
//  カーネルが知らないこと: メソッド表、export、md、svc 番号の意味、そして
//    オブジェクト間の方針。ID/kind は信頼できる復元用状態としてだけ保持する。
//
//  ★★2 つの「svc ハンドラ」は別概念。混ぜないこと:
//    (1) **カーネルの svc ハンドラ** = svc_dispatch。例外文脈 (Handler モード) で
//        走る機構。経路を決め、プリミティブを実行する。番号の意味は持たない
//    (2) **オブジェクトランドの svc ハンドラ** = カーネルオブジェクトが持ち、
//        **スレッドモードで**走る方針側。番号を解釈し、担当へ配る
//
//  ★経路は ledger に記録した実行主体で決まる (I-1):
//      PLAIN / HANDLER → 親ハンドラへ dispatch
//      登録済み KOBJ   → KOBJ 本人が kernel primitive を解釈
//    ★段数のパリティでも ID でもない (2026-09-05)。パリティは「ハンドラ =
//      カーネルオブジェクト」を仮定するのでマルチ ABI で崩れ、ID の決め打ちは
//      kobj の差し替え・多重化を禁じる。種別は独立した値として持つ。
//    種別を書けるのはカーネルだけ (遷移のたびにフレームへ退避して読み戻す) なので
//    偽装はできない。どのオブジェクトがどの種別かという台帳は持たない — 呼び出しの
//    たびに kobj が call_request で申告する (PORT §3.1)。
//
//  ★RETURN を解釈できるのは登録済み KOBJ だけ。dispatch 先へ呼出し鎖の unwind floor
//    を第 5 引数で渡す。exit API は絶対戻り深さ d を指定し、KOBJ が現在深さとの差を
//    RETURN count にして撃つ。kernel は ledger の floor を越えないことを検査する。
template <typename CPU_MANAGER_T, typename MEMORY_MANAGER_T>
class kernel {
public:
  using CPU_MANAGER = CPU_MANAGER_T;
  using MEMORY_MANAGER = MEMORY_MANAGER_T;
  using ARCH = typename CPU_MANAGER::ARCH;
  using BOARD = typename CPU_MANAGER::BOARD;
  using CONTEXT = typename ARCH::context_t;
  using FRAME = typename ARCH::exception_frame_t;
  using THREAD = thread<CONTEXT>;
  static constexpr uintptr_t CORE_COUNT = CPU_MANAGER::CORE_COUNT;
  // ★「カーネルオブジェクトの ID」はここに無い。ハンドラが何番を名乗るかは
  //   set_object_handler で教えてもらう値であって、カーネルが決める定数ではない。

  // ★スレッドの記憶はカーネルの持ち物ではない。**オブジェクトランドが用意して貸す**
  //   (DESIGN §4.1 ルール 1「オブジェクトが資源を持つ」)。カーネルは渡された記憶を
  //   使うだけで、いくつ作れるかも渡された量が決める。
  //   ★ただし置き場所には条件がある: カーネルの簿記は**非特権から到達できない場所**
  //     でなければ、非特権オブジェクトが他スレッドの文脈を書き換えられてしまう。
  //     所有 (誰が用意するか) と保護 (どこに置くか) は別の話なので、前者は
  //     オブジェクトランドに渡し、後者はここで**検査する** (気をつけるでは守れない)。
  struct thread_record {
    THREAD thread;
    CONTEXT context;
  };

  // 貸し出しの記録。スレッドごとに 1 つ (添字はスレッド番号)。thread には入れない (寸法を変えると
  // 添字の計算が変わり IPC の命令列が動く)。スレッドは貸すと返るまで起きず、同時に貸せる相手は
  // 1 つなので、貸し手につき 1 つで足りる。段数の上限はスレッド数になる。
  struct lend_record {
    uint16_t outer;    // 1 つ外の貸し手 (番号 + 1。0 = 無し)。LENT のときだけ有効
    uint8_t owner;     // このスレッドが鎖に入っている task (owner_code。0 = どこにも無い)
    uint8_t flags;     // LEND_*
    uint32_t deadline; // このスレッドが貸した相手の期限 (task 時計)。LEND_HAS_DEADLINE のときだけ有効
  };
  static_assert(sizeof(lend_record) == 8);
  static constexpr uint8_t LEND_LENT = 1u;          // 貸して待っている (= この鎖の祖先)
  static constexpr uint8_t LEND_HAS_DEADLINE = 2u;  // 落ちていれば無制限
  static constexpr uint8_t LEND_GRACE = 4u;         // 期限切れの取り上げを見送り中

  // task (優先度を持つ実行の単位)。コアごと・優先度ごとに 1 個 (添字が優先度)。優先度 0 は起点の
  // スレッドの task (常に ready、上限なし)。状態を書き換えるのは持ち主のコアの例外 (SVC / PendSV /
  // fault) だけで、外からの依頼は 1 バイトの旗 (m_task_request) と PendSV の起票で渡す。
  // 板が TASK_COUNT を宣言すればその数 (既定 8)。
  static constexpr uint32_t TASK_COUNT = [] {
    if constexpr (requires { BOARD::TASK_COUNT; })
      return (uint32_t)BOARD::TASK_COUNT;
    else
      return 8u;
  }();
  static constexpr uint8_t TASK_CREATED = 1u;
  static constexpr uint8_t TASK_READY = 2u;        // 走りたい
  static constexpr uint8_t TASK_HELD = 4u;         // デバッガが running を止めている
  static constexpr uint8_t TASK_WAKE_PENDING = 8u; // 待ちに入る前に起こされた
  static constexpr uint8_t TASK_IN_WAIT = 16u;     // 根 (受付) が WAIT_IRQ で次の源を待っている
  // ---- 割り込みと NOTIFY の源 (段 4) ----
  // 源はコアごとの固定長の表で、届いた順の並びは表の next でつなぐ (1 つの源は並びに 1 回しか
  // 入らないので、あふれない)。並びと表を書く所は、どこからでも割り込みを止めて書く。
  // task の状態 (ready など) を書くのは今までどおり例外 (SVC / PendSV / fault) だけ。
  static constexpr uint32_t SOURCE_COUNT = [] {
    if constexpr (TASK_COUNT == 1)
      return 1u; // 受付を持てない板は表を置かない (RAM を使わない)
    else if constexpr (requires { BOARD::SOURCE_COUNT; })
      return (uint32_t)BOARD::SOURCE_COUNT;
    else
      return 32u;
  }();
  // 板が IRQ_COUNT と irq_attach などを宣言すれば IRQ を源にできる (宣言なしは NOTIFY だけ)。
  static constexpr uint32_t IRQ_COUNT = [] {
    if constexpr (requires { BOARD::IRQ_COUNT; })
      return (uint32_t)BOARD::IRQ_COUNT;
    else
      return 0u;
  }();
  static constexpr uint32_t SOURCE_NONE = 0xffu; // 源の番号「なし」
  static constexpr uint32_t IRQ_NONE = 0xffu;    // IRQ を持たない源 (NOTIFY 専用)
  static_assert(SOURCE_COUNT * CORE_COUNT < SOURCE_NONE);
  static constexpr uint8_t SOURCE_USED = 1u;
  static constexpr uint8_t SOURCE_QUEUED = 2u;
  static constexpr uint8_t SOURCE_DELETE = 4u;  // 取り出すとき (処理中なら次の WAIT) に空ける
  static constexpr uint8_t SOURCE_EDGE = 8u;    // 塞ぎを外すとき保留を消さない
  static constexpr uint8_t SOURCE_BLOCKED = 16u; // 受付が fault した。塞いだままにする
  struct irq_source {
    uint16_t owner; // 登録したオブジェクト (NOTIFY を出せるのはこれだけ)
    uint8_t task, irq, flags, next;
  };
  struct task_queue {
    uint8_t head, tail; // 届いた順の並び (表の添字)
    uint8_t current;    // 受付が処理している源 (表の添字)
    uint8_t donate;     // 代理実行の相手の優先度 + 1 (0 = なし)
    uintptr_t entry, stack_base, stack_top; // 受付の作り直し (entry = 0 は受付でない)
  };
  struct task_state {
    uint32_t used;    // task 時計: タイマを装填して走った分の累計 [クロック]。折り返す
    uint16_t lender;  // 一番内側の貸し手 (番号 + 1。0 = 貸し出し無し)
    uint16_t running; // この task で今走るスレッド (乗り換えで降りている間だけ意味がある)
    volatile uint8_t flags; // TASK_*
    // 周期ごとの上限 (cap = 0 は上限なし)。left はタイマで数えた**実際に走ったクロック**だけを引く
    // (見送りで used を巻き戻しても left は戻らない)。見送り中に超えた分は負で持ち越す。
    uint32_t cap;
    int32_t left;
    uint32_t period_us;
    uint64_t replenish_us; // 次の周期の頭 (全量補充する時刻)
    uint64_t wake_us;      // 根のスレッドが眠っている締切 (0 = 眠っていない)
  };
  static bool task_throttled(const task_state &task) { return task.cap != 0 && task.left <= 0; }
  // 1 バイトの依頼。ARMv6-M には LDREX が無いので、旗ごとに 1 バイトにして書くだけにする。
  struct task_request {
    volatile uint8_t wake;
    volatile uint8_t wait;
    volatile uint8_t unhold; // HELD を解く (ready は変えない)
    uint64_t until_us; // wait と一緒に渡す締切 (0 = 起こされるまで)。wait より先に書く
  };
  // ---- 段 4 の口 (特権のコードからだけ呼ぶ。コアは割り込みを止めて固定する) ----
  // priority の task の根を受付にする (fault したら同じ stack で entry から作り直す)。
  kernel_error task_receiver(uint32_t priority, uintptr_t entry, uintptr_t stack_base,
                             uintptr_t stack_bytes);
  // このコアの priority の task が無ければ 0、受付なら 2、受付でない task なら 1。
  uint32_t task_kind(uint32_t priority) const;
  // 源を作る (irq = IRQ_NONE は NOTIFY 専用)。戻り値は源の番号、作れなければ -1。
  int irq_register(uint32_t irq, uint32_t owner, uint32_t priority, bool edge);
  // 今のスレッドをいまのコアに固定する (特権の口がコアごとの表を作る間)。戻り値は元の affinity。
  uint32_t pin_current();
  void unpin_current(uint32_t affinity);
  kernel_error irq_unregister(uint32_t source);
  // owner の一致を確かめて、源を届いた順の並びに入れる。別コアの源は断る。
  kernel_error irq_notify(uint32_t source, uint32_t caller);
  // 板の IRQ の入口から呼ぶ: 塞いで並びに入れ、PendSV を起票する。
  void irq_fired(uint32_t irq);
  // このコアの今の task の優先度。
  uint32_t task_priority() const {
    return on_this_core([&](uint32_t core) { return (uint32_t)m_priority[core]; });
  }
  // このコアに優先度 priority (1..7) の task を作り、READY のスレッドを根にする。まだ走らない。
  // カーネルの記憶を書くので特権からだけ呼べる (svc の口は無い)。
  kernel_error task_create(uint32_t priority, uint32_t thread);
  // このコアの task を走れる状態にする (走行中なら次の待ちを 1 回打ち消す)。割り込みからも呼べる。
  kernel_error task_ready(uint32_t priority);
  // 上限 cap [クロック] と周期を決める (cap = 0 は上限なし)。task が走れる状態になる前にだけ呼べる。
  // アラームの無い板では断る。
  kernel_error task_set_limit(uint32_t priority, uint32_t cap, uint32_t period_us);
  // 上限と周期がこの板で通るか。何かを作る前に調べる。
  bool task_limit_ok(uint32_t cap, uint32_t period_us) const;
  // まだ走らせていない task を取り消し、根のスレッド番号を返す (始末は呼び手)。
  // 走らせた後か、源が付いていれば取り消さず 0。
  uint32_t task_abandon(uint32_t priority);
  // このコアの今の task (優先度 1..7) の根のスレッドを until_us (BOARD::time_us の時刻) まで眠らせる。
  // アラームの無い板では false (呼び手は今までどおり回って待つ)。
  bool task_sleep(uint64_t until_us);
  // 板のアラーム割り込みから呼ぶ。起票するだけで、時刻の判断は PendSV がする。
  void task_alarm_fired();
  // 板が別コアからの知らせ (doorbell) を受けたときに呼ぶ。依頼があれば PendSV を起票する。
  void task_kicked();
  static constexpr uint8_t owner_code(uint32_t core, uint32_t priority) {
    return (uint8_t)(((core << 3) | priority) + 1u);
  }
  // スレッド 1 本ぶんに貸してもらうバイト数。記録の表は、貸してもらった領域のスレッド表の後ろに置く。
  static constexpr uintptr_t thread_record_bytes() {
    return sizeof(thread_record) + sizeof(lend_record);
  }
  void set_thread_storage(void *memory, uintptr_t bytes);
  uint32_t thread_count() const { return m_thread_count; }

  // -------------------------------------------------------------------------
  //  呼び出しフレーム — 退避先は**スレッド自身のスタック** (DESIGN §8)
  // -------------------------------------------------------------------------
  //  【幾何】スタックは下へ伸びる。呼び出し元の生スタック境界を X とすると:
  //
  //    低位 ←                                                        → 高位
  //    [ 呼び先が使う ][ 書き換え用フレーム ][ stack arg ][ ヘッダ + 元の例外フレーム ]
  //                    X-total-frame       X-total     X-total+arg       X
  //
  //  ★I-3: 元の例外フレームは 1 バイトも動かさない。退避域の一番上に元の位置のまま
  //    置き、下へ複製するのは書き換え用の作業コピーだけ (FP 拡張フレームの
  //    S0-S15 と乖離させないため)。
  //  ★I-4: 呼び先が復帰した直後の SP が退避域へ食い込んではならない。ISA が復帰時に
  //    SP を追加調整する場合 (ARMv8-M の xPSR bit9 による +4 など) は
  //    ARCH::normalize_frame で作業コピー側の調整を消してから積む。push はその結果を
  //    ARCH::psp_after_return で必ず検算する。
  //  ★識別情報は特権 call ledger に置く。pop は ledger を target depth まで落とす。
  //  ★ARCH::CALL_IN_PLACE (RV32) の全ての ecall はこの幾何を使わない: caller の frame をコピーせず
  //    そのまま呼び先の入口にし、呼出しの記録 (ARCH::call_header_t: 戻り pc・caller の識別・特権・窓・
  //    prev) は caller stub が ecall の前に空けた枠 [sp, sp+32) にカーネルが書く (design notes §5b)。
  //    カーネルが持つのは先頭ヘッダへのポインタ (call_stack.top) と深さだけ。
  struct call_frame_header {
    uintptr_t prev;       // 一つ外側のヘッダのアドレス (0 = 最外)
    uint32_t total_bytes; // 退避域の総バイト数 (8B 境界に丸め済み)
    uint32_t frame_bytes; // 例外フレーム実サイズ
    CONTEXT saved; // 呼び出し元の文脈まるごと (sp を含む = 元フレームの位置)
  };
  using call_ledger_entry = typename THREAD::call_ledger_entry;
  // LEDGER_DESCRIPTOR_CALL は方法記述子の直接 call (CALL_METHOD_DESCRIPTOR) の段。
  // 識別と戻りの扱い (identity の復元) は LEDGER_CALL と同じ。戻りも同じく EXIT_METHOD
  // (svc_dispatch の trap 内処理) が解釈する。
  static constexpr uint8_t LEDGER_CALL = 1, LEDGER_DISPATCH = 2,
                           LEDGER_DESCRIPTOR_CALL = 3;
  void set_thread_ledger(uint32_t id, call_ledger_entry *memory,
                         uint32_t capacity, uint32_t object, uint32_t kind,
                         uint32_t handler_object, uintptr_t handler_entry,
                         uint32_t object_generation = 0);
  uint32_t ledger_size(uint32_t id) const {
    return m_threads[id].thread.call_stack.depth;
  }
  const call_ledger_entry *ledger_entry(uint32_t id, uint32_t from_top) const {
    const THREAD &t = m_threads[id].thread;
    if constexpr (THREAD::IN_PLACE) {
      if (from_top >= t.call_stack.depth) return nullptr;
      const call_ledger_entry *record = THREAD::record_at(t.call_stack.top);
      for (uint32_t step = 0; step < from_top; ++step)
        record = THREAD::record_at(record->prev);
      return record;
    } else {
      return from_top < t.call_stack.depth
                 ? &t.ledger[t.call_stack.depth - 1 - from_top]
                 : nullptr;
    }
  }

  CPU_MANAGER cpu_manager;
  MEMORY_MANAGER memory_manager;

  // 自コアの例外結線とメモリマネージャを初期化する。
  void init();
  // オブジェクトランドの svc ハンドラを据える。系の組み立て (composition) の一部で
  // 実行時 API ではないため、ブート前に 1 回だけ呼ぶ。
  // ★入口だけでなく「そのハンドラが何番のオブジェクトとして走るか」も一緒に
  //   受け取る。カーネルが 0 番と決め打つと、kobj を差し替えられなくなる。
  void set_object_handler(uintptr_t entry_pc, uint32_t object_id);
  // The object layer uses the configured dispatch identity when validating a
  // suspended ledger. This is distinct from its own handler implementation:
  // a board may register a routing wrapper around the kernel object entry.
  uintptr_t object_handler_entry() const { return m_object_svc_handler; }

  // 今の実行をスレッド 0 として採用し、entry へ移る (スレッドスタックへ
  // 切り替えるので戻らない)。★最初の 1 本のスタックも貸してもらう — ここだけ
  //   カーネルが自分で malloc すると「スレッドの記憶は誰のものか」が二枚舌になる。
  [[noreturn]] void bootstrap(void (*entry)(), uintptr_t stack_base,
                              uintptr_t stack_bytes, call_ledger_entry *ledger,
                              uint32_t ledger_capacity);
  // 2 本目以降のコアが自分で呼ぶ。今の実行を **指定されたスレッド** として採用し、
  // entry へ移る。★スレッド 0 を使えないので枠を指定する形になる — 誰をそのコアの
  // 最初の 1 本にするかは方針なので、決めるのはオブジェクトランド。
  [[noreturn]] void bootstrap_secondary(uint32_t thread, void (*entry)(),
                                        uintptr_t stack_base,
                                        uintptr_t stack_bytes, call_ledger_entry *ledger,
                                        uint32_t ledger_capacity);

  // -------------------------------------------------------------------------
  //  スレッドの生成 — カーネルオブジェクトが**スレッドモードから**呼ぶ C++ API
  // -------------------------------------------------------------------------
  //  ★syscall にしない。スタックを確保する (= malloc する) 操作なので例外文脈で
  //    やってはいけない。フレームも触らないので syscall である必要がない。
  //  誰のために作るか・何を走らせるかは方針なので、決めるのは呼ぶ側 (kobj)。
  //  entry が return するとスレッドは終わる (戻り先が無いので kobj が終了させる)。
  struct spawn_result {
    kernel_error error;
    uint32_t thread;
  };
  // ★スタックも**呼ぶ側が用意して渡す**。どれだけの深さを許すかは方針であって、
  //   カーネルが決めることではない (カーネルは溢れを検出して止めるだけ)。
  struct spawn_request {
    uintptr_t entry_pc;
    uintptr_t argument;
    uint32_t protection;
    uint32_t affinity;
    uintptr_t stack_base;
    uintptr_t stack_bytes;
    uint32_t object_id = 0; // 所属オブジェクトID
    uint32_t object_generation = 0;
    // ★そのスレッドが走り出すときの種別。CALL と同じく kobj が自分の台帳から
    //   申告する (既定は PLAIN)。
    uint32_t kind = (uint32_t)object_kind::PLAIN;
    // ★call_request と同じ窓 (軸 B)。この対象オブジェクトの**自前のスレッド**
    //   としての初回起動にも、CALL のときと同じ窓を開ける (Q8)。
    uintptr_t region_base = 0;
    uintptr_t region_limit = 0;
    // ★親 handling object の情報 (解決済み binding)
    uint32_t parent_handler_object = 0;
    uintptr_t parent_handler_entry = 0;
    call_ledger_entry *ledger = nullptr;
    uint32_t ledger_capacity = 0;
    bool parked = false; // READY にしないで置く (task_create で根にする)
  };
  spawn_result spawn(const spawn_request &request);
  // 走らせずに枠だけ取る。2 本目以降のコアが「今の実行」を採用するために使う
  // (spawn は入口から走らせる形なので、採用には使えない)。
  spawn_result reserve_thread();
  // 終わったスレッドの枠を返す。記憶を返すのは貸し主 (オブジェクトランド) の仕事。
  void release(uint32_t thread);
  // スレッドを終了させる (走り終えた / 隔離する)。今のコアが走らせているスレッドを
  // 終了させた場合は、次に誰かへ切り替わるまでこのコアは何もしない。
  void terminate(uint32_t thread);
  // ★**READY からのみ**終了させる (取れたら true)。「他人を終わらせて記憶を
  //   返してよいか」を一手で決めるための口 (D55)。READY はこの系では
  //   「文脈の退避が済み、どのコアも走らせていない」を意味するので、
  //   これが CAS で取れた瞬間だけが足場を返してよい瞬間になる。
  //   ★RUNNING / WAIT_GRANT からは取らない: 前者は他コアが今その足場で
  //     走っており、後者は貸し手として巻き取りを待っている。
  //   ★SUSPENDED からも取らない。あれは**デバッガの持ち物**なので、
  //     こちらが横から終わらせるとデバッガが止めた相手が消える。
  //     デバッガが再開して READY へ戻したところで、こちらの番が来る。
  bool terminate_if_idle(uint32_t thread);

  // ---- ISA 層 (例外入口) から呼ばれる ----
  CONTEXT *current_context();
  void svc_dispatch(CONTEXT *context, core_arg_t<ARCH> core);
  // ---- ecall の直接入口 (arch の例外入口が、a0 の番号の表から呼ぶ) ------------------
  //  svc_dispatch の枝を番号ごとに外へ出したもの。svc_dispatch 自身も同じ関数を呼ぶので、
  //  どちらから入っても結果は同じ。巨大な svc_dispatch を通らずに、番号に対応する処理へ入る。
  // kobj 本人を除き、親ハンドラ未登録または root 宛てなら native API を処理する。
  // kobj は primitive ABI を使うため除外する。kobj から native IPC を発行する口は現時点ではない。
  // false のときは svc_dispatch へ回す (primitive・objectland の raw 配送)。
  // (定義はここ: RV32 の例外入口が 1 API = 1 関数の中へ展開する。)
  bool is_native_activation(uint32_t kind, uint32_t object,
                            uint32_t handler_object,
                            uintptr_t handler_entry) const {
    if (kind == (uint32_t)object_kind::KERNEL_OBJECT &&
        object == m_object_svc_handler_object)
      return false;
    return handler_entry == 0 || handler_object == m_object_svc_handler_object;
  }
  bool svc_native_route() const { return svc_native_route_of(current_thread()); }
  // Read the cached static route of the running activation (set at creation/transition).
  bool svc_native_route_of(const THREAD &thread) const {
    return thread.native_route;
  }
  // オブジェクトランドの svc ハンドラ (root KernelObject) が名乗る ID。
  uint32_t svc_handler_object() const { return m_object_svc_handler_object; }
  // trap 内で直接処理する native API (svc_attributes の mode == handler)。前提: svc_native_route()。
  // true = 処理した (応答を書いた)。false = kobj へ回す (svc_forward を呼ぶこと)。
  bool svc_exit_method(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_exit(CONTEXT *context, bool forward, core_arg_t<ARCH> core); // EXIT_METHOD と FORWARD_CHILD_EXIT の共通部
  bool svc_call_method(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_get_current(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_get_time(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_get_caller(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_yield(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_run_for(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_set_budget(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_forward_child_exit(CONTEXT *context, core_arg_t<ARCH> core);
  bool svc_call_descriptor(CONTEXT *context, core_arg_t<ARCH> core);
  // 呼び出し元が kobj 本人のときの primitive (CALL / RETURN / SWITCH / GRANT)。
  void svc_primitive(CONTEXT *context, core_arg_t<ARCH> core);
  // 親ハンドラ (root KernelObject か専用ハンドラ) へ dispatch 段を積んで配送する。
  void svc_forward(CONTEXT *context, bool service_gate, core_arg_t<ARCH> core);

  // 非 core ARCH (C5/C6/armv6m/dummy/テスト) 向けの旧シグネチャ互換薄い inline ラッパー
  void svc_dispatch(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    svc_dispatch(context, no_core{});
  }
  bool svc_exit_method(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_exit_method(context, no_core{});
  }
  bool svc_exit(CONTEXT *context, bool forward) requires (!arch_has_core_num<ARCH>) {
    return svc_exit(context, forward, no_core{});
  }
  bool svc_call_method(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_call_method(context, no_core{});
  }
  bool svc_get_current(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_get_current(context, no_core{});
  }
  bool svc_get_time(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_get_time(context, no_core{});
  }
  bool svc_get_caller(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_get_caller(context, no_core{});
  }
  bool svc_yield(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_yield(context, no_core{});
  }
  bool svc_run_for(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_run_for(context, no_core{});
  }
  bool svc_set_budget(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_set_budget(context, no_core{});
  }
  bool svc_forward_child_exit(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_forward_child_exit(context, no_core{});
  }
  bool svc_call_descriptor(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    return svc_call_descriptor(context, no_core{});
  }
  void svc_primitive(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    svc_primitive(context, no_core{});
  }
  void svc_forward(CONTEXT *context, bool service_gate) requires (!arch_has_core_num<ARCH>) {
    svc_forward(context, service_gate, no_core{});
  }

  // 番号の表から呼ぶ入口: native の経路に立てていれば Body で処理し、処理しなかった (false) なら
  // kobj へ配送。立てていなければ svc_dispatch。
  template <bool (kernel::*Body)(CONTEXT *)>
  void svc_entry(CONTEXT *context) {
    if (!svc_native_route()) {
      svc_dispatch(context);
      return;
    }
    if (!(this->*Body)(context))
      svc_forward(context, false);
  }
  void pendsv_dispatch(CONTEXT *context, core_arg_t<ARCH> core);
  void pendsv_dispatch(CONTEXT *context) requires (!arch_has_core_num<ARCH>) {
    pendsv_dispatch(context, no_core{});
  }
  // 保護違反やスタック上限違反で落ちたときの受け口。
  // ★**系を止めない**。落ちたのは 1 つのスレッドなので、そのスレッドだけを止めて
  //   他は走り続けさせる (I-9 / DESIGN §11.2.4)。止めても直らないのは
  //   「カーネル自身が落ちた」場合だけで、そこは区別する。
  void fault_dispatch(CONTEXT *context);
  // ---- 自己ホスト型デバッグの受け口 ---------------------------------------
  //  ★カーネルがやるのは**機構だけ**: 「何が起きたか」を記録し、そのスレッドを
  //    止め、他へ実行権を渡す。何を報告するか・いつ再開するかは方針なので、
  //    デバッガのオブジェクトが決める (D1)。カーネルは GDB を知らない。
  void debug_dispatch(CONTEXT *context);
  // そのスレッドだけ止める / 戻す。★TERMINATED と違って**文脈は生きたまま**
  //   なので、レジスタを見て書き換えてから再開できる。
  void suspend(uint32_t thread);
  void resume(uint32_t thread);
  // ★★1 命令だけ実行させたい相手を**予約する**。ここで直接 MON_STEP を立てては
  //   いけない — 立てた瞬間に「次の 1 命令」が刻まれるのは**呼び出し側 (デバッガの
  //   スレッド) の次の命令**であって、対象が次に走ったときの命令ではない
  //   (実測で踏んだ: デバッガ自身が single-step で止まり、GDB チャネルごと
  //   死んだ)。実際に MON_STEP を立てるのは、対象の文脈へ復帰する
  //   CTX_RESTORE の直前 (= consume_pending_step) だけ。
  void arm_step(uint32_t thread);
  // 復帰しようとしている文脈がちょうど予約した相手なら、ここで初めて
  // MON_STEP を立てる。ISA 層の例外復帰 (SVC/PendSV/DebugMon/Fault の
  // どれでも) から毎回呼ばれるので、対象でなければ何もしない。
  //   ★通常経路は予約が無い。予約旗を 1 回読んで抜ける (別 TU への bl を張らない)。
  //   予約が立っていたときだけ consume_pending_step_slow (CAS で消費) へ進む。
  //   旗の読みは relaxed で足りる: 予約は arm_step が release で書き、消費は slow 側の
  //   CAS (acquire) が決めるので、ここで古い値を読んでも「予約と競った復帰が 1 回 MON_STEP を
  //   逃す」だけで、以前の CAS 直叩きでも同じ競りは起きた。
  [[gnu::always_inline]] inline void consume_pending_step() requires (!arch_has_core_num<ARCH>) {
    consume_pending_step(no_core{});
  }
  [[gnu::always_inline]] inline void consume_pending_step(core_arg_t<ARCH> core) {
    if (*static_cast<volatile uint32_t *>(&m_step_target) == NO_STEP_TARGET)
      return;
    consume_pending_step_slow(core);
  }
  void consume_pending_step_slow(core_arg_t<ARCH> core);
  static constexpr uint32_t NO_STEP_TARGET = 0xFFFFFFFFu;
  // 止まっているスレッドの文脈。デバッガがレジスタを読み書きするための口。
  CONTEXT *thread_context(uint32_t thread) {
    return thread < m_thread_count ? &m_threads[thread].context : nullptr;
  }
  // スレッドが落ちたときに実行権を渡す先。誰に渡すかは方針なので、composition の
  // 段階でカーネルオブジェクトが教えておく (カーネルは選ばない)。
  void set_recovery_thread(uint32_t thread);

  bool thread_debug_protected(uint32_t thread) const {
    return thread < m_thread_count && m_threads[thread].thread.is_debug_protected;
  }
  void set_thread_debug_protected(uint32_t thread, bool is_protected) {
    if (thread < m_thread_count)
      m_threads[thread].thread.is_debug_protected = is_protected;
  }

  uint32_t current_thread_id() const {
    return on_this_core([&](uint32_t core) { return (uint32_t)m_current[core]; });
  }
  uint32_t current_thread_id_on(uint32_t core) const { return m_current[core]; }
  // 現在のスレッドは 1 語のキャッシュ (m_current_thread) から引く: id × スレッド記録の大きさの
  // 乗算と表の先頭の読みを ecall のたびに払わない。m_current を書く所は set_current だけ。
  THREAD &current_thread() {
    return *on_this_core([&](uint32_t core) { return m_current_thread[core]; });
  }
  const THREAD &current_thread() const {
    return *on_this_core([&](uint32_t core) { return m_current_thread[core]; });
  }
  // 呼び出し側が自コアの番号 (BOARD::core_num() と同じ値) をすでに持っているとき用。番号を引き直さない。
  //   core が実行中の core と違う値だと他 core のスレッドを返す。例外ハンドラが入口で 1 度読んだ値を渡すこと。
  THREAD &current_thread_on(uint32_t core) { return *m_current_thread[core]; }
  uint32_t current_depth() const { return current_thread().call_stack.depth; }
  uint32_t current_call_count() const {
    return current_thread().call_stack.call_count;
  }
  uint32_t current_object_generation() const {
    const THREAD &thread = current_thread();
    return thread.identity_generation();
  }
  uint32_t current_unwind_floor() const {
    const THREAD &thread = current_thread();
    return thread.call_stack.depth ? thread.ledger_top().unwind_floor : 0;
  }
  uintptr_t current_object(uint32_t thread) const;
  uintptr_t caller_object(uint32_t thread) const;
  // スケジューリング方針 (kobj 側) が候補を探すための読み出し。
  // そのスレッドを走らせてよいコアの集合 (方針側が候補を絞るために読む)。
  uint32_t thread_affinity(uint32_t thread) const {
    return m_threads[thread].thread.affinity;
  }
  void set_thread_object(uint32_t thread, uint32_t obj,
                         object_kind kind = object_kind::PLAIN) {
    THREAD &t = m_threads[thread].thread;
    t.base_object = obj;
    t.base_kind = (uint32_t)kind;
    if (t.call_stack.depth == 0) {
      t.native_route = is_native_activation((uint32_t)kind, obj,
                                            t.base_handler_object,
                                            t.base_handler_entry);
    }
  }
  // その枠が今何代目か。★スレッド番号を控える側は、これも一緒に控えて
  //   使う直前に突き合わせること (番号だけでは使い回しに気づけない)。
  uint32_t thread_generation(uint32_t thread) const {
    return thread < m_thread_count ? m_threads[thread].thread.generation : 0;
  }
  typename THREAD::state_t thread_state(uint32_t thread) const {
    return (typename THREAD::state_t)m_threads[thread].thread.state;
  }
  // 今このコアで実行権を借りて走っているか (借り手の yield は貸し手への早期復帰)。
  bool grant_active() const {
    return on_this_core([&](uint32_t core) { return current_task(core).lender != 0; });
  }
  bool grant_active_on(uint32_t core) const { return current_task(core).lender != 0; }
  // いま借り手として走っているときの、直近の貸し手。借り手でなければどのスレッドでもない番号を返す。
  // 貸し手へ返すには SWITCH(grant_lender()) を撃つ (SWITCH は GRANT(無制限) なので、
  // 貸し手に当たれば祖先返却として 1 段巻き取られる)。
  uint32_t grant_lender() const {
    return on_this_core([&](uint32_t core) { return (uint32_t)current_task(core).lender - 1u; });
  }
  // そのスレッドの文脈と記憶を、どのコアも使っていないか (鎖にも task にも入っておらず、走っていない)。
  // 終わったスレッドの記憶を返してよいかの判定。owner は文脈の退避が済んだ切替えの中で消える。
  bool thread_off_cpu(uint32_t thread) const {
    if (__atomic_load_n(&m_lend[thread].owner, __ATOMIC_ACQUIRE) != 0)
      return false;
    for (uint32_t core = 0; core < CORE_COUNT; ++core)
      if (__atomic_load_n(&m_current[core], __ATOMIC_ACQUIRE) == thread)
        return false;
    return true;
  }

  // タイマ例外から呼ばれる (期限の監視。切替そのものは最低優先度の遅延例外で行う)。
  void timer_expired();

  // このコアで走っているコードが共有表の錠を持っている (取りに行っている) 間は、期限が来ても
  // 乗り換えない。kobj の table_lock / table_unlock が、錠の取得の前と解放の後に呼ぶ。
  // ★乗り換えはこのコアの例外なので、順序はコンパイラの並べ替えを止めれば足りる。
  void set_table_held(bool held) {
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    // コア番号を読んでから書くまでに移ると他コアの印を立てる。立った後は乗り換えないので移らない。
    const uint32_t core = on_this_core([&](uint32_t c) {
      m_table_held[c] = held;
      return c;
    });
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    // 持っている間に見送った乗り換えは、放した所で起票し直す (8192 クロックの見直しは保険)。
    if (!held && m_switch_pending[core])
      ARCH::pend_context_switch();
  }

private:
  friend struct ::shizuku::selftest::task_test_access;
  // primitive::WAIT_IRQ (受付だけ) と primitive::DONATE の中身。例外の中でだけ呼ぶ。
  void irq_wait(FRAME &frame, uint32_t core);
  kernel_error task_donate(uint32_t thread, uint32_t core);
  // 代理実行を終える (持ち主の YIELD)。代理で走っていたなら true。
  bool task_end_donation(uint32_t core);
  // donate を書く唯一の口。m_donations (donate が 1 つでもある) をここで合わせる。
  void task_set_donate(uint32_t core, uint32_t priority, uint32_t value);
  // priority を指している代理を全部解く。戻り値は解いたものがあるか。
  bool task_drop_donations(uint32_t core, uint32_t priority);
  void irq_push(uint32_t core, uint32_t index);       // 割り込みを止めて呼ぶ
  uint32_t irq_pop(uint32_t core, uint32_t priority); // 表の添字 (無ければ SOURCE_NONE)
  void receiver_restart(uint32_t thread, const task_queue &queue);
  // このコアの番号で引く操作。2 コアでは、番号を読んでから使うまでに取り上げられて別コアで再開すると
  // 他コアの状態を指すので、その間だけ割り込みを止める。1 コアの板では何もしない。
  template <class F> auto on_this_core(F &&f) const {
    return pinned_read<BOARD, ARCH, (CORE_COUNT > 1)>(static_cast<F &&>(f));
  }
  bool call_frame_push(THREAD &thread, CONTEXT *context, FRAME **frame);
  // restore == false は「caller の再開フレームを作る」を省く (複数段を落とすとき、途中の段は
  // 再開しないので最後の 1 段だけ true にする。ARM のコピー式は常に文脈を戻す)。
  // scrub は再開フレームの目印 (RV32: 出口でレジスタを消すか。ARM のコピー式は使わない)。
  bool call_frame_pop(THREAD &thread, CONTEXT *context, FRAME **frame,
                      bool restore, bool scrub, core_arg_t<ARCH> core);
  // 台帳の上から count 段を落とす。最後に落とした段の caller が再開する。
  // 2 段以上を一度に落とす巻き戻しは scrub の再開 (callee が自分の意思で戻らない)。
  void call_unwind(THREAD &thread, CONTEXT *context, FRAME **frame, uintptr_t count,
                   core_arg_t<ARCH> core);

  // 台帳段を 1 つ積んで呼び先の入口へ向ける前半。通常 CALL と方法記述子の直接 call が
  // 共有する (積み方と戻りの床をそろえるため)。
  kernel_error enter_call(THREAD &thread, CONTEXT *context, FRAME **frame,
                          const call_request &request, uint8_t via,
                          core_arg_t<ARCH> core);
  kernel_error do_call(THREAD &thread, CONTEXT *context, FRAME **frame,
                       const call_request &request,
                       core_arg_t<ARCH> core);

  kernel_error do_switch(uint32_t target);
  // cycles == GRANT_UNLIMITED は期限なし (SWITCH)。外側に期限があれば外側の残りでクランプされる。
  kernel_error do_grant(uint32_t target, uint64_t cycles);
  // 貸した実行権を 1 段巻き取って貸し手へ戻す (期限切れ / 早期復帰の共通経路)。
  void grant_unwind(grant_end reason);
  // 今の刻みで使ったぶんを全段から引く。**貸し借りに触る前に必ず呼ぶ**。
  void grant_charge();
  void grant_charge_on(uint32_t core);
  // 一番内側の残りをタイマへ装填する (幅が足りなければ刻んで継ぎ足す)。
  void arm_timer();
  bool claim(uint32_t thread, kernel_error &error);

  task_state &current_task(uint32_t core) { return m_tasks[core][m_priority[core]]; }
  const task_state &current_task(uint32_t core) const { return m_tasks[core][m_priority[core]]; }
  // 依頼の旗を task の状態へ移す (PendSV)。
  void task_take_requests(uint32_t core);
  void task_unhold(uint32_t core, uint32_t priority);
  // 次に走るべき task の優先度 (走れる中で一番高いもの。0 は常に走れる)。
  uint32_t task_select(uint32_t core) const;
  // 今の task を降ろし (鎖と時計はそのまま)、priority の task を載せる。例外の中でだけ呼ぶ。
  void task_switch(uint32_t core, uint32_t priority);
  // 走れる中で一番高い task へ乗り換える。今の task のままならタイマを張り直すだけ。
  void task_reschedule(uint32_t core);
  // 周期の頭を過ぎた上限を補充し、締切の来た眠りを起こす (PendSV)。
  void task_service(uint32_t core);
  // 次に見に来る時刻 (眠りの締切、止まっているか走っている task の周期の頭) をアラームに載せる。
  void task_program_alarm(uint32_t core);

  // 実行権の貸し出し。貸し手の鎖は task の lender から lend_record::outer をたどる。期限は task 時計の値で、
  // 内側の期限は外側の期限を超えない (min) ので借りた以上は又貸しできない (I-7)。一番内側が必ず最初に
  // 切れるので、タイマは一番内側だけを張り、引くのは task 時計 1 語で済む (段数に依らない)。
  // ★単位は**クロック** (µs ではない)。理由:
  //   (1) SysTick が数えているのはクロックなので、µs で持つと装填のたびに
  //       clk_sys で割り戻すことになる。**その clk_sys が変わらない保証がない**
  //       (オーバークロック、将来の周波数切替)。貸している最中に変われば、
  //       換算済みの期限は静かにずれ、予定どおりに返ってこない
  //   (2) 貸し手が本当に縛りたいのは「どれだけ**仕事**をしてよいか」で、仕事は
  //       おおよそクロック数。µs で書くとクロックを上げた瞬間に、同じ数字が
  //       黙って倍の仕事を意味するようになる。クロックで書けば意味が動かない
  //   ★対して SLEEP は µs のまま。あちらは壁時計の話 (「20ms 後に起こして」) で、
  //     仕事量ではない。**別の量なので単位を揃えてはいけない**。
  // 期限なしの貸し出し (SWITCH = GRANT(無制限))。外側に期限があればそれを継ぐので、有限の段の内側に
  // 無制限は現れない。期限が 1 つも無い間はタイマを止め、task 時計も進まない (期限を持つ段が無い)。
  static constexpr uint64_t GRANT_UNLIMITED = ~(uint64_t)0;
  // 貸せる量の上限。折り返す 32 bit の時計を符号付きの差で比べるので、これを超える量はここへ丸める。
  static constexpr uint32_t MAX_LEND_CYCLES = 0x7fffffffu;
  static bool deadline_passed(const lend_record &record, uint32_t used) {
    return (record.flags & LEND_HAS_DEADLINE) != 0 && (int32_t)(record.deadline - used) <= 0;
  }

  // 貸してもらった記憶。カーネルはここを所有しない。
  thread_record *m_threads;
  uint32_t m_thread_count;
  uint32_t m_current[CORE_COUNT];
  // m_current[core] が指すスレッドの記録 (m_threads[m_current[core]].thread) のキャッシュ。
  // ★m_current と m_threads を変える所 (set_current / set_thread_storage / init) が一緒に更新する。
  //   スレッド記憶が渡されるまでは nullptr。
  THREAD *m_current_thread[CORE_COUNT];
  // m_current と m_current_thread を必ず一緒に動かす (m_current を直接書かない)。
  void set_current(uint32_t core, uint32_t id) {
    m_current[core] = id;
    m_current_thread[core] = &m_threads[id].thread;
  }
  // ★予約は 1 件だけ (デバッガは 1 セッションしか繋がらない)。CORE_COUNT では
  //   なくコア非依存で持つ — どのコアが対象を復帰させるかは分からない
  //   (対象スレッドはどのコアでも走れるのが既定)。
  uint32_t m_step_target;
  // 貸し出しの記録の表 (スレッド番号で引く)。貸してもらった領域のスレッド表の後ろ。
  lend_record *m_lend;
  task_state m_tasks[CORE_COUNT][TASK_COUNT];
  uint8_t m_priority[CORE_COUNT];
  task_request m_task_request[CORE_COUNT][TASK_COUNT];
  volatile uint8_t m_task_requests[CORE_COUNT]; // 依頼が 1 つでもある
  uint64_t m_alarm[CORE_COUNT];                 // アラームに載せた時刻 (0 = 止めてある)
  volatile bool m_switch_pending[CORE_COUNT];   // 見送った乗り換えがある
  // 今タイマへ装填した刻みの大きさ [クロック]。残りから引くために覚えておく。
  uint32_t m_armed[CORE_COUNT];
  volatile bool m_table_held[CORE_COUNT];
  // ★取り上げを見送ったときに、次に見に来るまでの間隔 [クロック]。
  //   借り手がオブジェクトランドのハンドラの中に居る間は切り替えてはいけない
  //   (下の pendsv_dispatch を参照)。短すぎると見送りの割り込みだけが増え、
  //   長すぎると取り上げが遅れる。参照実装は 50µs 相当を使っていた。
  static constexpr uint32_t GRANT_RETRY_CYCLES = 8192; // ≒55µs @150MHz
  // オブジェクトランドの svc ハンドラの入口。表ではなく 1 個だけ。
  uintptr_t m_object_svc_handler;
  // そのハンドラが名乗るオブジェクト ID (据えるときに教えてもらう)。
  uint32_t m_object_svc_handler_object;
  uint32_t m_recovery_thread;

public:
  // 落ちたスレッドの記録 (自己テストと診断が読む)。
  struct fault_record {
    uint32_t count;    // 何本止めたか
    uintptr_t pc;      // 最後に落ちた場所
    uint32_t status;   // 違反の種類 (CFSR)
    uint32_t thread;   // 止めたスレッド
    uintptr_t address; // captured before clearing MMFAR/BFAR validity
    // 入口別の飽和カウンタ (exception_counts を見よ)。
    uint32_t memmanage, busfault, usagefault, hardfault, systick;
  };
  const fault_record &faults() const { return m_faults; }

  // 例外の入口別の飽和カウンタ (診断専用)。★書くのは fault 入口と SysTick の
  //   timer_expired だけ — SVC/PendSV の hot path には命令を足さない。
  //   fault は落ちたスレッドを必ず止めるので、数が増えた区間は「余計な fault を
  //   処理して再開した」のではなく「スレッドが死んだ」ことを意味する。
  //   memmanage/busfault/usagefault は CFSR のどの帯が立ったか (1 回の fault で
  //   複数立てば複数に数える)。CFSR が 0 の fault は hardfault に数える。
  struct exception_counts {
    uint32_t memmanage, busfault, usagefault, hardfault, systick, faults;
  };
  // m_faults は例外ハンドラが書くので、コンパイラに畳まれないよう volatile で読む。
  exception_counts exception_snapshot() const {
    const volatile fault_record &f = m_faults;
    return {f.memmanage, f.busfault, f.usagefault, f.hardfault, f.systick, f.count};
  }

  // 直近のデバッグ事象。★フォールトと別に持つ — 「落ちた」と「止めた」は
  //   別のことで、混ぜると数えられなくなる。
  // ★止めようとしたが渡す先が無くて続けさせた、という印。reason に足して返す
  //   (DFSR の実ビットとぶつからない上位を使う)。
  static constexpr uint32_t DEBUG_NOT_STOPPED = 1u << 31;
  struct debug_record {
    uint32_t count;  // 何回止まったか
    uint32_t thread; // 止めたスレッド
    uintptr_t pc;    // 止まった場所
    uint32_t reason; // DFSR (BKPT / 1 命令実行 / ウォッチポイント)
  };
  const debug_record &debug_event() const { return m_debug; }
  // ★回数だけは**必ず読み直す**口を別に用意する。m_debug を書くのは例外ハンドラ
  //   なので、コンパイラから見ると「誰も書いていない」= 素直に読むとレジスタに
  //   載ったまま更新されない。実際にそれで「事象が起きているのに回数が増えて
  //   いない」という嘘の失敗を出した (間に関数呼び出しがある経路だけ、たまたま
  //   正しく見えていた)。
  uint32_t debug_event_count() const {
    return ARCH::load_acquire32((volatile uint32_t *)&m_debug.count);
  }

private:
  fault_record m_faults;
  debug_record m_debug;
  // ---- 段 4 の表 (末尾に置く: 前のメンバの番地を動かさない) ----
  irq_source m_sources[CORE_COUNT][SOURCE_COUNT];
  task_queue m_queue[CORE_COUNT][TASK_COUNT];
  uint8_t m_irq_map[CORE_COUNT][IRQ_COUNT ? IRQ_COUNT : 1]; // IRQ → 添字 + 1
  uint8_t m_donor[CORE_COUNT];     // 上限を引く側の優先度 (代理実行でなければ m_priority と同じ)
  uint8_t m_donations[CORE_COUNT]; // donate が 1 つでもある
};

} // namespace templates
} // namespace shizuku
#endif // SHIZUKU_TEMPLATES_KERNEL_HPP
