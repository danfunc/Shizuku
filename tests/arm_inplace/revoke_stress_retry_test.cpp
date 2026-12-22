// 負荷試験の再試行の数え方を host で固定する (判定はこの数に依る)。
#include "shizuku/revoke_stress_retry.hpp"
#include <assert.h>

using namespace shizuku;

namespace {
enum struct with_retry : uintptr_t { OK, RETRY = 25 };
enum struct without_retry : uintptr_t { OK };
static_assert(revoke_stress_retry::retry_code<with_retry>() == 25);
static_assert(revoke_stress_retry::retry_code<without_retry>() == ~static_cast<uintptr_t>(0));

struct result_t {
  uintptr_t error, value;
};
// 先頭の retries 回は RETRY、その後は final を返す呼出し。
struct script_t {
  uint32_t retries;
  uintptr_t final;
  uint32_t attempts = 0;
  result_t operator()() {
    return ++attempts <= retries ? result_t{25, 0} : result_t{final, 7};
  }
};
result_t run(revoke_stress_retry::stats_t &stats, script_t &script) {
  return revoke_stress_retry::call(stats, 4, 25, [&] { return script(); });
}
} // namespace

int main() {
  revoke_stress_retry::stats_t stats{};
  script_t immediate{0, 0};
  assert(run(stats, immediate).error == 0 && immediate.attempts == 1);
  assert(stats.total == 0 && stats.max == 0 && stats.exhausted == 0);

  script_t three{3, 0};
  const result_t ok = run(stats, three);
  assert(ok.error == 0 && ok.value == 7 && three.attempts == 4);
  assert(stats.total == 3 && stats.max == 3 && stats.exhausted == 0);

  // RETRY の後の恒久的なエラー (STALE_DESCRIPTOR = 23) はそのまま呼び手へ届く。
  script_t stale{1, 23};
  assert(run(stats, stale).error == 23 && stale.attempts == 2);
  assert(stats.total == 4 && stats.max == 3 && stats.exhausted == 0);

  // 上限ちょうどは成功、超えたら RETRY のまま返して数える。
  script_t at_limit{4, 0};
  assert(run(stats, at_limit).error == 0 && at_limit.attempts == 5);
  assert(stats.total == 8 && stats.max == 4 && stats.exhausted == 0);
  script_t over{5, 0};
  assert(run(stats, over).error == 25 && over.attempts == 5);
  assert(stats.total == 13 && stats.max == 4 && stats.exhausted == 1);
  return 0;
}
