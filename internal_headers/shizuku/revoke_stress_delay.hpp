#pragma once
#ifndef SHIZUKU_REVOKE_STRESS_DELAY_HPP
#define SHIZUKU_REVOKE_STRESS_DELAY_HPP
// 印ありの負荷試験の像だけ: 競合の窓を広げる遅延。空転するだけで、MPU にも表にも書かず、
// 割込みの状態も変えない。試験の段が delay_points を立てている間だけ効く。
#include <cstdint>

namespace shizuku::revoke_stress_marks {
enum : uint32_t { DELAY_CALL = 1, DELAY_RESUME = 2, DELAY_WRITER = 4 };
inline volatile uint32_t delay_points = 0;
inline uint32_t delay_state = 0x9E3779B9u; // 両コアで共有する (乱れても乱数のまま)

inline uint32_t delay_random() {
  uint32_t x = delay_state;
  x ^= x << 13;
  x ^= x >> 17;
  x ^= x << 5;
  return delay_state = x ? x : 1u;
}
// 1 回が 3 cycle 前後。
inline void delay_spin(uint32_t n) {
#if defined(__arm__)
  if (n)
    asm volatile("1: subs %0, #1\n bne 1b" : "+l"(n) :: "cc");
#else
  for (volatile uint32_t i = 0; i < n; i = i + 1) {
  }
#endif
}
// 書き手: 毎回 0〜約 4000 cycle。置く 2 か所はどちらも後ろに猶予期間の待ち (か、それを
// 壊した版の残り) があるので、正しい版では遅らせても違反しない。
//  - 世代を公開した後、doorbell を鳴らす前 (読み手が古い窓を持ったまま次の呼出しへ進める)。
//  - 記述子の状態を書く前 (状態を猶予期間の後で書く版で、呼び手が古い状態を読める)。
inline void delay_writer() {
  if (delay_points & DELAY_WRITER)
    delay_spin(delay_random() % 1334u);
}
// 呼んでいる最中の取消し (GRANT / 差し替え / set_bounds・revoke / EXPORT) の数。試験は呼ぶ前に増やし、
// 返った後で減らす。非特権の呼び先も EXPORT を出すので、語は U から書ける領域に置いてここから指す。
// 読む順: 公開値と比べた後で読む。このコアは SVC / PendSV の中で doorbell を受けないので、この例外で
// 古い窓を張った取消しはここを抜けるまで最後の待ちが終わらず、1 以上が読める。0 なら違いを作った取消しは
// この例外より前に返っている。別の取消しが重なると during に数える (合否には取消しの無い時間が要る)。
inline const volatile uint32_t *inflight = nullptr;
inline bool revoking() { return inflight && __atomic_load_n(inflight, __ATOMIC_SEQ_CST) != 0; }

// 遅延の間に、確かめた呼び先が取り消された回数と、その時点の取消しの呼出しの有無。
struct call_counters {
  uint32_t call_overlap, call_revoked_during, call_revoked_after;
};
inline call_counters calls[2];

// A 点: 呼び先の行・記述子の検査を通ってから入るまで。1/8 の回だけ 0〜約 2000 cycle 遅らせ、
// current() で検査をやり直す。取り消されていたら、その取消しが返るかを上限つきで待つ。
// この例外の中では doorbell を受けないので、正しい版の取消しはここで待つ限り返らない
// (上限で抜けて during)。inflight が 0 = 返った後の呼び先へ入る (違反)。
// 上限は約 0.3 ms (150 MHz)。監査あり (取消し 1 回に約 100 us) の取消し 2 回が返り終わる長さ。
template <class Current>
[[gnu::noinline]] inline void delay_call(uint32_t core, Current current) {
  if (!(delay_points & DELAY_CALL))
    return;
  const uint32_t r = delay_random();
  if (r & 7u)
    return;
  delay_spin((r >> 3) % 667u);
  if (current())
    return;
  for (uint32_t i = 0; i < 1600u && revoking(); ++i)
    delay_spin(8);
  call_counters &c = calls[core];
  ++c.call_overlap;
  ++(revoking() ? c.call_revoked_during : c.call_revoked_after);
}

} // namespace shizuku::revoke_stress_marks
#endif
