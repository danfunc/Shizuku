// FPCA=1 の SVC で積まれた拡張フレーム (26 語 = 104B) の扱い。
// asm もカーネルの型も使わない部分だけを置き、host で試験する (tests/armv8m_fp_frame_test.cpp)。
#pragma once
#include <cstdint>

namespace shizuku::armv8m_fp_frame {

inline constexpr unsigned CORE_WORDS = 8;      // r0-r3, r12, lr, pc, xPSR
inline constexpr unsigned FP_WORDS = 18;       // s0-s15, FPSCR, 予約
inline constexpr uint32_t EXC_FTYPE = 0x10u;   // EXC_RETURN bit4: 1 = 基本フレーム

enum class action : uint8_t {
  KEEP,         // 同じ活性化へ戻る、または復帰先が基本フレーム: フレームを書き換えない
  SCRUB_RESULT, // float / double の戻り: 拡張のまま s0 / s1 以外を消す
  COMPACT,      // 呼び先への入場・呼び元への戻り: 基本フレームにする
};

[[gnu::always_inline]] inline action choose(uint32_t exc_return, bool float_result, bool returned) {
  if (exc_return & EXC_FTYPE) return action::KEEP;
  return float_result && returned ? action::SCRUB_RESULT : action::COMPACT;
}

// volatile の barrier は、ループを memset (flash) の呼出しへ置き換えさせないため。
[[gnu::always_inline]] inline void scrub_result(uint32_t *words) {
  for (unsigned i = CORE_WORDS + 2; i < CORE_WORDS + FP_WORDS; ++i) {
    words[i] = 0;
    __asm__ volatile("" ::: "memory");
  }
}

// 8 語を FP_WORDS だけ上へ移し、空いた所を消す。戻り値は基本フレームの先頭。
// 拡張フレームの上端 = 基本フレームの上端なので、復帰後の SP と xPSR bit9 は変わらない。
[[gnu::always_inline]] inline uint32_t *compact(uint32_t *words) {
  for (unsigned i = 0; i < CORE_WORDS; ++i) words[FP_WORDS + i] = words[i];
  for (unsigned i = 0; i < FP_WORDS; ++i) {
    words[i] = 0;
    __asm__ volatile("" ::: "memory");
  }
  return words + FP_WORDS;
}

} // namespace shizuku::armv8m_fp_frame
