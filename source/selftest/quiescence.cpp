// ===========================================================================
//  猶予期間 (shizuku/quiescence.hpp) の実機検査。doorbell を持つ構成だけ
// ===========================================================================
//  ★2 コアから同時に quiesce() を出しても終わること、WFI で寝ているコアが起きて
//    ack すること、doorbell IRQ の優先度が前提どおりであること。
//    1 回でも ack が欠ければ quiesce() は 2 秒で panic する (黙って通らない)。
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/selftest.hpp"

namespace shizuku {
namespace selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

// 番号は増やさない: call_cost が riscv でだけ使うもので、この検査を動かす RP2350 では空いている。
constexpr uintptr_t OBJECT_PEER = object_id::cost_dleaf;
constexpr uintptr_t METHOD_MAIN = 0;
constexpr uint32_t ROUNDS = 1000;
constexpr uint32_t WFI_LIMIT_US = 1000;

volatile uint32_t g_priority_ok[2];
volatile uint32_t g_ok_rounds[2];
volatile uint32_t g_ready[2];
volatile uint32_t g_done[2];
volatile uint32_t g_wfi_stop;
volatile uint32_t g_wfi_entered;

// ---- 取消しと並走する呼出し ------------------------------------------------
constexpr uintptr_t OBJECT_TARGET = object_id::cost_dnest;
// 1 回ごとに持ち主の項目を 1 つ使い切る (REVOKED は再利用しない) ので、容量 16 より小さく。
constexpr uint32_t REVOKE_ROUNDS = 12;
constexpr uint32_t CALLS_BEFORE_REVOKE = 100;
constexpr uint32_t CALLS_AFTER_REVOKE = 100;
constexpr uint32_t ROUND_LIMIT_US = 1'000'000;
uint32_t g_round, g_armed, g_revoked, g_acked;
volatile uint32_t g_ok_calls, g_stale_after, g_ok_after, g_unexpected, g_caller_done;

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

uintptr_t target(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }

uint32_t load(const uint32_t &word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
void store(uint32_t &word, uint32_t value) { __atomic_store_n(&word, value, __ATOMIC_RELEASE); }

// word が value になるのを上限つきで待つ。
bool await(const uint32_t &word, uint32_t value) {
  const uint64_t start = BOARD::time_us();
  while (load(word) != value) {
    if (BOARD::time_us() - start > ROUND_LIMIT_US)
      return false;
  }
  return true;
}

// 別コアで記述子を呼び続ける側。取消しが返った (g_revoked を見た) 後に始めた呼出しは
// 1 回も通ってはならない。
void call_across_revokes() {
  for (uint32_t round = 1; round <= REVOKE_ROUNDS; ++round) {
    if (!await(g_round, round))
      return;
    const auto made = ARCH::syscall((uintptr_t)object_api::CREATE_METHOD_DESCRIPTOR,
                                    OBJECT_TARGET, METHOD_MAIN, 0);
    if (made.error != 0) {
      g_unexpected = g_unexpected + 1;
      return;
    }
    uint32_t ok = 0, after = 0;
    const uint64_t start = BOARD::time_us();
    while (after < CALLS_AFTER_REVOKE && BOARD::time_us() - start < ROUND_LIMIT_US) {
      const bool returned = load(g_revoked) == round;
      const uintptr_t error = api(object_api::CALL_METHOD_DESCRIPTOR, made.value);
      if (error == 0) {
        g_ok_calls = g_ok_calls + 1;
        if (returned)
          g_ok_after = g_ok_after + 1;
        if (++ok == CALLS_BEFORE_REVOKE)
          store(g_armed, round);
      } else if (error != (uintptr_t)object_error::STALE_DESCRIPTOR) {
        g_unexpected = g_unexpected + 1;
      } else if (returned) {
        g_stale_after = g_stale_after + 1;
      }
      after += returned ? 1u : 0u;
    }
    store(g_acked, round);
  }
}

// slot = 走っているコア (affinity で固定)。role 0 = 相互要求、1 = WFI で寝る、
// 2 = 取消しの間も呼び続ける。
uintptr_t peer(uintptr_t role, uintptr_t, uintptr_t, uintptr_t) {
  const uint32_t core = BOARD::core_num();
  if (role == 2) {
    call_across_revokes();
    g_caller_done = 1;
    return 0;
  }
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

// GRANT_REGION と REPLACE を交互に撃ち、返った後の呼出しが 0 回しか通らないことを確かめる。
void revoke_under_calls() {
  api(object_api::CREATE_OBJECT, OBJECT_TARGET, method_entry<ARCH, &target>(), OBJECT_PRIVILEGED);
  const bool started = spawn_on(1, 2);
  const bool timed = ARCH::cycle_counter_enable();
  uint32_t lo = ~0u, hi = 0, revoked = 0;
  for (uint32_t round = 1; started && round <= REVOKE_ROUNDS; ++round) {
    store(g_round, round);
    if (!await(g_armed, round))
      break;
    const bool replace = (round & 1u) == 0;
    const uint32_t audit0 = g_descriptor_audit_cycles;
    const uint32_t t0 = timed ? ARCH::cycle_counter_read() : 0;
    // 成否は「この後の呼出しが STALE になる」で見る (下の stale の数)。
    if (replace)
      api(object_api::CREATE_OBJECT, OBJECT_TARGET, method_entry<ARCH, &target>(),
          OBJECT_PRIVILEGED | OBJECT_REPLACE);
    else
      api(object_api::GRANT_REGION, OBJECT_TARGET, 0, 0);
    // 監査 (selftest の構成だけ) の時間は取消しの所要に含めない。
    const uint32_t cycles =
        timed ? ARCH::cycle_counter_read() - t0 - (g_descriptor_audit_cycles - audit0) : 0;
    store(g_revoked, round);
    lo = cycles < lo ? cycles : lo;
    hi = cycles > hi ? cycles : hi;
    if (!await(g_acked, round))
      break;
    ++revoked;
  }
  const bool finished = started && wait_for(g_caller_done);
  check("quiescence: revoke rounds completed under calls",
        finished && revoked == REVOKE_ROUNDS, revoked, REVOKE_ROUNDS);
  check("quiescence: descriptor calls ran before each revoke",
        g_ok_calls >= REVOKE_ROUNDS * CALLS_BEFORE_REVOKE, g_ok_calls,
        REVOKE_ROUNDS * CALLS_BEFORE_REVOKE);
  check("quiescence: no descriptor call succeeds after revoke returns", g_ok_after == 0,
        g_ok_after, 0);
  check("quiescence: calls after revoke return STALE",
        g_stale_after == REVOKE_ROUNDS * CALLS_AFTER_REVOKE, g_stale_after,
        REVOKE_ROUNDS * CALLS_AFTER_REVOKE);
  check("quiescence: no unexpected descriptor error", g_unexpected == 0, g_unexpected, 0);
  BOARD::diag_printf("[QUIESCE] revoke cycles min=%lu max=%lu (n=%lu)\n", (unsigned long)lo,
                     (unsigned long)hi, (unsigned long)revoked);
}

// ---- 走り続ける非特権 object の窓 -------------------------------------------
// ★番号は増やさない (上と同じく call_cost が riscv でだけ使うもの)。
constexpr uintptr_t OBJECT_WINDOW = object_id::cost_dinner;
// [0] = 止める合図、[1] = 回った回数。窓の中にある。
alignas(128) volatile uint32_t g_window_data[32];
// 貸与に使うだけで誰も触らない (object の窓と重ねない)。
alignas(128) volatile uint32_t g_window_lent[32];

uintptr_t window_spinner(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  while (g_window_data[0] == 0)
    g_window_data[1] = g_window_data[1] + 1;
  return 0;
}

uint32_t core1_rlar(uint32_t region) {
  return __atomic_load_n(&ARCH::s_programmed_region[1][region].rlar, __ATOMIC_RELAXED);
}

bool beats_advance() {
  const uint32_t seen = g_window_data[1];
  const uint64_t from = BOARD::time_us();
  while (g_window_data[1] == seen) {
    if (BOARD::time_us() - from > ROUND_LIMIT_US)
      return false;
  }
  return true;
}

// 別コアが非特権 object を走らせたまま登録し直す。set が返った時点で、そのコアの MPU に旧い窓が
// 残っていないこと (走り続ける object は自分では窓を書き直さない)。
void reregister_under_user() {
  using table = ARCH::bounds_table;
  const uintptr_t base = reinterpret_cast<uintptr_t>(&g_window_data[0]);
  object_bounds wide{};
  wide.data = {base, base + 64};
  wide.mmio = {0x400B0000u, 0x400B0020u}; // 触らない。取り消す対象
  wide.attributes = BOUNDS_DEVICE_ACCESS;
  g_window_data[0] = 0;
  g_window_data[1] = 0;
  const bool ready =
      table::set(OBJECT_WINDOW, wide) == bounds_error::OK &&
      api(object_api::CREATE_OBJECT, OBJECT_WINDOW, method_entry<ARCH, &window_spinner>(),
          OBJECT_UNPRIVILEGED) == 0 &&
      api(object_api::SET_OBJECT_AFFINITY, OBJECT_WINDOW, 1u << 1) == 0 &&
      api(object_api::SPAWN, OBJECT_WINDOW, METHOD_MAIN, 0) == 0;
  const bool running = ready && beats_advance();
  check("quiescence: unprivileged spinner runs on core1", running, running, 1);
  if (!running) {
    g_window_data[0] = 1;
    return;
  }
  const uint32_t old_data = core1_rlar(ARCH::REGION_DATA);
  check("quiescence: core1 holds the object's data and mmio windows",
        old_data == table::image_of(OBJECT_WINDOW).data.rlar && core1_rlar(ARCH::REGION_MMIO) != 0,
        old_data, table::image_of(OBJECT_WINDOW).data.rlar);

  // 貸与窓: 走っているコアは自分では region 5 を書き直さない。GRANT_REGION が返った時点で
  // 開く・移す・取り消すのそれぞれが core1 の MPU に届いていること。
  const uintptr_t lent = reinterpret_cast<uintptr_t>(&g_window_lent[0]);
  const auto grant_reaches = [&](uintptr_t from, uintptr_t to) {
    const bool granted = api(object_api::GRANT_REGION, OBJECT_WINDOW, from, to) == 0;
    const auto want = ARCH::grant_window_entry(from, to);
    const auto &held = ARCH::s_programmed_region[1][ARCH::GRANT_REGION_INDEX];
    const uint32_t rbar = __atomic_load_n(&held.rbar, __ATOMIC_RELAXED);
    const uint32_t rlar = __atomic_load_n(&held.rlar, __ATOMIC_RELAXED);
    return granted && rlar == want.rlar && (want.rlar == 0 || rbar == want.rbar);
  };
  const bool opened = grant_reaches(lent, lent + 32);
  check("quiescence: grant reaches the running core before it returns", opened, opened, 1);
  const bool moved = grant_reaches(lent + 64, lent + 96);
  check("quiescence: moved grant replaces the old window on the running core", moved, moved, 1);
  const bool closed = grant_reaches(0, 0);
  check("quiescence: revoked grant is gone from the running core", closed, closed, 1);

  object_bounds narrow{};
  narrow.data = {base, base + 128};
  const bool set = table::set(OBJECT_WINDOW, narrow) == bounds_error::OK;
  const uint32_t data = core1_rlar(ARCH::REGION_DATA);
  const uint32_t mmio = core1_rlar(ARCH::REGION_MMIO);
  check("quiescence: re-registration reaches a running core before it returns",
        set && data != old_data && data == table::image_of(OBJECT_WINDOW).data.rlar, data,
        table::image_of(OBJECT_WINDOW).data.rlar);
  check("quiescence: the revoked mmio window is gone from the running core", mmio == 0, mmio, 0);
  const bool alive = beats_advance();
  check("quiescence: the spinner keeps running on the new window", alive, alive, 1);

  g_window_data[0] = 1;
  for (const uint64_t from = BOARD::time_us(); BOARD::time_us() - from < 10'000;)
    api(object_api::YIELD);
  // 非特権の後の特権の再開は、stack 窓と貸与窓を閉じる。
  const uint32_t stack = core1_rlar(ARCH::REGION_STACK);
  const uint32_t grant = core1_rlar(ARCH::GRANT_REGION_INDEX);
  check("quiescence: privileged resume after the spinner closes stack and grant windows",
        stack == 0 && grant == 0, stack | grant, 0);
  const bool revoked = table::revoke(OBJECT_WINDOW) == bounds_error::OK;
  const uint32_t left = core1_rlar(ARCH::REGION_DATA);
  check("quiescence: revoke leaves no data window on core1", revoked && left == 0, left, 0);
}

} // namespace

void quiescence_probe() {
  BOARD::diag_printf("[SELFTEST] quiescence probe start\n");
  const uint32_t joined = BOARD::quiesce_joined();
  check("quiescence: both cores joined", joined == 0b11, joined, 0b11);
  if (joined != 0b11)
    return;

  // kernel 役は、兄弟の OBJECT_TARGET への記述子を作るため。
  api(object_api::CREATE_OBJECT, OBJECT_PEER, method_entry<ARCH, &peer>(),
      OBJECT_PRIVILEGED | KERNEL_OBJECT::INTERNAL_FLAG_KERNEL_ROLE);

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
  revoke_under_calls();
  reregister_under_user();
  BOARD::diag_printf("[SELFTEST] quiescence probe done\n");
}

} // namespace selftest
} // namespace shizuku
