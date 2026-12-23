#ifndef SHIZUKU_TASK_CALLEES_HPP
#define SHIZUKU_TASK_CALLEES_HPP
// task の実機試験 (source/selftest/task_stress.cpp の区間 4) の非特権の呼び先の本体と、窓の中身。
// ★貸与窓は読むだけの arch がある (GRANT_ACCESS)。中身は呼び手が先に書き、呼び先は読むだけにする。
#include <cstdint>

namespace shizuku::selftest::task_callees {

inline constexpr uint32_t WINDOW_WORDS = 16;
[[gnu::always_inline]] constexpr uint32_t data_word(uint32_t seed, uint32_t i) { return seed ^ (i + 0x100u); }
[[gnu::always_inline]] constexpr uint32_t lent_word(uint32_t seed, uint32_t i) { return seed ^ (i + 0x200u); }

// 呼び手が呼ぶ前に貸す中身を書く。
inline void fill_lent(uint32_t seed, volatile uint32_t *lent) {
  for (uint32_t i = 0; i < WINDOW_WORDS; ++i) lent[i] = lent_word(seed, i);
}

// 自分の stack・data 窓・貸与窓を触り、wait(seed) の間に横取りされる。戻り = 壊れていた数。
template <class Wait>
[[gnu::always_inline]] inline uintptr_t hold(uint32_t seed, volatile uint32_t *data,
                                             const volatile uint32_t *lent, Wait wait) {
  volatile uint32_t words[WINDOW_WORDS];
  uint32_t errors = 0;
  for (uint32_t i = 0; i < WINDOW_WORDS; ++i) {
    words[i] = seed + i;
    data[i] = data_word(seed, i);
    errors += lent[i] != lent_word(seed, i);
  }
  errors += wait(seed);
  // 横取りから戻った後も窓が開いていなければ、ここで fault する。
  for (uint32_t i = 0; i < WINDOW_WORDS; ++i) {
    errors += words[i] != seed + i;
    errors += data[i] != data_word(seed, i);
    errors += lent[i] != lent_word(seed, i);
  }
  return errors;
}

// 横取りした側の呼び先。呼び手は先に lent へ x を書く。戻り = 壊れていた数。
[[gnu::always_inline]] inline uintptr_t other(uint32_t x, volatile uint32_t *data,
                                              const volatile uint32_t *lent) {
  data[x % WINDOW_WORDS] = x;
  return lent[x % WINDOW_WORDS] != x;
}

} // namespace shizuku::selftest::task_callees
#endif
