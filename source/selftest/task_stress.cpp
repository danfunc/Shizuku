// ===========================================================================
//  task と横取りの実機試験 (RP2350) — //configs:task_selftest=true のときだけ
// ===========================================================================
//  呼び手 (優先度 0 の起点のスレッド) から高い優先度の task を作り、4 つを測る。
//    1. 乗り換え時間        : task_ready から走り出すまで / 待ちに入ってから下が続くまで [cycle]
//    2. 起床の遅れ          : sleep_us の締切から走り出すまで [us]。下の task が暇なときと、
//                             共有表の錠を取る API を回し続けるときの 2 通り (差が錠の区間の上限の目安)
//    3. 上限の誤差          : cap = 1 ms / 周期 10 ms で回り続ける task の 1 回の走行長 [us]
//    4. 横取り中の値の保全  : 下の task の FPU レジスタと IPC の戻り値が壊れないこと
//  ★task_create / task_set_limit / task_ready は svc の口を持たないので、特権の呼び手が直接呼ぶ。
#include "shizuku/kernel.hpp"
#include "shizuku/selftest.hpp"

#if defined(SHIZUKU_TASK_SELFTEST) && SHIZUKU_TASK_SELFTEST && defined(__ARM_ARCH_8M_MAIN__)
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

namespace shizuku {
namespace selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

constexpr uintptr_t OBJECT_HIGH = object_id::worker;
constexpr uintptr_t OBJECT_LEAF = object_id::hog;
constexpr uint32_t SWITCH_ROUNDS = 1000;
constexpr uint32_t SLEEP_ROUNDS = 500;
constexpr uint32_t SLEEP_US = 200;
constexpr uint32_t CAP_US = 1000;
constexpr uint32_t PERIOD_US = 10000;
constexpr uint32_t CAP_RUN_US = 1000000;
constexpr uint32_t INTEGRITY_ROUNDS = 100000;

struct range {
  uint32_t min = 0xffffffffu, max = 0, count = 0;
  uint64_t sum = 0;
  void add(uint32_t v) {
    if (v < min) min = v;
    if (v > max) max = v;
    ++count;
    sum += v;
  }
  uint32_t mean() const { return count ? (uint32_t)(sum / count) : 0; }
};

volatile uint32_t g_resumed_at = 0;
volatile uint32_t g_waiting_at = 0;
volatile bool g_done = false;
volatile bool g_stop = false;
volatile uint32_t g_wakes = 0;
volatile uint32_t g_low_ticks = 0; // 下の task の周回
uint32_t g_low_ran = 0;            // 眠っている間に下の task が進んだ回数
range g_late, g_slice;

auto api(object_api number, uintptr_t a1 = 0, uintptr_t a2 = 0, uintptr_t a3 = 0) {
  return ARCH::syscall((uintptr_t)number, a1, a2, a3);
}

uintptr_t leaf(uintptr_t x, uintptr_t, uintptr_t, uintptr_t) { return x * 3u + 1u; }

bool call_ok(uint32_t x) {
  const auto r = api(object_api::CALL_METHOD, OBJECT_LEAF, 0, x);
  return r.error == (uintptr_t)object_error::OK && r.value == (uintptr_t)x * 3u + 1u;
}

uintptr_t high_switch(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  for (uint32_t i = 0; i < SWITCH_ROUNDS; ++i) {
    g_resumed_at = ARCH::cycle_counter_read();
    g_waiting_at = ARCH::cycle_counter_read();
    api(object_api::YIELD); // 高い task の根の YIELD は「次の task_ready まで待つ」
  }
  g_done = true;
  return 0;
}

uintptr_t high_sleeper(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  for (uint32_t i = 0; i < SLEEP_ROUNDS; ++i) {
    const uint64_t target = BOARD::time_us() + SLEEP_US;
    const uint32_t ticks = g_low_ticks;
    api(object_api::SLEEP_US, SLEEP_US);
    if (g_low_ticks != ticks) ++g_low_ran; // 空回りして待つ版では下の task は進まない
    const uint64_t now = BOARD::time_us();
    g_late.add(now > target ? (uint32_t)(now - target) : 0u);
  }
  g_done = true;
  return 0;
}

uintptr_t high_spinner(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  uint64_t start = BOARD::time_us(), last = start;
  bool first = true;
  while (!g_stop) {
    const uint64_t now = BOARD::time_us();
    if (now - last > 100u) { // 降ろされていた
      if (!first) g_slice.add((uint32_t)(last - start));
      first = false;
      start = now;
    }
    last = now;
  }
  g_done = true;
  return 0;
}

// s16-s31 を埋める (下の task の値が残っていれば壊れる側)。
void clobber_fpu(uint32_t value) {
  __asm__ volatile(
      "vmov s16, %0\n vmov s17, %0\n vmov s18, %0\n vmov s19, %0\n"
      "vmov s20, %0\n vmov s21, %0\n vmov s22, %0\n vmov s23, %0\n"
      "vmov s0, %0\n vmov s1, %0\n vmov s2, %0\n vmov s3, %0\n"
      :: "r"(value)
      : "s0", "s1", "s2", "s3", "s16", "s17", "s18", "s19", "s20", "s21", "s22", "s23");
}

uintptr_t high_integrity(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  uint32_t i = 0;
  while (!g_stop) {
    api(object_api::SLEEP_US, 20 + (i % 31)); // 位相をずらす
    clobber_fpu(0xdead0000u + i);
    ++i;
    g_wakes = i;
  }
  g_done = true;
  return 0;
}

// 呼び出しを挟まずに FPU のレジスタを持ったまま回り、読み直す。戻り = 違っていた本数。
[[gnu::noinline]] uint32_t fpu_hold(uint32_t seed) {
  uint32_t a, b, c, d, e, f, spin = 200;
  __asm__ volatile(
      "vmov s16, %[s]\n vmov s23, %[s]\n vmov s31, %[s]\n"
      "vmov s0, %[s]\n vmov s7, %[s]\n vmov s15, %[s]\n"
      "1: subs %[n], %[n], #1\n bne 1b\n"
      "vmov %[a], s16\n vmov %[b], s23\n vmov %[c], s31\n"
      "vmov %[d], s0\n vmov %[e], s7\n vmov %[f], s15\n"
      : [a] "=&r"(a), [b] "=&r"(b), [c] "=&r"(c), [d] "=&r"(d), [e] "=&r"(e), [f] "=&r"(f),
        [n] "+&r"(spin)
      : [s] "r"(seed)
      : "cc", "s0", "s7", "s15", "s16", "s23", "s31");
  return (a != seed) + (b != seed) + (c != seed) + (d != seed) + (e != seed) + (f != seed);
}

// priority の task を method を根にして作る。
bool start(uint32_t priority, uintptr_t entry, uint32_t cap_cycles = 0) {
  g_done = false;
  g_stop = false;
  if (api(object_api::CREATE_OBJECT, OBJECT_HIGH, entry, OBJECT_REPLACE).error !=
      (uintptr_t)object_error::OK)
    return false;
  const auto spawned = api(object_api::SPAWN, OBJECT_HIGH, 0, 0);
  if (spawned.error != (uintptr_t)object_error::OK ||
      kernel_instance.task_create(priority, spawned.value) != kernel_error::OK)
    return false;
  return cap_cycles == 0 ||
         kernel_instance.task_set_limit(priority, cap_cycles, PERIOD_US) == kernel_error::OK;
}

void check(const char *name, bool ok) {
  if (ok) {
    ++passed;
  } else {
    ++failed;
    record_fail(name, 0, 1);
  }
  BOARD::diag_printf("[TASK] %s %s\n", ok ? "PASS" : "FAIL", name);
}

void wait_done() {
  while (!g_done) {
  }
}

void report(const char *name, const range &r, const char *unit) {
  BOARD::diag_printf("[TASK] %s min=%lu mean=%lu max=%lu %s n=%lu\n", name, (unsigned long)r.min,
                     (unsigned long)r.mean(), (unsigned long)r.max, unit, (unsigned long)r.count);
}

} // namespace

void task_selftest() {
  BOARD::diag_printf("[TASK] start\n");
  (void)ARCH::cycle_counter_enable();
  api(object_api::CREATE_OBJECT, OBJECT_LEAF, method_entry<ARCH, &leaf>(), OBJECT_REPLACE);

  // 1. 乗り換え時間
  if (!start(3, method_entry<ARCH, &high_switch>())) {
    check("create switch task", false);
    return;
  }
  range in, out;
  for (uint32_t i = 0; i < SWITCH_ROUNDS; ++i) {
    const uint32_t before = ARCH::cycle_counter_read();
    (void)kernel_instance.task_ready(3); // ここで横取りされ、高い task が待つと続く
    const uint32_t after = ARCH::cycle_counter_read();
    in.add(g_resumed_at - before);
    out.add(after - g_waiting_at);
  }
  (void)kernel_instance.task_ready(3); // 最後の待ちを解いて終わらせる
  wait_done();
  report("switch-in", in, "cycles");
  report("switch-out", out, "cycles");

  // 2. 起床の遅れ (暇 / 錠を取る API を回す)
  for (uint32_t load = 0; load < 2; ++load) {
    g_late = range{};
    g_low_ran = 0;
    if (!start(5, method_entry<ARCH, &high_sleeper>())) {
      check("create sleeper task", false);
      return;
    }
    (void)kernel_instance.task_ready(5);
    while (!g_done) {
      g_low_ticks = g_low_ticks + 1;
      if (load != 0)
        api(object_api::CREATE_OBJECT, OBJECT_LEAF, method_entry<ARCH, &leaf>(), OBJECT_REPLACE);
    }
    report(load ? "wake-late(lock load)" : "wake-late(idle)", g_late, "us");
    check("sleeper woke every time", g_late.count == SLEEP_ROUNDS);
    check("lower task ran while the sleeper slept", g_low_ran * 2u > SLEEP_ROUNDS);
  }

  // 3. 上限の誤差
  g_slice = range{};
  if (!start(2, method_entry<ARCH, &high_spinner>(), CAP_US * BOARD::cycles_per_us())) {
    check("create capped task", false);
    return;
  }
  (void)kernel_instance.task_ready(2);
  const uint64_t until = BOARD::time_us() + CAP_RUN_US;
  uint32_t low_rounds = 0;
  while (BOARD::time_us() < until)
    ++low_rounds;
  g_stop = true;
  wait_done();
  report("capped-slice", g_slice, "us (cap 1000)");
  check("capped task let the lower task run", low_rounds != 0);
  check("capped task was refilled", g_slice.count >= CAP_RUN_US / PERIOD_US - 3u);
  check("capped slice within 10%", g_slice.min >= CAP_US * 9u / 10u && g_slice.max <= CAP_US * 11u / 10u);

  // 4. 横取りを高頻度で起こしながら IPC と FPU の値を確かめる
  g_wakes = 0;
  if (!start(4, method_entry<ARCH, &high_integrity>())) {
    check("create integrity task", false);
    return;
  }
  (void)kernel_instance.task_ready(4);
  uint32_t fpu_errors = 0, ipc_errors = 0;
  volatile float accumulator = 0.0f;
  for (uint32_t i = 0; i < INTEGRITY_ROUNDS; ++i) {
    fpu_errors += fpu_hold(0x3f800000u ^ i);
    if (!call_ok(i)) ++ipc_errors;
    accumulator = accumulator + 1.0f;
  }
  g_stop = true;
  wait_done();
  BOARD::diag_printf("[TASK] integrity preemptions=%lu fpu_errors=%lu ipc_errors=%lu\n",
                     (unsigned long)g_wakes, (unsigned long)fpu_errors, (unsigned long)ipc_errors);
  check("preempted often", g_wakes > 100u);
  check("fpu preserved", fpu_errors == 0 && accumulator == (float)INTEGRITY_ROUNDS);
  check("ipc preserved", ipc_errors == 0);
  BOARD::diag_printf("[TASK] done\n");
}

} // namespace selftest
} // namespace shizuku
#endif
