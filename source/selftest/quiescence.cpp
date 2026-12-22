// ===========================================================================
//  猶予期間 (shizuku/quiescence.hpp) の実機検査。doorbell を持つ構成だけ
// ===========================================================================
//  ★2 コアから同時に quiesce() を出しても終わること、WFI で寝ているコアが起きて
//    ack すること、doorbell IRQ の優先度が前提どおりであること。
//    1 回でも ack が欠ければ quiesce() は 2 秒で panic する (黙って通らない)。
#include "shizuku/kernel.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/selftest.hpp"

namespace shizuku {
namespace selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

constexpr uintptr_t OBJECT_PEER = object_id::quiesce_peer;
constexpr uintptr_t METHOD_MAIN = 0;
constexpr uint32_t ROUNDS = 1000;
constexpr uint32_t WFI_LIMIT_US = 1000;

volatile uint32_t g_priority_ok[2];
volatile uint32_t g_ok_rounds[2];
volatile uint32_t g_ready[2];
volatile uint32_t g_done[2];
volatile uint32_t g_wfi_stop;
volatile uint32_t g_wfi_entered;

void check(const char *name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    ++passed;
    BOARD::diag_printf("[SELFTEST] PASS %s (=%lu)\n", name, got);
  } else {
    ++failed;
    record_fail(name, got, want);
    BOARD::diag_printf("[SELFTEST] FAIL %s: got %lu want %lu\n", name, got, want);
  }
}

uintptr_t api(object_api number, uintptr_t a1 = 0, uintptr_t a2 = 0, uintptr_t a3 = 0) {
  return ARCH::syscall((uintptr_t)number, a1, a2, a3).error;
}

// slot = 走っているコア (affinity で固定)。role 0 = 相互要求、1 = WFI で寝る。
uintptr_t peer(uintptr_t role, uintptr_t, uintptr_t, uintptr_t) {
  const uint32_t core = BOARD::core_num();
  if (role == 1) {
    while (!g_wfi_stop) {
      g_wfi_entered = 1;
      asm volatile("dsb\n wfi" ::: "memory");
    }
    g_done[core] = 1;
    return 0;
  }
  g_priority_ok[core] = BOARD::quiesce_priority_ok() ? 1u : 0u;
  g_ready[core] = 1;
  // 両方そろってから始める (片方が終わってから他方が走ると「同時」にならない)。
  const uint64_t start = BOARD::time_us();
  while (!g_ready[core ^ 1u] && BOARD::time_us() - start < 1'000'000) {
  }
  if (!g_ready[core ^ 1u]) {
    g_done[core] = 1; // ok_rounds = 0 のまま = FAIL になる
    return 0;
  }
  uint32_t ok = 0;
  for (uint32_t round = 0; round < ROUNDS; ++round)
    ok += BOARD::quiesce() ? 1u : 0u;
  g_ok_rounds[core] = ok;
  g_done[core] = 1;
  return 0;
}

bool spawn_on(uint32_t core, uintptr_t role) {
  return api(object_api::SET_OBJECT_AFFINITY, OBJECT_PEER, 1u << core) == 0 &&
         api(object_api::SPAWN, OBJECT_PEER, METHOD_MAIN, role) == 0;
}

// ★上限つき。固まったら FAIL として残して先へ進む。
bool wait_for(const volatile uint32_t &flag) {
  const uint64_t start = BOARD::time_us();
  while (!flag) {
    if (BOARD::time_us() - start > 5'000'000)
      return false;
    api(object_api::YIELD);
  }
  return true;
}

} // namespace

void quiescence_probe() {
  BOARD::diag_printf("[SELFTEST] quiescence probe start\n");
  const uint32_t joined = BOARD::quiesce_joined();
  check("quiescence: both cores joined", joined == 0b11, joined, 0b11);
  if (joined != 0b11)
    return;

  api(object_api::CREATE_OBJECT, OBJECT_PEER, method_entry<ARCH, &peer>(),
      OBJECT_PRIVILEGED);

  // ---- 2 コアが同時に要求し続ける -----------------------------------------
  // core1 を先に起こす: core0 の peer が先に走ると相手を待って core0 を塞ぐ。
  const bool spawned = spawn_on(1, 0) && spawn_on(0, 0);
  check("quiescence: peers spawned on both cores", spawned, spawned, 1);
  const bool finished = spawned && wait_for(g_done[0]) && wait_for(g_done[1]);
  check("quiescence: concurrent requests from both cores finished",
        finished && g_ok_rounds[0] == ROUNDS && g_ok_rounds[1] == ROUNDS,
        g_ok_rounds[0] + g_ok_rounds[1], 2 * ROUNDS);
  check("quiescence: core0 doorbell priority equals PendSV", g_priority_ok[0] == 1,
        g_priority_ok[0], 1);
  check("quiescence: core1 doorbell priority equals PendSV", g_priority_ok[1] == 1,
        g_priority_ok[1], 1);

  // ---- WFI で寝ているコアが起きて ack する ---------------------------------
  g_done[1] = 0;
  g_wfi_stop = 0;
  g_wfi_entered = 0;
  const bool sleeper = spawn_on(1, 1) && wait_for(g_wfi_entered);
  for (const uint64_t from = BOARD::time_us(); BOARD::time_us() - from < 100;) {
  } // wfi に入るのを待つ
  const uint64_t before = BOARD::time_us();
  const bool acked = sleeper && BOARD::quiesce();
  const uint32_t elapsed = (uint32_t)(BOARD::time_us() - before);
  check("quiescence: core in WFI wakes and acknowledges",
        acked && elapsed < WFI_LIMIT_US, elapsed, WFI_LIMIT_US);
  g_wfi_stop = 1;
  // flag の確認と wfi の間に bell が来ると寝直すので、終わるまで起こし続ける。
  for (const uint64_t from = BOARD::time_us();
       sleeper && !g_done[1] && BOARD::time_us() - from < 5'000'000;) {
    BOARD::quiesce();
    api(object_api::YIELD);
  }

  // ---- 1 回の所要 cycles (情報。合否にしない) ------------------------------
  if (ARCH::cycle_counter_enable()) {
    uint32_t lo = ~0u, hi = 0;
    for (uint32_t i = 0; i < 100; ++i) {
      const uint32_t t0 = ARCH::cycle_counter_read();
      BOARD::quiesce();
      const uint32_t cycles = ARCH::cycle_counter_read() - t0;
      lo = cycles < lo ? cycles : lo;
      hi = cycles > hi ? cycles : hi;
    }
    BOARD::diag_printf("[QUIESCE] synchronize cycles min=%lu max=%lu (n=100)\n",
                       (unsigned long)lo, (unsigned long)hi);
  }
  BOARD::diag_printf("[SELFTEST] quiescence probe done\n");
}

} // namespace selftest
} // namespace shizuku
