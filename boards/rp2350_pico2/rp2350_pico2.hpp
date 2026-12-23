#ifndef SHIZUKU_BOARDS_RP2350_PICO2_HPP
#define SHIZUKU_BOARDS_RP2350_PICO2_HPP
#include <cstdint>
#include "chips/rp2350/chip.hpp"
#include "shizuku/concepts/board.hpp"

namespace shizuku {
namespace boards {

// Raspberry Pi Pico 2 (RP2350, pico-sdk) の board バックエンド。実装は board.cpp。
class rp2350_pico2 {
public:
  static constexpr uint32_t CORE_COUNT = shizuku::chips::rp2350::chip::kCoreCount;
  static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::DOORBELL;
  // 全コアが SVC / PendSV の外に出るまで待つ。thread mode・割込み可・表の錠の外で呼ぶ。
  static bool quiesce();
  // quiesce() を分けた口。番号は表の錠の中で採ってよい。待つのは錠の外。
  static uint32_t quiesce_request();
  static bool quiesce_done(uint32_t ticket);
  static bool quiesce_wait(uint32_t ticket);
  // join したコアの bit (初期化と selftest の確認用)。
  static uint32_t quiesce_joined();
  // 呼んだコアの doorbell IRQ の優先度を読み返し、PendSV と同じか。
  static bool quiesce_priority_ok();
  // 呼び出したコアの例外設定を行う。ベクタテーブル (RAM) は両コア共有なので
  // ハンドラ登録は core0 の 1 回だけ、優先度 (SHPR, banked) は各コアで設定する。
  // ★優先度規約: SVC 最優先 > (タイマ) > PendSV 最低 (concepts/arch.hpp 参照)。
  static void init(uint32_t core);
  // このコアのメモリ保護を張る (region は per-core banked なので各コアで呼ぶ)。
  static void protection_init();
  // ★もう一方のコアを起こす。起こされた側は自分で BOARD::init(core) を呼んでから
  //   スレッドモードへ移る (優先度・MPU・SysTick は per-core banked なので、
  //   起こす側から設定してやることはできない)。
  static void launch_core(void (*entry)());
  // ★flash を消す/焼く間だけ、もう一方のコアを**RAM 上のコードで止める**。
  //   消去中は XIP そのものが止まる = flash 上のコードを誰も実行できないので、
  //   相手が flash を踏んだ瞬間に死ぬ。止めるのは「行儀」ではなく機械の要求。
  //   ★止まっている間、相手のコアは何も進まない。**書き込みは両方のコアを
  //     止める操作**であって、周期スレッドの隣で気軽に呼ぶものではない。
  static void park_other_cores();
  static void resume_other_cores();
  // ---- DMA -----------------------------------------------------------------
  // ★DMA は **MPU を素通りする**。チャネルをオブジェクトへ渡すと、非特権の
  //   オブジェクトが任意の番地を読み書きできてしまい、region を張った意味が消える。
  //   だからチャネルはここ (特権側) が握り、オブジェクトには「繋いでくれ」という
  //   要求しか許さない。
  // ★診断出力を黙らせる。GDB が繋がっている間は同じ CDC を GDB が使うので、
  //   人間向けの文字を混ぜると相手のプロトコルが壊れる。**譲るための口**。
  static void diag_mute(bool quiet);
  static int dma_claim();
  static void dma_copy(int channel, const void *from, void *to, uint32_t bytes);
  static bool dma_busy(int channel);
  static void dma_release(int channel);
  static uint32_t core_num() { return shizuku::chips::rp2350::chip::core_id(); }
  static uint64_t time_us();
  // task の眠りと補充のアラーム (TIMER1、コアごとに 1 本) と、別コアへの知らせ (doorbell)。
  static constexpr bool has_task_alarm() { return true; }
  static void task_alarm(uint64_t deadline_us);
  static void task_kick(uint32_t core);
  // task の受付に回す IRQ (段 4)。割り込みは呼んだコアの NVIC だけで有効にする。
  static constexpr uint32_t IRQ_COUNT = 52;
  static bool irq_attach(uint32_t irq); // 持ち主のある IRQ は断る
  static void irq_detach(uint32_t irq);
  static void irq_mask(uint32_t irq);
  static void irq_unmask(uint32_t irq);
  static void irq_clear_pending(uint32_t irq);
  static bool try_time_us(uint64_t &out);
  // ★クロックを知っているのは board (PORT §2.3)。上位は µs でしか話さない。
  static uint32_t cycles_per_us();
  // ★非特権オブジェクトから届く最下位アドレス (= ヒープ先頭)。これより下 (静的領域)
  //   は region の外なので特権のみ。カーネルの簿記をどこに置いてよいかの境界。
  static uintptr_t unprivileged_floor();
  // 診断出力。現状は pico-sdk の printf 直行 (USB CDC)。
  // TODO(PORT §7): 「固まっても出る経路」(リング + タイマからの同期排出) へ置き換える。
  static void diag_printf(const char *format, ...) __attribute__((format(printf, 1, 2)));
  static void diag_drain();
  [[noreturn]] static void panic(const char *message);
};

static_assert(shizuku::concepts::board_requires<rp2350_pico2>,
              "rp2350_pico2 does not satisfy the board concept");

} // namespace boards
} // namespace shizuku
#endif // SHIZUKU_BOARDS_RP2350_PICO2_HPP
