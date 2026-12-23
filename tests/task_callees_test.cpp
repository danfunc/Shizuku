// task の実機試験の非特権の呼び先を、読むだけの貸与窓 (armv8m の GRANT_ACCESS。protection_backend_armv8m_test が縛る)
// に見立てた host の頁の上で走らせる。
#include "shizuku/task_callees.hpp"

#include <csetjmp>
#include <csignal>
#include <cstdio>
#include <sys/mman.h>
#include <unistd.h>

namespace callees = shizuku::selftest::task_callees;

int failures = 0;
void check(bool ok, const char *name) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) ++failures;
}

sigjmp_buf g_fault;
void on_fault(int) { siglongjmp(g_fault, 1); }

volatile uint32_t *g_lent = nullptr;
size_t g_page = 0;
volatile uint32_t g_data[callees::WINDOW_WORDS];

// 呼び先が走る間、貸与窓は読むだけ。
void lend(bool to_callee) {
  mprotect(const_cast<uint32_t *>(g_lent), g_page, to_callee ? PROT_READ : PROT_READ | PROT_WRITE);
}

// 呼び先を走らせる。fault したら false。
template <class Callee> bool run(Callee callee, uintptr_t &value) {
  bool finished = false;
  lend(true);
  if (sigsetjmp(g_fault, 1) == 0) {
    value = callee();
    finished = true;
  }
  lend(false);
  return finished;
}

int main() {
  g_page = (size_t)sysconf(_SC_PAGESIZE);
  g_lent = static_cast<uint32_t *>(
      mmap(nullptr, g_page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANON, -1, 0));
  signal(SIGSEGV, on_fault);
  signal(SIGBUS, on_fault);
  const uint32_t seed = 0x3f000000u;
  uintptr_t value = 1;
  const auto quiet = [](uint32_t) { return 0u; };

  callees::fill_lent(seed, g_lent);
  check(run([&] { return callees::hold(seed, g_data, g_lent, quiet); }, value),
        "the held callee stays inside its windows");
  check(value == 0, "the held callee sees both windows intact");
  bool kept = true;
  for (uint32_t i = 0; i < callees::WINDOW_WORDS; ++i)
    kept = kept && g_data[i] == callees::data_word(seed, i) && g_lent[i] == callees::lent_word(seed, i);
  check(kept, "the caller finds the written data and the lent words");

  // 横取りの間に中身が変われば数える (別の窓が張られたまま戻ったときの見え方)。
  run([&] { return callees::hold(seed, g_data, g_lent, [](uint32_t) { g_data[3] = 0; return 0u; }); }, value);
  check(value == 1, "a changed data word is counted");
  run([&] {
    return callees::hold(seed, g_data, g_lent, [](uint32_t) {
      lend(false);
      g_lent[5] = 0;
      lend(true);
      return 0u;
    });
  }, value);
  check(value == 1, "a changed lent word is counted");
  callees::fill_lent(seed ^ 1u, g_lent);
  run([&] { return callees::hold(seed, g_data, g_lent, quiet); }, value);
  check(value == 2 * callees::WINDOW_WORDS, "someone else's lent words are counted before and after");

  g_lent[7] = 23;
  check(run([&] { return callees::other(23, g_data, g_lent); }, value) && value == 0 && g_data[7] == 23,
        "the preempting callee uses its own windows");
  check(run([&] { return callees::other(22, g_data, g_lent); }, value) && value == 1,
        "the preempting callee reports a foreign lent window");
  std::printf(failures == 0 ? "ALL PASS\n" : "%d FAILED\n", failures);
  return failures != 0;
}
