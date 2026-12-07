#ifndef SHIZUKU_SELFTEST_HPP
#define SHIZUKU_SELFTEST_HPP
#include <cstdint>
#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_COMPARE)
#include <array>
#include <cstdio>
#include <type_traits>
#include <utility>
#endif

// カーネルの自己テスト (DESIGN §16)。破っても静かに壊れる不変条件はここで守る。
// ★梯子式に組むこと: 1 段の最小プローブ → FP 活性 → N 段ネスト → 異常系。
//   いきなり多段を試すと、1 段目の不具合と往復の不具合を切り分けられない。
// ★テストはオブジェクトランドの API しか使わない (カーネルのプリミティブは
//   撃てない)。つまり検査するのは近道ではなく実経路そのものになる。
namespace shizuku {
namespace selftest {


// 梯子の通算結果。★起動時の出力はホストが繋ぐ前に流れて消えることがあるので
// (PORT §7 の罠)、**いつ繋いでも結果が分かる**ように生存表示へ載せる。
extern uint32_t passed;
extern uint32_t failed;

// FAIL の原文を RAM に保持し、定常ループで再出力する (起動直後の出力は CDC の
// TX バッファから溢れて欠けるため)。name は静的文字列であること。
void record_fail(const char *name, unsigned long got, unsigned long want);

// メソッド呼び出しの梯子。結果は BOARD::diag_printf へ出す。
void call_ladder();

// 親 handler 自動バインディングとルーティングの検証プローブ
void handler_binding_probe();
void kernel_services_probe();
void kernel_services_isr_result();


// 呼び出しの費用の実測 (svc 往復 / メソッド呼び出し)。DWT CYCCNT でサイクルを数える。
// ★「約 600 cycle」という主張に測定コードが無かったので、その穴を埋めるもの。
void call_cost();
// RP2350 (ARMv8-M): 非特権 (U-mode) 同士の IPC コスト実測 (CALL_METHOD / CALL_METHOD_DESCRIPTOR)
void rp2350_u_cost();
#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_COMPARE)
struct ipc_cdc_report {
  static constexpr bool summary_only = true;
  template<class... Args>
  static void diag_printf(const char *format, Args... args) {
    if (!(fits(args) && ...)) {
      mark_incomplete();
      return;
    }
    const std::array<uint32_t, sizeof...(Args)> words{encode(args)...};
    append(format, &render<Args...>, words.data(), words.size());
  }
  // During selftest the reports go to the retained log. The stress loop drains CDC.
  static void diag_drain() {}

private:
  using renderer = int (*)(char *, size_t, const char *, const uint32_t *);
  static void append(const char *format, renderer render, const uint32_t *words, size_t count);
  static void mark_incomplete();

  template<class T> static bool fits(T value) {
    if constexpr (std::is_pointer_v<T>) {
      static_assert(sizeof(T) == sizeof(uint32_t));
      return true;
    } else if constexpr (std::is_signed_v<T>) {
      return value >= INT32_MIN && value <= INT32_MAX;
    } else {
      return value <= UINT32_MAX;
    }
  }
  template<class T> static uint32_t encode(T value) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<uintptr_t>(value);
    else return static_cast<uint32_t>(value);
  }
  template<class T> static T decode(uint32_t word) {
    if constexpr (std::is_pointer_v<T>) return reinterpret_cast<T>(static_cast<uintptr_t>(word));
    else if constexpr (std::is_signed_v<T>) return static_cast<T>(static_cast<int32_t>(word));
    else return static_cast<T>(word);
  }
  template<class... Args, size_t... I>
  static int format_record(char *line, size_t size, const char *format,
                           const uint32_t *words, std::index_sequence<I...>) {
    return std::snprintf(line, size, format, decode<Args>(words[I])...);
  }
  template<class... Args>
  static int render(char *line, size_t size, const char *format, const uint32_t *words) {
    return format_record<Args...>(line, size, format, words, std::index_sequence_for<Args...>{});
  }
};
void replay_ipc_report();
#endif
// RP2350 (ARMv8-M): S0 SVC 往復の内訳実測 (CTX_SAVE, dispatch, restore, residual)
void rp2350_svc_breakdown();
// レジスタ漏洩防止試験 (Register Leakage Prevention Test)
void register_leak_test();


// ★結果は生存表示にも載せる (起動時の出力はホストが繋ぐ前に消えるため)。
// 単位はサイクル。測定枠の費用 (cost_baseline) は既に引いてある。
extern uint32_t cost_baseline;
extern uint32_t cost_direct;
extern uint32_t cost_svc;
extern uint32_t cost_call1;
extern uint32_t cost_call_parent_child;
extern uint32_t cost_call2;

// スレッドと実行権の梯子: 1 本起こす → 譲り合う → 時限つきで貸す → 返さない相手を
// 取り上げる。**取り上げが効くこと**が「1 つの暴走が全系を凍らせない」の証拠になる。
void thread_ladder();

// 実行権を渡す API (RUN_FOR / YIELD) による共有メールボックスのポーリング往復の実測。
// 特権 thread 同士。結果は [COST-MBOX] 行と shizuku_mbox_cost_record (JTAG / SWD 用) に出す。
void mailbox_switch();

// 記憶の貸し借りが定数時間であることの実測。★空きの散らばり方を変えても費用が
// 変わらないことを見る — 「O(1) にした」は主張であって、証拠はこの差の無さのほう。
void memory_ladder();

// 非特権オブジェクトが本当に非特権で走っているかを、対象自身に申告させて確かめる。
void unprivileged_probe();
// プローブが自分で読んで持ち帰った CONTROL。定期報告に載せて、いつ繋いでも
// 「本当に非特権で走ったのか」を確かめられるようにする。
extern uintptr_t unprivileged_control;
extern uintptr_t privileged_control;

// 2 コア目が本当にスレッドを走らせているかを、そのスレッド自身に申告させる。
void multicore_probe();

// ストリームの梯子: 2 コアで押し引きして、1 個も落とさず順序どおりに届くかを見る。
void stream_ladder();

// 非特権オブジェクトが flash をストリーム越しに読み書きできるか。
void flash_stream_ladder();

// 自己ホスト型デバッグ: プローブ無しで止めて、また走らせられるか。
void debug_ladder();

// 負荷試験: ランダムな長さの仕事をするスレッドを何本か走らせ、周期スレッドが
// 締切をどれだけ外すか (揺らぎ) を測り続ける。目視ではなく数字で見る。
// 戻り = blink (LED を叩く周期スレッド) のスレッド番号。
uint32_t stress_launch();

} // namespace selftest
} // namespace shizuku
#endif // SHIZUKU_SELFTEST_HPP
