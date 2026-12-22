#pragma once
#ifndef SHIZUKU_REVOKE_STRESS_RETRY_HPP
#define SHIZUKU_REVOKE_STRESS_RETRY_HPP
#include "shizuku/object_api.hpp"
#include <stdint.h>

// 負荷試験の呼び手側の再試行。object_error::RETRY は「呼び先に入らず副作用も無い」ので、
// 同じ引数で上限まで呼び直し、最後の結果を返す。
namespace shizuku::revoke_stress_retry {
// RETRY を持たない土台でもコンパイルできる形にする (その値はカーネルが返さない)。
template <class E = object_error> consteval uintptr_t retry_code() {
  if constexpr (requires { E::RETRY; })
    return static_cast<uintptr_t>(E::RETRY);
  else
    return ~static_cast<uintptr_t>(0);
}

// total = 返った RETRY の数、max = 1 回の呼出しで呼び直した回数の最大、
// exhausted = 上限まで呼び直しても RETRY だった呼出し。両コアと非特権から数える。
struct stats_t {
  volatile uint32_t total, max, exhausted;
};

template <class Attempt>
[[gnu::always_inline]] inline auto call(stats_t &stats, uint32_t limit, uintptr_t retry,
                                        Attempt attempt) {
  auto result = attempt();
  uint32_t again = 0;
  while (result.error == retry && again < limit) {
    ++again;
    result = attempt();
  }
  const bool gave_up = result.error == retry;
  if (again || gave_up) {
    __atomic_add_fetch(&stats.total, again + gave_up, __ATOMIC_SEQ_CST);
    uint32_t seen = __atomic_load_n(&stats.max, __ATOMIC_SEQ_CST);
    while (seen < again && !__atomic_compare_exchange_n(&stats.max, &seen, again, false,
                                                        __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)) {
    }
    if (gave_up)
      __atomic_add_fetch(&stats.exhausted, 1u, __ATOMIC_SEQ_CST);
  }
  return result;
}
} // namespace shizuku::revoke_stress_retry
#endif
