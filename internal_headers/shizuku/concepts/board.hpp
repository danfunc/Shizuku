#ifndef SHIZUKU_CONCEPTS_BOARD_HPP
#define SHIZUKU_CONCEPTS_BOARD_HPP
#include <concepts>
#include <cstdint>
#include "shizuku/quiescence.hpp"
namespace shizuku {
namespace concepts {

// board = ボード/SoC 依存層の要件 (docs/record/kernel_v2_record.typ D2, PORT §5)。
// コア識別・時刻・例外ハンドラの結線・診断出力・(将来) コア起動とクロック API。
//
// - init(core)     : 例外ハンドラ (svc/切替/タイマ) の登録と優先度設定。
//                    ★優先度は「syscall > タイマ > 切替 (最低)」を必ず守る
//                    (concepts/arch.hpp の前提規約を参照)。ベクタテーブルが全コア
//                    共有の場合、登録自体を 1 回に抑える責務も board が持つ
// - core_num()     : 自コア番号 (0 起点)
// - launch_core()  : もう一方のコアを起こす
// - park/resume_other_cores() : 他コアを一時停止 / 再開 (XIP が止まる操作のため)
// - dma_claim/copy/busy/release : ストリームの接続に使う DMA (特権側が握る)
//   ★release が要る。掴んだきり返せないと**チャネルが漏れる**うえ、接続を
//     畳めない = 詰まった接続を外す手段が無くなる (再起動しか無くなる)。
// - time_us()      : 単調増加のマイクロ秒時刻 (全コア共通基準)
// - try_time_us(out): trap-safe bounded read; false if hardware did not become
//                    ready within a fixed number of reads. No unbounded wait.
// - cycles_per_us(): タイマの刻みを µs から換算するための実クロック。
//                    ★クロックを知っているのは board だけ (PORT §2.3)。上位は
//                      µs でしか話さないので、クロックを変えても上位は無傷
// - unprivileged_floor() : 非特権から届く最下位アドレス。カーネルの簿記を置いて
//                    よい場所の境界で、渡された記憶がここより上なら組み立ての誤り
// - diag_printf()  : 診断出力。**系が固まっても出る経路**であること (PORT §7)。
//                    カーネルと自己テストはここにしか出力しない
// - panic()        : カーネル自身の不変条件が壊れたときだけ呼ぶ (D12 / I-9)。
//                    オブジェクトの誤りでは決して呼ばない
// ★クロック変更はこの層の API として実装し、固定分周ハードコードの追従まで
//   board が面倒を見ること (PORT §2.3)。上位はクロックを直接触らない。
// - QUIESCE_MODE   : 猶予期間の作り方 (shizuku/quiescence.hpp)。宣言は必須で、
//                    無い board は concept を満たさない。コア数と合わない値も同じ。
//                    DOORBELL の board は quiesce() (全コアの静止を待つ) と、
//                    それを分けた quiesce_request / done / wait も持つ
template <typename BOARD>
concept board_quiescence =
    requires { requires std::same_as<decltype(BOARD::QUIESCE_MODE), const quiescence::mode>; } &&
    (BOARD::QUIESCE_MODE != quiescence::mode::SINGLE_CORE || BOARD::CORE_COUNT == 1) &&
    (BOARD::QUIESCE_MODE != quiescence::mode::DOORBELL ||
     (BOARD::CORE_COUNT > 1 && requires(uint32_t ticket) {
       { BOARD::quiesce() } -> std::same_as<bool>;
       { BOARD::quiesce_request() } -> std::same_as<uint32_t>;
       { BOARD::quiesce_done(ticket) } -> std::same_as<bool>;
       { BOARD::quiesce_wait(ticket) } -> std::same_as<bool>;
     }));

template <typename BOARD>
concept board_requires = board_quiescence<BOARD> && requires(uint32_t core, const char *text, uint64_t time) {
  { BOARD::init(core) };
  { BOARD::core_num() } -> std::same_as<uint32_t>;
  // もう一方のコアを起こす (CORE_COUNT == 1 の構成でも口は要る)。
  { BOARD::launch_core((void (*)())nullptr) };
  // 他コアを一時停止させる (flash の消去・書き込みのように、XIP ごと止まる操作用)。
  { BOARD::park_other_cores() };
  { BOARD::resume_other_cores() };
  // DMA (ストリームの接続に使う)。★チャネルは特権側が握る — MPU を素通りするため。
  { BOARD::diag_mute(true) };
  { BOARD::dma_claim() } -> std::same_as<int>;
  { BOARD::dma_busy(0) } -> std::same_as<bool>;
  { BOARD::dma_release(0) } -> std::same_as<void>;
  { BOARD::time_us() } -> std::same_as<uint64_t>;
  { BOARD::try_time_us(time) } -> std::same_as<bool>;
  { BOARD::cycles_per_us() } -> std::same_as<uint32_t>;
  { BOARD::unprivileged_floor() } -> std::same_as<uintptr_t>;
  { BOARD::diag_printf(text) };
  { BOARD::panic(text) };
};

} // namespace concepts
} // namespace shizuku
#endif // SHIZUKU_CONCEPTS_BOARD_HPP
