#ifndef SHIZUKU_TEMPLATES_KERNEL_OBJECT_HPP
#define SHIZUKU_TEMPLATES_KERNEL_OBJECT_HPP
#include <cstdint>
#include "shizuku/quiescence.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/kernel_abi.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/sequence_snapshot.hpp"
#include "shizuku/stream.hpp"

namespace shizuku {
namespace selftest {
struct compat_probe_access;
struct dispatcher_test_access;
struct task_test_access;
}
// 記述子の監査 (selftest の構成) が使った cycles の累計。
inline volatile uint32_t g_descriptor_audit_cycles;
namespace templates {

// ===========================================================================
//  カーネルオブジェクト — 方針を持つ唯一の信頼オブジェクト (DESIGN §5 / §7.1)
// ===========================================================================
//  カーネルが持たないものは全部ここにある: オブジェクト表 / メソッド表 /
//  identity の台帳 / svc 番号の意味 / (将来) 親子関係・md・スケジューリング方針。
//
//  ★ここが「オブジェクトランドの svc ハンドラ」。カーネルの svc ハンドラ (例外文脈で
//    走る機構) とは別物で、こちらは**スレッドモードで**走る。カーネルは番号を見ずに
//    ここへ渡すだけなので、経路の決定も番号の解釈も全部こちら側にある。
//
//  ★カーネルのプリミティブを撃てるのはここだけ。オブジェクトは撃てないので:
//    (a) カーネルは dispatch 先の C 関数へ第 5 引数として unwind floor を渡す
//    (b) exit API は戻り先の絶対深さ d を受け取る
//    (c) ここが count = current_depth - d を RETURN へ渡し、カーネルが
//        d >= unwind floor と count の整合を検査する
//
//  ★identity 台帳はカーネルに貸す特権メモリに置く。オブジェクト側は読み出し API
//    から状態を導き、スタック上の申告値を信頼しない。
template <typename KERNEL_T, uintptr_t OBJECT_COUNT_T,
          uintptr_t METHOD_COUNT_T, uintptr_t MAX_DEPTH_T,
          uintptr_t THREAD_COUNT_T>
class kernel_object {
public:
  using KERNEL = KERNEL_T;
  using ARCH = typename KERNEL::ARCH;
  using method_t = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t);
  static constexpr uintptr_t OBJECT_COUNT = OBJECT_COUNT_T;
  static constexpr uintptr_t METHOD_COUNT = METHOD_COUNT_T;
  static constexpr uintptr_t METHOD_DESCRIPTOR_CAPACITY = 16;
  static constexpr uintptr_t MAX_DEPTH = MAX_DEPTH_T;
  // in-place の ARCH は項目が大きい (記録は caller の stack にあり、この台帳は確保の寸法だけ) ので容量を
  // MAX_DEPTH + 2 にする。in-place でない ARCH (RP2040) は従来の 2 倍。
  static constexpr uint32_t LEDGER_CAPACITY =
      KERNEL::THREAD::IN_PLACE ? MAX_DEPTH + 2 : 2 * MAX_DEPTH + 2;
  // ★スレッドを何本まで作れるかは**こちらが決める** (記憶を出すのがこちらなので)。
  static constexpr uintptr_t THREAD_COUNT = THREAD_COUNT_T;
  // 1 スレッドあたりのスタック。深さの上限も方針。
  static constexpr uintptr_t THREAD_STACK_BYTES = 4096;
  // スレッドへ CPU を渡すときの既定の量 [クロック]。★時間ではなく仕事量で書く
  //   (kernel.hpp の「実行権の貸し出し」を参照)。目安として 150MHz なら約 2ms だが、
  //   **その換算はここの意味ではない** — クロックを上げれば同じ数字がより短い
  //   時間になる。それでよい: 縛りたいのは仕事量のほう。
  static constexpr uint32_t DEFAULT_BUDGET_CYCLES = 300000;
  static constexpr uintptr_t KERNEL_OBJECT_ID = 0; // システムコールハンドラ
  static constexpr uintptr_t ROOT_OBJECT = 1;      // ブートスレッドが名乗るオブジェクト
  static constexpr uintptr_t NO_OBJECT = OBJECT_COUNT;

  // Trusted driver path. Interrupt-capable privileged code calls this directly;
  // it checks the kernel-owned producer seat and never enters the object svc.
  uintptr_t stream_push_kernel(uintptr_t id, const void *records,
                              uint32_t count);
  bool stream_bind_kernel(uintptr_t id);

  // 表を初期化する (ブート時・スレッドモード。まだ svc は飛んでこない)。
  void init();
  // カーネルに据えるハンドラの入口 (ARCH の ABI シムを通したアドレス)。
  static uintptr_t handler_entry();

  // ---- ハンドラ本体 -------------------------------------------------------
  // 引数は発行元が撃った syscall の a0..a3 そのもの (a0 = 番号)。戻り値は発行元へ
  // 返る値 (エラーは reply で返す)。
  // a0..a3 = syscall number + 3 API args, a4 = caller's unwind floor.
  uintptr_t handle(uintptr_t number, uintptr_t a1, uintptr_t a2, uintptr_t a3,
                   uintptr_t unwind_floor);

  // -------------------------------------------------------------------------
  //  共有台帳の相互排除 (2 コア用)
  // -------------------------------------------------------------------------
  //  ★1 コアのときは無償だった。svc は最優先、切替は最低優先度、さらに
  //    「ハンドラ走行中は取り上げを見送る」(pendsv の kind 判定) があるので、
  //    ハンドラの中は誰にも割り込まれなかった。**2 コアになるとこれが消える** —
  //    両方のコアが同時にハンドラへ入れる。参照実装も同じ罠を踏んで
  //    「協調型単一コアだから実質直列」に依存していた (デュアルコア化で崩れる)。
  //  ★守る対象はオブジェクト表・arena・名前・スレッドスタックの控え。
  //    per-thread の wake_at / budget は持ち主しか触らないので要らない。
  //  ★★**握ったまま実行権を手放さないこと**。schedule() は中で SWITCH/GRANT を
  //    撃つので、その前に必ず放す。握ったまま切り替えると、相手のコアは
  //    「走っていない持ち主」を待って回り続ける (デッドロック)。
  //    そのため保護区間は**短く、syscall を含まない**ものだけにしてある。
  void table_lock();
  void table_unlock();

  // スケジューリングの方針 (どのスレッドを次に走らせるか) はここが持つ。
  // カーネルは「渡す機構」しか持たない (D1)。
  bool schedule(uint32_t self);
  bool reclaim(uint32_t thread);

  // 最初の 1 本 (スレッド 0) のスタックを貸す。組み立ての一部で、bootstrap の
  // 直前に 1 回だけ呼ぶ。**他のスレッドと同じ扱いにする**ためにここに置く。
  struct lent_stack {
    uintptr_t base;
    uintptr_t bytes;
    KERNEL::call_ledger_entry *ledger;
    uint32_t ledger_capacity;
  };
  lent_stack lend_boot_stack();

  // 2 本目のコアを起こす。★スタックも枠もこちらが用意する (D18) ので、
  //   起こすのが方針側の仕事になるのは自然。合成の一部で、ブート後に 1 回だけ呼ぶ。
  //   CORE_COUNT == 1 の構成では何もしないで false を返す。
  bool start_secondary_core();

  // ---- メモリ (オブジェクトランドの資源) ----------------------------------
  // ★カーネルはメモリを持たない。誰にどれだけ渡すかは方針なのでここが持つ。
  //   arena は 2 つ: 簿記用 (非特権から到達できない場所) と、オブジェクト用
  //   (非特権から届く必要があるのでヒープ)。**所有と保護は別の話**なので、
  //   どちらもこちらが用意して貸す点は同じで、違うのは置き場所だけ。
  // ★空きは**大きさの階級ごとのリスト**で持つ。first-fit の線形探索だと、借りる
  //   たびに「それまでの借り方」に依存して歩く距離が変わる = **定数時間で抜けられない**。
  //   svc ハンドラが定数時間で抜けるのに、その先の方針側が入力履歴で伸びるのでは
  //   意味が無い (最悪値が読めないと、貸した実行権の見積もりも立たない)。
  struct block {
    uintptr_t bytes;      // ヘッダ込みの大きさ (BLOCK_ALIGN 境界)
    // ★直前の**物理**ブロックの大きさ (0 = arena の先頭)。境界タグ。
    //   これがあると左隣を O(1) で見つけられる — 解放時の併合のために
    //   リストを頭から歩く必要が消える (それが旧実装で一番重かった)。
    uintptr_t prev_bytes;
    block *next; // 同じ階級の空きリスト (used のときは意味を持たない)
    block *prev; // ★双方向にするのは、併合のとき**途中の要素**を O(1) で
                 //   外す必要があるため (片方向だと前を探して歩くことになる)
    uint16_t owner; // 借りているオブジェクト (NO_OBJECT = 空き)
    uint16_t used;
    // ★詰め物。**貸す先頭 (= ヘッダの直後) を BLOCK_ALIGN 境界に乗せる**ために要る。
    //   ここが崩れると、借りた側が 8B 境界を仮定した書き込み (double / LDRD) で
    //   落ちる。memory.cpp の static_assert が実際にこれを捕まえた。
    uint32_t _align;
  };
  static constexpr uintptr_t BLOCK_ALIGN = 8;
  // 階級は 2 冪ごと。24 階級 = 16MB まで。arena がこれを超えないことは
  // arena_init が確かめる (超えると最上位階級が飽和し、そこだけ線形探索になる)。
  static constexpr uint32_t FREE_CLASSES = 24;
  struct arena {
    uintptr_t base;
    uintptr_t bytes;
    block *free_list[FREE_CLASSES];
    // ★空でない階級のビット。「要求以上で最小の空き階級」を、階級を順に舐めずに
    //   **1 命令 (ctz)** で引くために持つ。これが無いと階級の数だけ歩く。
    uint32_t free_map;
  };

  // 台帳の読み出し (自己テスト・将来のアクセス制御用)。
  uintptr_t current_object(uint32_t thread) const;
  uintptr_t caller_object(uint32_t thread) const;
  // ★専用ハンドラ (HANDLER) 付与用の信頼済み内部フラグ (重大指摘 1)。
  //   公開 flags (object_api.hpp) には置かず、ROOT_OBJECT / KERNEL_OBJECT 本人による
  //   create_object 時のみ受理される。一般オブジェクトの指定は NOT_PRIVILEGED で拒否。
  static constexpr uintptr_t INTERNAL_FLAG_HANDLER = 1u << 2;
  // ★kernel object の役 (kernel_role) の付与。HANDLER と同じく信頼済みの生成者
  //   (ROOT_OBJECT か kernel_role を持つオブジェクト) だけが立てられる。
  static constexpr uintptr_t INTERNAL_FLAG_KERNEL_ROLE = 1u << 3;
  // Set for KERNEL_OBJECT and the registered SVC handler. Only the kernel may set it.
  static constexpr uint8_t ROW_FLAG_NATIVE_CALL_DENIED = 1u;

  uint32_t object_parent_handler(uint32_t object_id) const {
    if (object_id >= OBJECT_COUNT_T || !row_load(m_objects[object_id].created))
      return NO_OBJECT;
    return row_load(m_objects[object_id].parent_handler_object);
  }

  // オブジェクト表の 1 行の整列 (バイト)。行の大きさを 2 の冪に揃えて、id から行を引くのを
  // シフトだけにする (旧: 748 バイトの行で `li 0x2ec; mul` が CALL 1 回に 3 回出ていた)。
  // 32 ビットの行は 108 バイトなので 128。METHOD_COUNT などを増やして収まらなくなったら、
  // 下の static_assert が落ちる (その場合はここを次の 2 の冪にする)。
  static constexpr uintptr_t OBJECT_ROW_ALIGN = 128;
  static_assert((METHOD_DESCRIPTOR_CAPACITY & (METHOD_DESCRIPTOR_CAPACITY - 1)) == 0,
                "descriptor capacity must be a power of two (index by shift)");
  static constexpr bool DIRECT_DESCRIPTORS =
      KERNEL::BOARD::QUIESCE_MODE != shizuku::quiescence::mode::NONE;
  // 逆リンクの先頭。呼び先の行の詰め物に置く (行は 2 の冪に揃えてあり、空きがある)。
  template <bool ENABLED, class = void> struct row_links { uint16_t descriptors; };
  template <class UNUSED> struct row_links<false, UNUSED> {};
private:
  struct alignas(OBJECT_ROW_ALIGN) object_t {
    bool created;
    // ★名前はここではなく別配列に置く。object_t は呼び出し経路 (created / flags /
    //   methods) で毎回触るので、経路に関係ない名前を混ぜてキャッシュ行を汚さない。

    uint32_t flags; // OBJECT_* declarations
    // ★**種別**。flags のビットではなく独立したフィールドとして持つ — 「役」は
    //   属性の一つではなく、そのオブジェクトが何であるかそのものだから
    //   (2026-09-05 に第 2 世代の形へ戻した。object_api.hpp の経緯を参照)。
    //   HANDLER を名乗れるのは svc ハンドラを務めるオブジェクトだけで、これが
    //   「プリミティブを撃てるのは誰か」を決める。
    object_kind kind;
    // ★生成者 (CREATE_OBJECT の発行元)。方法記述子の作成権限が「親・直接の子」を
    //   引くために使う。ROOT / KERNEL_OBJECT 自身は生成されたものではないので NO_OBJECT。
    uint32_t creator_object;
    // ★kernel object の役を負うか。種別 (kind) とは別の軸で、ID では判定しない。
    //   kind は dispatch の callee_kind の偽装防止のため変えない。
    bool kernel_role;
    bool native_route;
    uint8_t native_call_flags;
    // ★親 handling object の情報 (解決済み binding: Codex 指摘 5)
    uint32_t parent_handler_object;
    uintptr_t parent_handler_entry;
    method_t methods[METHOD_COUNT];
    // ★flags と違い、こちらは生成後に変わる (GRANT_REGION で書き換わる)。
    //   軸 B (Q8)。0/0 = 窓なし。
    uintptr_t region_base;
    uintptr_t region_limit;
    volatile uint32_t generation;
    volatile uint32_t instance_generation;
    uint32_t seq;
    [[no_unique_address]] row_links<DIRECT_DESCRIPTORS> links;
  };
  static_assert(sizeof(uintptr_t) != 4 || sizeof(object_t) == OBJECT_ROW_ALIGN,
                "an object row must be exactly OBJECT_ROW_ALIGN bytes on 32-bit targets");
public:
  template <class T> static T row_load(const T &value) {
    if constexpr (KERNEL::CORE_COUNT == 1) return value;
    else {
      T copy;
      __atomic_load(&value, &copy, __ATOMIC_SEQ_CST);
      return copy;
    }
  }
  // 世代の acquire 読み。単一コアでは書き手は同じコアの割込みだけで、ハードの並べ替えは見えない
  // ハードの fence (RV32 では fence r,rw) を出さず、コンパイラの順序だけ保つ。
  static uint32_t generation_load_acquire(volatile uint32_t *address) {
    if constexpr (KERNEL::CORE_COUNT == 1) {
      const uint32_t value = __atomic_load_n(address, __ATOMIC_RELAXED);
      __atomic_signal_fence(__ATOMIC_ACQUIRE);
      return value;
    } else {
      return __atomic_load_n(address, __ATOMIC_ACQUIRE);
    }
  }
  template <class T> static void row_store(T &value, T next) {
    if constexpr (KERNEL::CORE_COUNT == 1) value = next;
    else __atomic_store(&value, &next, __ATOMIC_SEQ_CST);
  }

  // Writers are serialized by table_guard. Saturation leaves the sequence odd,
  // so that a wrapped sequence can never validate an obsolete reader snapshot.
  static bool row_write_begin(object_t &row) {
    if constexpr (KERNEL::CORE_COUNT == 1) return true;
    return sequence_snapshot::write_begin(row.seq);
  }
  static void row_write_end(object_t &row) {
    if constexpr (KERNEL::CORE_COUNT != 1)
      sequence_snapshot::write_end(row.seq);
  }
  bool snapshot_row(uintptr_t id, object_t &copy) const {
    if (id >= OBJECT_COUNT_T) return false;
    const object_t &row = m_objects[id];
    const uint32_t before = sequence_snapshot::read_begin(row.seq);
    if (before & 1u) return false;
    using sequence_snapshot::load;
    copy.created = load(row.created);
    copy.flags = load(row.flags);
    copy.kind = load(row.kind);
    copy.creator_object = load(row.creator_object);
    copy.kernel_role = load(row.kernel_role);
    copy.native_route = load(row.native_route);
    copy.native_call_flags = load(row.native_call_flags);
    copy.parent_handler_object = load(row.parent_handler_object);
    copy.parent_handler_entry = load(row.parent_handler_entry);
    for (uintptr_t i = 0; i < METHOD_COUNT_T; ++i)
      copy.methods[i] = load(row.methods[i]);
    copy.region_base = load(row.region_base);
    copy.region_limit = load(row.region_limit);
    copy.generation = load(row.generation);
    copy.instance_generation = load(row.instance_generation);
    copy.seq = before;
    return sequence_snapshot::read_end(row.seq, before);
  }
  // 呼び先 1 件ぶんの入場に要る値 (台帳段と入口フレームへの書き出しが読む)。CALL_METHOD は行から
  //   (view_of_row)、方法記述子の直接 call は検証した snapshot から作る。形が同じなので
  //   入場の処理は 1 本で済む。
  struct callee_view {
    uint32_t id;
    object_kind kind;
    uint32_t parent_handler_object;
    uintptr_t parent_handler_entry;
    uint32_t instance_generation;
    bool privileged;
    uintptr_t region_base;
    uintptr_t region_limit;
    bool native_route;
    bool native_call_denied = false;
  };
  // Only the target-row fields needed to construct a callee_view. Keeping this
  // separate from object_t avoids zero-initializing the full table row.
  struct callee_row_view {
    uint32_t flags;
    object_kind kind;
    uint32_t parent_handler_object;
    uintptr_t parent_handler_entry;
    uint32_t instance_generation;
    uintptr_t region_base;
    uintptr_t region_limit;
    bool native_route;
  };
  // 方法記述子 (caller が callee を呼ぶ入口)。呼出しに要る値は作成 (publish_descriptor) が
  //   呼び先の行から前計算して写す:
  //   入口 pc・親ハンドラの入口・種別・親ハンドラ・特権・窓・instance 世代、そして照合用の持ち主と
  //   呼び先の世代 (version)。trap 内の直接 call は「index → 世代照合 → 写しで入る」だけで、行を引かない
  //   (seqlock の構成だけは照合の version の 1 語を呼び先の行から読む)。
  //   ★写しで入る経路を作らないため、写しの元になる値が変わる操作は必ず呼び先の version (generation) を
  //     上げる。上げるのは 4 か所だけで、どれも項目を STALE にする:
  //     (1) CREATE_OBJECT の生成と差し替え (種別・親ハンドラ・特権の旗・instance 世代を書く)、
  //     (2) EXPORT_METHOD (入口を書く。項目の入口は作成時の写し)、
  //     (3) GRANT_REGION (窓を書く)、
  //     (4) init (表ごと無効にする)。
  //     SET_OBJECT_AFFINITY は flags のアフィニティ欄だけを書き、写す値 (特権の旗を含む) に触れないので
  //     version を上げない (test_dispatcher_v1.cpp の試験で縛る)。
  //     持ち主の差し替えは持ち主の項目を全部無効にする。
  //   ★callee == DESCRIPTOR_NONE が「無効」。最後に偶数 seq を release で公開する。
  //   ★持ち主 (owner_object) は持たない: 表が持ち主ごとなので、項目の位置が持ち主を決める。
  //   ★created / 入口 0 の検査は呼出し側に残さない: 作成 (create_method_descriptor) が
  //     「呼び先が created、かつ methods[index] != nullptr」を確かめてから項目を公開する。
  // ★猶予期間のある構成 (QUIESCE_MODE != NONE) は seqlock を使わない。状態語 state が VALID の
  //   間だけ中身を読み、中身は「誰も VALID を見ていないと分かった項目」にしか書かない。
  //   NONE (RP2040) は従来の seqlock (seq) と版照合のまま。
  // 逆リンクの前後。状態語の構成は呼び先の版を使わないので、その 4 バイトを共用する。
  struct link_pair {
    uint16_t next;
    uint16_t prev;
  };
  struct method_descriptor_entry {
    uintptr_t target_entry;
    uintptr_t parent_handler_entry;
    uint32_t owner_generation;
    union {
      uint32_t target_generation; // seqlock の構成: 照合する呼び先の版
      link_pair link;             // 状態語の構成: 同じ呼び先を指す項目の前後 (表の錠の中だけ)
    };
    uint32_t instance_generation;
    uintptr_t region_base;
    uintptr_t region_limit;
    uint8_t callee;
    uint8_t parent_handler_object;
    uint8_t attributes;
    union {
      uint32_t seq;
      uint32_t state; // DESCRIPTOR_EMPTY / VALID / REVOKED / DRAINING
    };
  };
  // EMPTY: 一度も使っていない (BAD)。VALID: 呼べる。REVOKED: 呼び先が変わった (STALE)。
  // この番号は持ち主の世代の中では再利用しない。DRAINING: 持ち主の差し替えで無効 (BAD)。
  // 猶予期間が終わるまで再利用しない。
  static constexpr uint32_t DESCRIPTOR_EMPTY = 0;
  static constexpr uint32_t DESCRIPTOR_VALID = 1;
  static constexpr uint32_t DESCRIPTOR_REVOKED = 2;
  static constexpr uint32_t DESCRIPTOR_DRAINING = 3;
  // 逆リンク: 呼び先 → それを指す VALID な項目の双方向リスト。リンクの値は
  //   項目番号 (持ち主 × 容量 + index) + 1。0 が「無し」なので、0 初期化のままで空の表になる。
  static constexpr uint16_t NO_LINK = 0;
  static_assert(OBJECT_COUNT_T * METHOD_DESCRIPTOR_CAPACITY < 0xFFFF);
  // retired: 最後に項目を DRAINING にした差し替えの番号。持ち主ごとに持たず全体で 1 語にする
  //   (別の持ち主の差し替えの分まで待つだけで、安全側)。
  template <bool ENABLED, class = void> struct descriptor_links {
    uint32_t retired;
  };
  template <class UNUSED> struct descriptor_links<false, UNUSED> {};
  // 表を書き換えたメソッドが返る前の猶予期間。table_guard より先に宣言すると、
  // 破棄は錠を外した後になる (= 錠を持たずに待つ)。NONE では何もしない。
  template <bool ENABLED, class = void> struct grace_period {
    uint32_t ticket = 0;
    bool armed = false;
    grace_period() = default;
    grace_period(const grace_period &) = delete;
    // 状態を書いた後に呼ぶ。自分で何も取り消さなかった場合も呼ぶ (先に取り消した
    // 別の管理側の猶予期間が、まだ終わっていないかもしれない)。
    uint32_t arm() {
      ticket = shizuku::quiescence::request<typename KERNEL::BOARD>();
      armed = true;
      return ticket;
    }
    // handler.cpp / dispatch.cpp の明示的特殊化 (非テンプレート文脈) からも呼べる口。
    static bool done(uint32_t t) { return shizuku::quiescence::done<typename KERNEL::BOARD>(t); }
    static void wait_for(uint32_t t) { shizuku::quiescence::wait<typename KERNEL::BOARD>(t); }
    static void synchronize() { shizuku::quiescence::synchronize<typename KERNEL::BOARD>(); }
    ~grace_period() {
      if (armed)
        shizuku::quiescence::wait<typename KERNEL::BOARD>(ticket);
    }
  };
  template <class UNUSED> struct grace_period<false, UNUSED> {
    uint32_t arm() { return 0; }
    static bool done(uint32_t) { return true; }
    static void wait_for(uint32_t) {}
    static void synchronize() {}
  };
  static constexpr uint8_t DESCRIPTOR_NONE = 0xFF;
  static_assert(OBJECT_COUNT_T < DESCRIPTOR_NONE,
                "a descriptor's callee id must fit in a byte below the NONE marker");
  static_assert(sizeof(uintptr_t) != 4 || sizeof(method_descriptor_entry) == 36,
                "a descriptor entry must be 36 bytes on 32-bit targets");
  static constexpr uint8_t DESCRIPTOR_KIND_MASK = 0x0F;
  static constexpr uint8_t DESCRIPTOR_PRIVILEGED = 0x10;
  static constexpr uint8_t DESCRIPTOR_NATIVE_ROUTE = 0x20;
  struct descriptor_snapshot {
    callee_view view;
    uintptr_t target_entry;
    uint32_t owner_generation;
    uint32_t target_generation;
  };
  // 行から id を求める (行は m_objects の要素。2 の冪の大きさなのでシフトで済む)。
  template <class Row> uint32_t row_id(const Row &row) const {
    return (uint32_t)(&row - m_objects);
  }
  // 行の version (generation) を読む。
  template <class Row> uint32_t row_version(const Row &row) const {
    return __atomic_load_n(&row.generation, __ATOMIC_ACQUIRE);
  }
  // 状態語の構成の呼出し経路が使う view。欄を写さず、使う所で項目から読む。VALID を確かめた後の
  // 中身は、この例外を抜けるまで猶予期間が不変を保証する。
  struct entry_view {
    const method_descriptor_entry &entry;
    uint32_t id() const { return entry.callee; }
    object_kind kind() const { return object_kind(entry.attributes & DESCRIPTOR_KIND_MASK); }
    uint32_t parent_handler_object() const { return entry.parent_handler_object; }
    const uintptr_t &parent_handler_entry() const { return entry.parent_handler_entry; }
    uint32_t instance_generation() const { return entry.instance_generation; }
    bool privileged() const { return (entry.attributes & DESCRIPTOR_PRIVILEGED) != 0; }
    uintptr_t region_base() const { return entry.region_base; }
    uintptr_t region_limit() const { return entry.region_limit; }
    bool native_route() const { return (entry.attributes & DESCRIPTOR_NATIVE_ROUTE) != 0; }
  };
  // entry は error が OK のときだけ読める。
  struct descriptor_lookup {
    object_error error;
    entry_view view;
  };
  // 順序: index / 持ち主の範囲 (BAD) → 状態 (REVOKED は STALE、他は BAD) → 持ち主の世代 (STALE)。
  [[gnu::always_inline]] inline descriptor_lookup find_descriptor(
      uint32_t caller_id, uint32_t index, uint32_t caller_generation) const {
    if (index >= METHOD_DESCRIPTOR_CAPACITY || caller_id >= OBJECT_COUNT_T)
      return {object_error::BAD_DESCRIPTOR, {m_descriptors[0][0]}};
    const auto &desc = m_descriptors[caller_id][index];
    // acquire: 対は publish_descriptor の release store。VALID を見たら中身も揃っている。
    // 中身の書換えは猶予期間の後だけなので、この例外を抜けるまで変わらない。
    const uint32_t state = __atomic_load_n(&desc.state, __ATOMIC_ACQUIRE);
    if (state != DESCRIPTOR_VALID)
      return {state == DESCRIPTOR_REVOKED ? object_error::STALE_DESCRIPTOR
                                          : object_error::BAD_DESCRIPTOR,
              {desc}};
    if (desc.owner_generation != caller_generation)
      return {object_error::STALE_DESCRIPTOR, {desc}};
    return {object_error::OK, {desc}};
  }
  // 記述子の引きと検査 (index・持ち主の世代・呼び先の version)。
  // 順序: index / 持ち主の範囲 (BAD) → seq 奇数 (STALE) → 無効 (BAD) → 持ち主の世代 (STALE) → 呼び先の version (STALE)。
  // 呼び先の行を読むのは version の 1 語だけ (種別・窓などは項目の写しを使う)。
  //   猶予期間のある構成の順序: index / 持ち主の範囲 (BAD) → 状態 (REVOKED は STALE、他は BAD)
  //   → 持ち主の世代 (STALE)。呼び先の行は読まず、seqlock も再試行も無い: 呼び先を変える書き手は
  //   指している項目を REVOKED にして猶予期間を経てから返る (取り消し漏れは書き手側の
  //   descriptors_consistent が止める)。callee は作成が範囲を確かめた値なので再検査しない。
  [[gnu::always_inline]] inline object_error resolve_method_descriptor(
      uint32_t caller_id, uint32_t index, uint32_t caller_generation,
      descriptor_snapshot &out) const {
    if (index >= METHOD_DESCRIPTOR_CAPACITY || caller_id >= OBJECT_COUNT_T)
      return object_error::BAD_DESCRIPTOR;
    if constexpr (DIRECT_DESCRIPTORS) {
      const descriptor_lookup found = find_descriptor(caller_id, index, caller_generation);
      if (found.error == object_error::OK)
        copy_descriptor(found.view.entry, out);
      return found.error;
    }
    if (!snapshot_descriptor(caller_id, index, out)) {
      // 書換え中の項目は呼び直せる。版が尽きた項目と 1 コアの構成は STALE のまま。
      if constexpr (KERNEL::CORE_COUNT != 1)
        if (sequence_snapshot::load(m_descriptors[caller_id][index].seq) != UINT32_MAX)
          return object_error::RETRY;
      return object_error::STALE_DESCRIPTOR;
    }
    const uint32_t callee = out.view.id;
    if (callee >= OBJECT_COUNT_T)
      return object_error::BAD_DESCRIPTOR;
    if (out.owner_generation != caller_generation)
      return object_error::STALE_DESCRIPTOR;
    const uint32_t version = object_version(callee);
    if (version == 0 || out.target_generation != version)
      return object_error::STALE_DESCRIPTOR;
    return object_error::OK;
  }
  [[gnu::always_inline]] inline bool snapshot_descriptor(
      uint32_t owner, uint32_t index, descriptor_snapshot &out) const {
    const auto &desc = m_descriptors[owner][index];
    if constexpr (DIRECT_DESCRIPTORS) {
      // 診断と試験用 (呼出し経路は resolve_method_descriptor)。VALID の項目だけ写す。
      if (__atomic_load_n(&desc.state, __ATOMIC_ACQUIRE) != DESCRIPTOR_VALID)
        return false;
      copy_descriptor(desc, out);
      return true;
    }
    using namespace sequence_snapshot;
    const uint32_t before = read_begin(desc.seq);
    if (before & 1u) return false;
    const uint8_t attributes = load(desc.attributes);
    out.view = callee_view{load(desc.callee),
                           object_kind(attributes & DESCRIPTOR_KIND_MASK),
                           load(desc.parent_handler_object),
                           load(desc.parent_handler_entry),
                           load(desc.instance_generation),
                           (attributes & DESCRIPTOR_PRIVILEGED) != 0,
                           load(desc.region_base), load(desc.region_limit),
                           (attributes & DESCRIPTOR_NATIVE_ROUTE) != 0};
    out.target_entry = load(desc.target_entry);
    out.owner_generation = load(desc.owner_generation);
    out.target_generation = load(desc.target_generation);
    return read_end(desc.seq, before);
  }
  // VALID を確かめた項目の中身を写す (素の load。書き手と重ならないことは状態と猶予期間が保証する)。
  [[gnu::always_inline]] inline static void copy_descriptor(
      const method_descriptor_entry &desc, descriptor_snapshot &out) {
    const uint8_t attributes = desc.attributes;
    out.view = callee_view{desc.callee,
                           object_kind(attributes & DESCRIPTOR_KIND_MASK),
                           desc.parent_handler_object,
                           desc.parent_handler_entry,
                           desc.instance_generation,
                           (attributes & DESCRIPTOR_PRIVILEGED) != 0,
                           desc.region_base, desc.region_limit,
                           (attributes & DESCRIPTOR_NATIVE_ROUTE) != 0};
    out.target_entry = desc.target_entry;
    out.owner_generation = desc.owner_generation;
    out.target_generation = 0;
  }
  // 呼び先の行から入場の形を作る (CALL_METHOD と、作成時の写しの元)。
  template <class Row> callee_view view_of_row(uint32_t id, const Row &row) const {
    return callee_view{id,
                       row.kind,
                       row.parent_handler_object,
                       row.parent_handler_entry,
                       instance_generation_of(row),
                       (row.flags & OBJECT_UNPRIVILEGED) == 0,
                       row.region_base,
                       row.region_limit,
                       row.native_route,
                       (row.native_call_flags & ROW_FLAG_NATIVE_CALL_DENIED) != 0 ||
                           row.kind == object_kind::KERNEL_OBJECT};
  }
  // object が特権で走るか (表の flags から。STACK 方式の戻りで caller の特権を引く)。
  bool privileged_of(uint32_t id) const { return (m_objects[id].flags & OBJECT_UNPRIVILEGED) == 0; }
  template <class Row> static uint8_t attributes_of(const Row &row) {
    return static_cast<uint8_t>(row.kind) |
        ((row.flags & OBJECT_UNPRIVILEGED) == 0 ? DESCRIPTOR_PRIVILEGED : 0) |
        (row.native_route ? DESCRIPTOR_NATIVE_ROUTE : 0);
  }
  // 項目に呼び先の前計算を書き、最後に偶数 seq を release で公開する (作成と試験の据付けが共有する)。
  // 書く側は seq を奇数にしてから中身を書き、書き終えたら偶数に進めて store-release で公開。
  // 呼び先は created・入口 0 でないことを呼出し側が確かめてあること。
  bool publish_descriptor(method_descriptor_entry &desc, uintptr_t callee_id,
                          uintptr_t target_entry, uint32_t owner_generation) {
    const object_t &row = m_objects[callee_id];
    using namespace sequence_snapshot;
    if constexpr (DIRECT_DESCRIPTORS) {
      // 空きの項目にだけ書く。DRAINING の猶予期間が終わったことは呼出し側が確かめる。
      const uint32_t state = load(desc.state);
      if (state != DESCRIPTOR_EMPTY && state != DESCRIPTOR_DRAINING) return false;
    } else {
      if (!write_begin(desc.seq)) return false;
    }
    store(desc.target_entry, target_entry);
    store(desc.parent_handler_entry, row.parent_handler_entry);
    store(desc.owner_generation, owner_generation);
    if constexpr (!DIRECT_DESCRIPTORS)
      store(desc.target_generation, row_version(row));
    store(desc.instance_generation, instance_generation_of(row));
    store(desc.region_base, row.region_base);
    store(desc.region_limit, row.region_limit);
    store(desc.attributes, attributes_of(row));
    store(desc.parent_handler_object, static_cast<uint8_t>(row.parent_handler_object));
    store(desc.callee, static_cast<uint8_t>(callee_id));
    if constexpr (DIRECT_DESCRIPTORS) {
      __atomic_store_n(&desc.state, DESCRIPTOR_VALID, __ATOMIC_RELEASE);
      link_descriptor(descriptor_number(desc), static_cast<uint32_t>(callee_id));
    } else {
      write_end(desc.seq);
    }
    return true;
  }
  // 項目を無効にする (持ち主の差し替え・初期化)。
  // 削除は無効化 (callee=DESCRIPTOR_NONE 等) してから seq を進める。
  // 猶予期間のある構成では中身に触れない (読んでいるコアが居るかもしれない)。一度使った項目は
  // DRAINING にする。表の錠の中 (か起動時・試験) で呼ぶ。
  void invalidate_descriptor(method_descriptor_entry &desc) {
    using namespace sequence_snapshot;
    if constexpr (DIRECT_DESCRIPTORS) {
      const uint32_t state = load(desc.state);
      if (state == DESCRIPTOR_EMPTY) {
        store(desc.callee, DESCRIPTOR_NONE);
        return;
      }
      if (state == DESCRIPTOR_VALID)
        unlink_descriptor(descriptor_number(desc), desc.callee);
      __atomic_store_n(&desc.state, DESCRIPTOR_DRAINING, __ATOMIC_RELEASE);
    } else {
      if (!write_begin(desc.seq)) return;
      store(desc.callee, DESCRIPTOR_NONE);
      write_end(desc.seq);
    }
  }
  // ---- 逆リンクと取消し (すべて表の錠の中) -----------------------------------
  uint32_t descriptor_number(const method_descriptor_entry &desc) const {
    return static_cast<uint32_t>(&desc - &m_descriptors[0][0]);
  }
  method_descriptor_entry &descriptor_at(uint32_t number) {
    return m_descriptors[number / METHOD_DESCRIPTOR_CAPACITY][number % METHOD_DESCRIPTOR_CAPACITY];
  }
  void reset_descriptor_links() {
    if constexpr (DIRECT_DESCRIPTORS) {
      for (auto &row : m_objects) row.links.descriptors = NO_LINK;
      m_links.retired = 0;
    }
  }
  void link_descriptor(uint32_t number, uint32_t callee) {
    if constexpr (DIRECT_DESCRIPTORS) {
      uint16_t &head = m_objects[callee].links.descriptors;
      const uint16_t first = head;
      const uint16_t link = static_cast<uint16_t>(number + 1u);
      descriptor_at(number).link = link_pair{first, NO_LINK};
      if (first != NO_LINK) descriptor_at(first - 1u).link.prev = link;
      head = link;
    }
  }
  void unlink_descriptor(uint32_t number, uint32_t callee) {
    if constexpr (DIRECT_DESCRIPTORS) {
      const link_pair at = descriptor_at(number).link;
      if (at.prev != NO_LINK) descriptor_at(at.prev - 1u).link.next = at.next;
      else m_objects[callee].links.descriptors = at.next;
      if (at.next != NO_LINK) descriptor_at(at.next - 1u).link.prev = at.prev;
    }
  }
  // 呼び先 callee を指す項目を全部 REVOKED にする。呼び先の写しの元を書き換える操作は
  // 必ずこれを呼び、猶予期間 (grace_period) を経てから返る。
  void revoke_descriptors_of(uint32_t callee) {
    if constexpr (DIRECT_DESCRIPTORS) {
      uint16_t &head = m_objects[callee].links.descriptors;
      for (uint16_t link = head; link != NO_LINK;) {
        auto &desc = descriptor_at(link - 1u);
        link = desc.link.next;
        __atomic_store_n(&desc.state, DESCRIPTOR_REVOKED, __ATOMIC_RELEASE);
      }
      head = NO_LINK;
    }
  }
  // 呼出しは呼び先を見ないので、取消し漏れは素通りになる。selftest の構成では書き手の後で表全体を
  // 確かめる (SHIZUKU_DESCRIPTOR_AUDIT)。「写しのどれかの欄が呼び先の行と違うのに VALID」と、
  // 逆リンクの欠落・過剰を見つけたら false。
  // 入口は呼び先がいま持つ method のどれかであること (項目は method 番号を持たない)。
  bool copy_matches_row(const method_descriptor_entry &desc) const {
    if (desc.callee >= OBJECT_COUNT_T) return false;
    const object_t &row = m_objects[desc.callee];
    bool exported = false;
    for (const method_t method : row.methods)
      exported |= method != nullptr && desc.target_entry == (uintptr_t)method;
    return exported && row.created &&
           (row.native_call_flags & ROW_FLAG_NATIVE_CALL_DENIED) == 0 &&
           desc.parent_handler_entry == row.parent_handler_entry &&
           desc.parent_handler_object == static_cast<uint8_t>(row.parent_handler_object) &&
           desc.region_base == row.region_base && desc.region_limit == row.region_limit &&
           desc.instance_generation == row.instance_generation &&
           desc.attributes == attributes_of(row);
  }
  bool descriptors_consistent() const {
    if constexpr (DIRECT_DESCRIPTORS) {
      uint32_t valid = 0, linked = 0;
      for (uint32_t owner = 0; owner < OBJECT_COUNT_T; ++owner) {
        for (const auto &desc : m_descriptors[owner]) {
          if (desc.state != DESCRIPTOR_VALID) continue;
          ++valid;
          if (!copy_matches_row(desc))
            return false;
        }
      }
      for (uint32_t callee = 0; callee < OBJECT_COUNT_T; ++callee) {
        uint16_t before = NO_LINK;
        uint16_t link = m_objects[callee].links.descriptors;
        while (link != NO_LINK) {
          const uint32_t number = link - 1u;
          const auto &desc = m_descriptors[number / METHOD_DESCRIPTOR_CAPACITY]
                                          [number % METHOD_DESCRIPTOR_CAPACITY];
          if (++linked > valid || desc.state != DESCRIPTOR_VALID || desc.callee != callee ||
              desc.link.prev != before)
            return false;
          before = link;
          link = desc.link.next;
        }
      }
      return valid == linked;
    }
    return true;
  }
  void set_retired_ticket(uint32_t ticket) {
    if constexpr (DIRECT_DESCRIPTORS)
      __atomic_store_n(&m_links.retired, ticket, __ATOMIC_RELEASE);
  }
  uint32_t retired_ticket() const {
    if constexpr (DIRECT_DESCRIPTORS)
      return __atomic_load_n(&m_links.retired, __ATOMIC_ACQUIRE);
    return 0;
  }
  void audit_descriptors() const;
  // 能力の宣言で選ぶ: arch は計数器の無いチップ向けにも cycle_counter_read を宣言するので、
  // 宣言の有無では分けられない。
  template <class A> static uint32_t audit_clock() {
    if constexpr (A::HAS_CYCLE_COUNTER)
      return A::cycle_counter_read();
    else
      return 0;
  }
  // そのオブジェクトを走らせるときの保護指定 (PROTECTION_*)。直接 call (記述子経路) も
  // 通常の CALL と同じく、呼び先オブジェクトの設定を呼び出し時に引く。
  uint32_t object_protection(uintptr_t id) const;
  uint32_t object_generation(uintptr_t id) const {
    return id < OBJECT_COUNT_T
               ? generation_load_acquire(const_cast<volatile uint32_t *>(
                     &m_objects[id].instance_generation))
               : 0;
  }
  uint32_t object_version(uintptr_t id) const {
    return id < OBJECT_COUNT_T
               ? generation_load_acquire(const_cast<volatile uint32_t *>(
                     &m_objects[id].generation))
               : 0;
  }
  // 呼び先 1 件ぶんの CALL 要求 (種別・親ハンドラ・保護・窓)。CALL_METHOD と
  // 方法記述子の直接 call が同じ引き方をするよう、ここでだけ作る。
  call_request callee_request(uintptr_t id, uintptr_t entry_pc) const;

  struct region_window { uintptr_t base; uintptr_t limit; };
  // ---- 貸与窓の 2 面公開 (DOORBELL の構成) ------------------------------------
  // 戻り側 (return_region) は current の面を acquire で 1 回引き、面の 2 語を読むだけ。
  // 不変条件: 面の中身は「created の行なら行の region_base/limit、そうでなければ {0,0}」。
  // 行の窓か created を変える経路は publish_grant を通すか、値が変わらないことを保つ
  // (grant_faces_consistent が確かめる)。書くのは使っていない面だけで、前の切替えの猶予期間
  // (retired) が終わるまで書かない。版も再試行も無い。
  static constexpr bool GRANT_TWO_FACES =
      KERNEL::BOARD::QUIESCE_MODE == shizuku::quiescence::mode::DOORBELL;
  template <bool ENABLED, class = void> struct grant_faces {
    region_window slot[OBJECT_COUNT_T][2];
    uint8_t current[OBJECT_COUNT_T];
    uint32_t retired; // 最後の切替えの番号。行ごとに持たず全体で 1 語 (余計に待つだけ)
  };
  template <class UNUSED> struct grant_faces<false, UNUSED> {};
  void reset_grant_faces() {
    if constexpr (GRANT_TWO_FACES) m_grant = {};
  }
  // 表の錠の中。false の間は使っていない面を読んでいるコアが居るかもしれない
  // (呼び手は錠を外して grant_retired_ticket を待つ)。
  bool grant_back_face_free() const {
    if constexpr (GRANT_TWO_FACES)
      return grace_period<DIRECT_DESCRIPTORS>::done(m_grant.retired);
    return true;
  }
  uint32_t grant_retired_ticket() const {
    if constexpr (GRANT_TWO_FACES) return m_grant.retired;
    return 0;
  }
  // 行の値を使っていない面に書き、release で切り替える。表の錠の中で、
  // grant_back_face_free() を確かめてから呼び、返る前に猶予期間を経ること。
  void publish_grant(uint32_t id) {
    if constexpr (GRANT_TWO_FACES) {
      const object_t &row = m_objects[id];
      const uint8_t back = m_grant.current[id] ^ 1u;
      m_grant.slot[id][back] = row.created ? region_window{row.region_base, row.region_limit}
                                           : region_window{0, 0};
      // release: 対は return_region の acquire。新しい番号を見たコアは中身も見る。
      __atomic_store_n(&m_grant.current[id], back, __ATOMIC_RELEASE);
      // 保存してある再開の像 (呼出しの記録の上) は、この切替え以前の貸与窓を持ち得る。
      ARCH::bounds_table::advance_window_epoch();
    }
  }
  // 切り替えた後の番号を残す (次の書き手はこれが終わるまで旧面を書かない)。
  void set_grant_retired_ticket(uint32_t ticket) {
    if constexpr (GRANT_TWO_FACES) m_grant.retired = ticket;
  }
  // 表の錠の外で、切替えの猶予期間が終わってから呼ぶ。再開は貸与窓を読んだ後で窓の世代を読むので、
  // 切替えをまたいだ再開の影は「古い貸与窓 + 新しい世代」になり、その像は世代の照合を通る。
  // 1 回目の待ちの後は古い窓を新しく読めないので、もう一度世代を進めるとそれまでの像は全部無効になる。
  // 2 回目の待ちは、進める前に古い像を書き戻して走っているコアの MPU を doorbell に引き直させる。
  static void retire_resume_images() {
    if constexpr (GRANT_TWO_FACES) {
      ARCH::bounds_table::advance_window_epoch();
      grace_period<DIRECT_DESCRIPTORS>::synchronize();
    }
  }
  bool grant_faces_consistent() const {
    if constexpr (GRANT_TWO_FACES) {
      for (uint32_t id = 0; id < OBJECT_COUNT_T; ++id) {
        const object_t &row = m_objects[id];
        const region_window &face = m_grant.slot[id][m_grant.current[id]];
        if (face.base != (row.created ? row.region_base : 0) ||
            face.limit != (row.created ? row.region_limit : 0))
          return false;
      }
    }
    return true;
  }
  [[gnu::always_inline]] inline bool return_region_is_closed(uintptr_t id) const {
    if (id >= OBJECT_COUNT_T) return true;
    if constexpr (GRANT_TWO_FACES) return return_region(id).limit == 0;
    const auto &row = m_objects[id];
    const uint32_t before = sequence_snapshot::read_begin(row.seq);
    // A stable zero limit disables the grant region regardless of base or created.
    return !(before & 1u) && sequence_snapshot::load(row.region_limit) == 0 &&
           sequence_snapshot::read_end(row.seq, before);
  }

  template <bool ClosedFastPath = false>
  [[gnu::always_inline]] inline region_window return_region(uintptr_t id) const {
    if constexpr (GRANT_TWO_FACES) {
      if (id >= OBJECT_COUNT_T) return {0, 0};
      const uint8_t face = __atomic_load_n(&m_grant.current[id], __ATOMIC_ACQUIRE);
      // 素の load でよい: この面は、ここを走る例外が抜ける (猶予期間が終わる) まで書かれない。
      return m_grant.slot[id][face];
    } else if constexpr (KERNEL::CORE_COUNT == 1) {
      if (id >= OBJECT_COUNT_T || !m_objects[id].created) return {0, 0};
      return {m_objects[id].region_base, m_objects[id].region_limit};
    } else {
      // 要るのは created と窓の 3 欄だけ。snapshot_row のように行ごと (methods[] と世代を含む) 写さず、
      //   同じ seq の組 (奇数なら書き手が途中、前後で違えば差し替えを跨いだ) でこの 3 欄だけを守る。
      //   判定は snapshot_row と同じ: 3 回試して揃わなければ閉じた窓 (0/0) に倒す。
      if (id >= OBJECT_COUNT_T) return {0, 0};
      const object_t &row = m_objects[id];
      for (unsigned attempt = 0; attempt < 3; ++attempt) {
        const uint32_t before = sequence_snapshot::read_begin(row.seq);
        if (before & 1u) continue;
        const uintptr_t limit = sequence_snapshot::load(row.region_limit);
        if constexpr (ClosedFastPath) {
          if (limit == 0) {
            if (sequence_snapshot::read_end(row.seq, before)) return {0, 0};
            continue;
          }
        }
        const bool created = sequence_snapshot::load(row.created);
        const uintptr_t base = sequence_snapshot::load(row.region_base);
        if (!sequence_snapshot::read_end(row.seq, before)) continue;
        return created ? region_window{base, limit} : region_window{0, 0};
      }
      return {0, 0};
    }
  }

  // ---- trap 内 (svc_dispatch) で直接処理する API の部品 ----------------------
  //  CALL_METHOD / SET_BUDGET は dispatch 段も kobj 再入も経由せず、カーネルの svc
  //  ハンドラがここを直接読み書きする (D1 廃止済み: カーネルと kobj の密結合は許容)。
  //  どちらも待たず・syscall を撃たず・ループしない。錠は取らない (kobj 経由だった
  //  従来も取っていなかった。表の書き換えと競っても、古い値で 1 回呼ぶだけ)。

  // 呼び出し元 (caller_id) が対象 (target_id) を CALL_METHOD (API 4) で呼び出せるかを判定する。
  // 規則: 親子間のみ許可 (ROOT も例外にしない)。
  // - 親 (target_id == m_objects[caller_id].creator_object)
  // - 直接の子 (m_objects[target_id].creator_object == caller_id)
  // は可。自分自身・kernel_role・兄弟・孫・無関係は不可 (NOT_PRIVILEGED)。
  SHIZUKU_HOT bool can_call_method(uintptr_t caller_id, uintptr_t target_id) const {
    if (caller_id >= OBJECT_COUNT_T || !row_load(m_objects[caller_id].created))
      return false;
    if (target_id >= OBJECT_COUNT_T || !row_load(m_objects[target_id].created))
      return false;
    return row_load(m_objects[caller_id].creator_object) == target_id ||
           row_load(m_objects[target_id].creator_object) == caller_id;
  }

  // 方法記述子の作成 (CREATE_METHOD_DESCRIPTOR, API 32) の認可を判定する。
  // 規則: 自分自身・親・直接の子・kernel 役 (kernel_role) は可。兄弟・孫・無関係は不可。
  bool can_create_method_descriptor(uintptr_t caller_id, uintptr_t target_id) const {
    if (caller_id >= OBJECT_COUNT_T || !row_load(m_objects[caller_id].created))
      return false;
    if (target_id >= OBJECT_COUNT_T || !row_load(m_objects[target_id].created))
      return false;
    const bool caller_is_kernel_role = row_load(m_objects[caller_id].kernel_role);
    return caller_is_kernel_role || target_id == caller_id ||
           row_load(m_objects[caller_id].creator_object) == target_id ||
           row_load(m_objects[target_id].creator_object) == caller_id;
  }

  // (id, method) から呼び先の CALL 要求を O(1) で引く。OK 以外のとき request は触らない。
  // 判定と順序: BAD_OBJECT → NOT_PRIVILEGED → BAD_METHOD → UNDECLARED_METHOD。
  SHIZUKU_HOT object_error method_call_request(uintptr_t id, uintptr_t method,
                                               uintptr_t caller_id,
                                               call_request &request) const {
    if (id >= OBJECT_COUNT_T || !row_load(m_objects[id].created))
      return object_error::BAD_OBJECT;
    if (!can_call_method(caller_id, id))
      return object_error::NOT_PRIVILEGED;
    if (method >= METHOD_COUNT_T)
      return object_error::BAD_METHOD;
    const method_t entry = row_load(m_objects[id].methods[method]);
    if (entry == nullptr)
      return object_error::UNDECLARED_METHOD; // 未 export は panic ではなくエラー
    request = callee_request(id, (uintptr_t)entry);
    return object_error::OK;
  }
  // method 表の引き (method_call_request と同じ判定と順序: BAD_OBJECT → NOT_PRIVILEGED → BAD_METHOD → UNDECLARED_METHOD)。
  // OK のとき入口を返し、そうでなければ nullptr と error。
  SHIZUKU_HOT method_t find_method(uintptr_t id, uintptr_t method, uintptr_t caller_id,
                                   object_error &error) const {
    if (id >= OBJECT_COUNT_T || !row_load(m_objects[id].created)) {
      error = object_error::BAD_OBJECT;
      return nullptr;
    }
    if (!can_call_method(caller_id, id)) {
      error = object_error::NOT_PRIVILEGED;
      return nullptr;
    }
    if (method >= METHOD_COUNT_T) {
      error = object_error::BAD_METHOD;
      return nullptr;
    }
    const method_t entry = row_load(m_objects[id].methods[method]);
    if (entry == nullptr) {
      error = object_error::UNDECLARED_METHOD; // 未 export は panic ではなくエラー
      return nullptr;
    }
    error = object_error::OK;
    return entry;
  }
  // find_method の行つき版: 表の行 (呼び先の id の行) も一緒に返す。呼び出し側がその行を台帳段・入口フレームの
  // 書き出しにそのまま使えるので、id から行のアドレス (id × 行の大きさ) を作り直さない。判定と順序は
  // find_method と同じ (BAD_OBJECT → NOT_PRIVILEGED → BAD_METHOD → UNDECLARED_METHOD)。
  // OK のとき行を返して entry に入口を入れ、そうでなければ nullptr と error。
  SHIZUKU_HOT const auto *find_method_row(uintptr_t id, uintptr_t method, uintptr_t caller_id,
                                          object_error &error, method_t &entry) const {
    if constexpr (KERNEL::CORE_COUNT == 1) {
      const auto *row = id < OBJECT_COUNT_T ? &m_objects[id] : nullptr;
      if (row == nullptr || !row->created) {
        error = object_error::BAD_OBJECT;
        return decltype(row)(nullptr);
      }
      if (!can_call_method(caller_id, id)) {
        error = object_error::NOT_PRIVILEGED;
        return decltype(row)(nullptr);
      }
      if (method >= METHOD_COUNT_T) {
        error = object_error::BAD_METHOD;
        return decltype(row)(nullptr);
      }
      entry = row->methods[method];
      if (entry == nullptr) {
        error = object_error::UNDECLARED_METHOD;
        return decltype(row)(nullptr);
      }
      error = object_error::OK;
      return row;
    }
    const auto *row = id < OBJECT_COUNT_T ? &m_objects[id] : nullptr;
    if (row == nullptr || !row_load(row->created)) {
      error = object_error::BAD_OBJECT;
      return decltype(row)(nullptr);
    }
    if (!can_call_method(caller_id, id)) {
      error = object_error::NOT_PRIVILEGED;
      return decltype(row)(nullptr);
    }
    if (method >= METHOD_COUNT_T) {
      error = object_error::BAD_METHOD;
      return decltype(row)(nullptr);
    }
    entry = row_load(row->methods[method]);
    if (entry == nullptr) {
      error = object_error::UNDECLARED_METHOD; // 未 export は panic ではなくエラー
      return decltype(row)(nullptr);
    }
    error = object_error::OK;
    return row;
  }
  // seq が奇数の行を読んだときのエラー。書換え中なら呼び直せる。版が尽きた seq は UINT32_MAX
  // (奇数) のまま戻らない (sequence_snapshot::write_begin) ので、再試行させない。
  static object_error rewriting_error(uint32_t seq) {
    return seq == UINT32_MAX ? object_error::BAD_OBJECT : object_error::RETRY;
  }
  struct method_resolution { bool found; callee_view view; };
  [[gnu::always_inline]] inline bool resolve_method_view_into(
      uintptr_t id, uintptr_t method, uintptr_t caller_id,
      object_error &error, method_t &entry, callee_view &out) const {
    if constexpr (KERNEL::CORE_COUNT == 1) {
      const auto *row = find_method_row(id, method, caller_id, error, entry);
      if (row == nullptr) return false;
      out = view_of_row((uint32_t)id, *row);
      return true;
    } else {
      // 行ごと写さず、判定と入場の形に要る欄だけを seq の間で読む (methods は選んだ 1 本だけ)。
      //   呼び手の行も権限の 2 欄 (created / creator_object) を揃った組で読む必要があるので、
      //   seq で守る (書き手が行を差し替える途中の欄を混ぜて権限を誤判定しないため)。
      if (id >= OBJECT_COUNT_T) {
        error = object_error::BAD_OBJECT;
        return false;
      }
      const object_t &trow = m_objects[id];
      const uint32_t tseq = sequence_snapshot::read_begin(trow.seq);
      if (tseq & 1u) {
        error = rewriting_error(tseq);
        return false;
      }
      using sequence_snapshot::load;
      const bool tcreated = load(trow.created);
      const uint32_t tcreator = load(trow.creator_object);
      const bool valid_method = method < METHOD_COUNT_T;
      const method_t selected = valid_method ? load(trow.methods[method]) : nullptr;
      const uint32_t tflags = load(trow.flags);
      const object_kind tkind = load(trow.kind);
      const uint32_t thandler_obj = load(trow.parent_handler_object);
      const uintptr_t thandler_entry = load(trow.parent_handler_entry);
      const uintptr_t tregion_base = load(trow.region_base);
      const uintptr_t tregion_limit = load(trow.region_limit);
      const uint32_t tinstance_gen = load(trow.instance_generation);
      const bool tnative_route = load(trow.native_route);
      const uint8_t tnative_call_flags = load(trow.native_call_flags);
      if (!tcreated) {
        // 読む間に書換えが始まった行は「無い」と言い切れない。
        error = sequence_snapshot::read_end(trow.seq, tseq) ? object_error::BAD_OBJECT
                                                            : object_error::RETRY;
        return false;
      }
      if (caller_id >= OBJECT_COUNT_T) {
        error = object_error::NOT_PRIVILEGED;
        return false;
      }
      const object_t &crow = m_objects[caller_id];
      const uint32_t cseq = sequence_snapshot::read_begin(crow.seq);
      if (cseq & 1u) {
        error = rewriting_error(cseq);
        return false;
      }
      const bool ccreated = load(crow.created);
      const uint32_t ccreator = load(crow.creator_object);
      if (!sequence_snapshot::read_end_pair(crow.seq, cseq, trow.seq, tseq)) {
        error = object_error::RETRY;
        return false;
      }
      if (!ccreated || !(ccreator == id || tcreator == caller_id)) {
        error = object_error::NOT_PRIVILEGED;
        return false;
      }
      if (!valid_method) {
        error = object_error::BAD_METHOD;
        return false;
      }
      if (!selected) {
        error = object_error::UNDECLARED_METHOD;
        return false;
      }
      entry = selected;
      error = object_error::OK;
      out = callee_view{(uint32_t)id,
                        tkind,
                        thandler_obj,
                        thandler_entry,
                        tinstance_gen,
                        (tflags & OBJECT_UNPRIVILEGED) == 0,
                        tregion_base,
                        tregion_limit,
                        tnative_route,
                        (tnative_call_flags & ROW_FLAG_NATIVE_CALL_DENIED) != 0};
      return true;
    }
  }
  [[gnu::always_inline]] inline method_resolution resolve_method_view(
      uintptr_t id, uintptr_t method, uintptr_t caller_id,
      object_error &error, method_t &entry) const {
    callee_view view{};
    if (!resolve_method_view_into(id, method, caller_id, error, entry, view))
      return {false, {}};
    return {true, view};
  }
  // 行から世代を読む (object_generation(id) と同じ読み方。id の範囲検査は行を引いた側が済ませている)。
  template <class Row> uint32_t instance_generation_of(const Row &row) const {
    if constexpr (std::is_same_v<Row, callee_row_view>)
      return row.instance_generation;
    else
      return generation_load_acquire(const_cast<volatile uint32_t *>(&row.instance_generation));
  }
  // 表の錠の inline 版 (table_lock / table_unlock と同じ CAS。区間は短く syscall を含まない)。
  // trap 内の直接 call が関数呼出しなしで取る。診断用の breadcrumb は付けない。
  SHIZUKU_HOT void table_lock_inline() {
    while (!ARCH::cas32(&m_table_lock, 0u, 1u)) {
    }
  }
  SHIZUKU_HOT void table_unlock_inline() { ARCH::store_release32(&m_table_lock, 0u); }
  // スケジューラが後でそのスレッドを選んだときに渡す量の既定値 [クロック]。範囲外は
  // 従来どおり黙って何もしない。★権限検査は無い (誰でも任意スレッドの量を書ける。従来のまま)。
  void set_budget(uintptr_t thread, uintptr_t cycles) {
    if (thread < THREAD_COUNT_T)
      m_budget[thread] = (uint32_t)cycles;
  }

private:
  friend KERNEL;
  // Caller holds the object table lock across both row updates and registration.
  void set_native_handler_denial(uint32_t id, bool registered);
  bool native_handler_denied(uint32_t id) const {
    return id < OBJECT_COUNT_T &&
           (row_load(m_objects[id].native_call_flags) & ROW_FLAG_NATIVE_CALL_DENIED) != 0;
  }

  // The compatibility probe inspects a suspended thread's private ledger
  // shape without exposing that inspection through the object API.
  friend struct ::shizuku::selftest::compat_probe_access;
  // dispatcher の host 試験が、オブジェクト表とメソッド表を直接組み立てる。
  friend struct ::shizuku::selftest::dispatcher_test_access;
  friend struct ::shizuku::selftest::task_test_access;

  // 名前の置き場。**コピーではなくポインタ**を持つ (kobj は文字列を触らない)。
  const char *m_object_name[OBJECT_COUNT_T];
  // ストリームの登録簿。番号は**こちらが割り当てる** (呼ぶ側が選ぶと、
  // オブジェクト番号で 2 回踏んだのと同じ衝突が起きる。D28)。
  static constexpr uintptr_t STREAM_COUNT = 16;
  static constexpr uint32_t STREAM_SLOT_BITS = 4;
  static constexpr uint32_t STREAM_SLOT_MASK = (1u << STREAM_SLOT_BITS) - 1u;
  struct stream_entry {
    uint8_t *base;
    uintptr_t allocation;
    uintptr_t owner;
    uint32_t rec_size;
    uint32_t capacity;
    uint32_t flags;
    volatile uint32_t wr;
    volatile uint32_t rd;
    uint32_t producer;
    uint32_t consumer;
    uint32_t generation;
    volatile uint32_t active;
    volatile uint32_t users;
    bool retired;
  };
  stream_entry m_streams[STREAM_COUNT];
  // 接続 (DMA ポンプ)。★1 本につき DMA チャネルを 1 つ握る。チャネルは
  //   オブジェクトへは渡さない — DMA は MPU を素通りするため。
  static constexpr uintptr_t CONNECTION_COUNT = 4;
  // 接続の状態。★2 値ではなく 3 値にしてある — 「畳んでほしい」と「畳んだ」を
  //   分けないと、DMA が転送中の環の席を返してしまう (別の持ち主が bind できて
  //   しまう)。印を立てるのは呼び出し側、実際に畳むのはポンプ。
  static constexpr uint32_t CONNECTION_FREE = 0;
  static constexpr uint32_t CONNECTION_ACTIVE = 1;
  static constexpr uint32_t CONNECTION_CLOSING = 2;
  struct connection {
    volatile uint32_t active;
    uint32_t src;
    uint32_t dst;
    int32_t channel;
    uint32_t inflight; // 転送中のレコード数 (0 = 待機)
    uint32_t src_rd;   // 転送開始時の値 (完了時にここから進める)
    uint32_t dst_wr;
    uint32_t moved;    // 累計 (計装)
  };
  connection m_connections[CONNECTION_COUNT];
  volatile uint32_t m_connection_count;
  // ★ポンプは 1 コアだけが回す。両コアが同時に回すと、同じ接続に 2 本の
  //   転送を仕掛けてしまう。取れなかった側は**待たずに諦める** (次の周回で回る)。
  volatile uint32_t m_pump_lock;

  // per-thread の「今どのオブジェクトとして走っているか」の台帳。
  //  ★★スレッド自身のスタック上の呼び出しフレームから導出してはいけない。
  //    フレームは非特権オブジェクトが読み書きできる場所に住んでいるので、
  //    そこから identity を読むと**自分の呼び出し元を書き換えて他人を騙れる**。
  //    台帳をこちら側 (非特権から届かない場所) に持つのが偽装できない根拠。

  // 各 API。戻り値はそのまま発行元へ返る値。エラーは error 引数へ書く。
  uintptr_t create_object(uintptr_t id, uintptr_t entry, uintptr_t flags,
                          object_error &error);
  uintptr_t create_method_descriptor(uintptr_t target_id, uintptr_t method_index,
                                     object_error &error);
  // 名乗り。★保持して返すだけで、比較はしない (D26)。
  uintptr_t declare_name(uintptr_t name, object_error &error);
  // ---- ストリームの制御プレーン ------------------------------------------
  // ★持つのは**ディスクリプタを指すだけ**。記憶は生成したオブジェクトのもので、
  //   ここは「誰が producer / consumer か」を強制するためだけに居る。
  uintptr_t stream_create(uintptr_t rec_size, uintptr_t capacity,
                          uintptr_t flags, object_error &error);
  uintptr_t stream_open(uintptr_t id, object_error &error);
  uintptr_t stream_bind(uintptr_t id, uintptr_t which, object_error &error);
  uintptr_t stream_destroy(uintptr_t id, object_error &error);
  uintptr_t stream_push_n(uintptr_t id, uintptr_t request,
                          object_error &error);
  uintptr_t stream_pop_n(uintptr_t id, uintptr_t request,
                         object_error &error);
  uintptr_t stream_available(uintptr_t id, object_error &error);
  stream_entry *stream_lookup(uintptr_t id);
  bool stream_pin(uintptr_t id, stream_entry *&entry);
  void stream_unpin(stream_entry &entry);
  bool stream_stack_range(uint32_t thread, uintptr_t address,
                          uintptr_t bytes) const;
  // ★src の consumer 席と dst の producer 席を **DMA で直結する**。以後 src へ
  //   流れたものは「途中のオブジェクトが pop して push する」段を通らずに dst へ届く。
  //   中継オブジェクトが要らなくなるのが眼目で、そのために DMA を使う。
  uintptr_t stream_connect(uintptr_t src, uintptr_t dst, object_error &error);
  uintptr_t stream_disconnect(uintptr_t slot, object_error &error);
  // 接続を進める。★schedule() から呼ばれる。接続が 0 本なら数語読んで即戻る。
  void pump_connections();
  uintptr_t object_name(uintptr_t id, object_error &error);
  uintptr_t spawn_method(uintptr_t id, uintptr_t method, uintptr_t argument,
                         object_error &error);
  uintptr_t yield(object_error &error);
  uintptr_t sleep_us(uintptr_t microseconds, object_error &error);
  void exit_thread();
  uintptr_t kill_thread(uintptr_t thread, object_error &error);
  // ---- 割り込みと task (段 4) ----
  uintptr_t register_irq(uintptr_t request_ptr, object_error &error);
  uintptr_t unregister_irq(uintptr_t source, object_error &error);
  uintptr_t notify(uintptr_t source, object_error &error);
  uintptr_t donate(uintptr_t thread, object_error &error);
  uintptr_t create_task(uintptr_t request_ptr, object_error &error);
  bool privileged_caller(object_api api) const;
  // 受付スレッドを作って priority の task の根にする。
  bool create_receiver(uint32_t priority, uint32_t cap_cycles, uint32_t period_us,
                       object_error &error);

public:
  static void receiver_entry(uintptr_t); // 受付の本体 (作り直しもここから)
  void irq_deliver(uint32_t source);     // 源に登録されたメソッドを呼ぶ

private:
  // そのオブジェクトのスレッドを走らせてよいコア (0 = どこでもよい)。
  uint32_t object_affinity(uintptr_t id) const;
  // ★軸 B (Q8)。呼び出し元ではなく**対象オブジェクトの性質**として引く —
  //   object_protection/object_affinity と同じ形。
  uintptr_t object_region_base(uintptr_t id) const;
  uintptr_t object_region_limit(uintptr_t id) const;
  // そのオブジェクトの**種別**。カーネルは台帳を持たないので、CALL / SPAWN の
  // たびにここから引いて申告する (どの ID が何の役かを知っているのはこちらだけ)。
  object_kind object_kind_of(uintptr_t id) const {
    return id < OBJECT_COUNT ? row_load(m_objects[id].kind) : object_kind::PLAIN;
  }
  // target へ [base, limit) の読み専用窓を開示する。呼び出し元 (現在オブジェクト)
  // が特権でなければ拒否する — 「誰が誰に何を見せるか」を決める権限そのものが
  // 特権行為 (Q8)。base==limit==0 は「閉じる」。
  uintptr_t grant_region(uintptr_t target, uintptr_t base, uintptr_t limit,
                        object_error &error);
  // 生成時に宣言したアフィニティを差し替える。★次の SPAWN から効く
  //   (走っているスレッドは動かさない)。D48 の「コアごとに 1 本ずつ」用。
  uintptr_t set_object_affinity(uintptr_t id, uintptr_t cores,
                                object_error &error);
  uintptr_t export_method(uintptr_t method, uintptr_t entry,
                          object_error &error);
  void exit_method(uintptr_t target_depth, uintptr_t value, uintptr_t error);
  // 専用ハンドラ (HANDLER) からの子オブジェクトのメソッド終了転送 (重大指摘 2)
  void forward_child_exit(uintptr_t target_depth, uintptr_t value,
                          uintptr_t error);
  // 巻き戻さずにその場で答える (エラー返却)。
  void reply(object_error error, uintptr_t value);
  // 戻り先の絶対深さへ巻き戻す。失敗時は kernel_error を返す。
  uintptr_t return_to_depth(uint32_t target_depth, uintptr_t value,
                            uintptr_t error);

  void arena_init(arena &target, uintptr_t base, uintptr_t bytes);
  uintptr_t arena_allocate(arena &target, uintptr_t bytes, uintptr_t owner);
  bool arena_release(arena &target, uintptr_t handle);
  uintptr_t memory_allocate(uintptr_t bytes, object_error &error);
  uintptr_t memory_release(uintptr_t handle, object_error &error);
  uintptr_t memory_hand_over(uintptr_t handle, uintptr_t receiver,
                             object_error &error);
  uintptr_t memory_owner(uintptr_t handle, object_error &error);
  // ★錠を**既に持っている**呼び出し元のための素の実装。錠は再入できないので、
  //   API 側 (memory_owner) から中でもう一度取ると自分で自分を待つ。
  //   実際にそれで固まった: release が錠を持ったまま owner を呼んでいた。
  uintptr_t owner_of(uintptr_t handle, object_error &error) const;

  object_t m_objects[OBJECT_COUNT];
  // 記述子の表: [持ち主][index]。行の外に出した平坦な配列なので、持ち主の行を引かずに
  // (持ち主 × 16 + index) × 16 バイトのシフトだけで項目に届く。
  method_descriptor_entry m_descriptors[OBJECT_COUNT][METHOD_DESCRIPTOR_CAPACITY];
  [[no_unique_address]] descriptor_links<DIRECT_DESCRIPTORS> m_links;
  [[no_unique_address]] grant_faces<GRANT_TWO_FACES> m_grant;
  // スレッドごとの「どのオブジェクトのために作ったか」。方針側の台帳なのでここ。
  uint16_t m_thread_object[THREAD_COUNT];
  // 停止要求が出ているスレッド。★要求と回収を分けるための旗 (D55)。
  //   KILL_THREAD は suspend を撃ってここに印を付けるだけで、記憶を返すのは
  //   schedule() が「どのコアでも走っていない」ことを確かめたあと。
  //   ★錠の外からも読む (schedule の走査) ので volatile。見落としても
  //     次の周回で拾えるだけなので、原子性までは要らない。
  volatile uint8_t m_kill_pending[THREAD_COUNT];
  // ★起床時刻と時限は**方針**なのでカーネルではなくここが持つ (D1)。
  //   カーネルは「渡す機構」しか持たず、誰をいつ走らせるかは知らない。
  uint64_t m_wake_at[THREAD_COUNT];
  uint32_t m_budget[THREAD_COUNT];
  // 貸したスタック (終わったスレッドから返してもらうために覚えておく)。
  uintptr_t m_thread_stack[THREAD_COUNT];
  // 台帳は静的な特権専用簿記 arena から借りる。スタック上端への配置と MPU
  // 境界分割は採らない: PMSAv8 は有効 region の重複を許さず、他スレッド台帳の
  // 穴を開けられないため、休止中の別スレッドの台帳を書けてしまう。RP2040 も同様。
  uintptr_t m_thread_ledger[THREAD_COUNT];
  // 次に見るスレッド (round-robin の回転子)。自分の直後だけを見ると飢餓が出る。
  // ★rotor はコアごと。共有すると 2 コアが同じ順で舐めて同じ相手を取り合う
  //   (claim の CAS が正しく弾くので壊れはしないが、片方が毎回競り負けて空回りする)。
  uint32_t m_rotor[KERNEL::CORE_COUNT];
  // 共有台帳の錠。0 = 空き。SIO のハードウェアスピンロックは E2 erratum で使えない
  // ので LDREX/STREX (cas32) で組む。
  volatile uint32_t m_table_lock;
  arena m_bookkeeping; // カーネルの簿記へ貸す (非特権から届かない場所)
  arena m_objects_arena; // オブジェクトが読み書きする (非特権から届く場所)
  // 源の番号 (コア × 源) → 呼び先。試験の偽カーネルには源が無い。
  static constexpr uint32_t IRQ_TABLE = []<class K = KERNEL>() constexpr {
    if constexpr (requires { K::SOURCE_COUNT; })
      return (uint32_t)(K::CORE_COUNT * K::SOURCE_COUNT);
    else
      return 1u;
  }();
  uint16_t m_irq_object[IRQ_TABLE];
  uint8_t m_irq_method[IRQ_TABLE];
};

} // namespace templates
} // namespace shizuku
#endif // SHIZUKU_TEMPLATES_KERNEL_OBJECT_HPP
