// ===========================================================================
//  task と横取りの実機試験 (RP2350) — //configs:task_selftest=true のときだけ
// ===========================================================================
//  呼び手 (優先度 0 の起点のスレッド) から高い優先度の task を作り、4 つを測る。
//    1. 乗り換え時間        : task_ready から走り出すまで / 待ちに入ってから下が続くまで [cycle]
//    2. 起床の遅れ          : sleep_us の締切から走り出すまで [us]。下の task が暇なときと、
//                             共有表の錠を取る API を回し続けるときの 2 通り (差が錠の区間の上限の目安)
//    3. 上限の誤差          : cap = 1 ms / 周期 10 ms で回り続ける task の 1 回の走行長 [us]
//    4. 横取り中の値の保全  : 下の task の FPU レジスタと IPC の戻り値が壊れないこと。
//                             非特権の呼び先の途中で横取られても FPU と自分の stack が壊れないこと
//    5. 割り込みと受付      : 下の task が IPC を回す中での割り込み → メソッドの時間、取りこぼし、
//                             届いた順、fault した源だけが塞がること
//    6. 代理実行            : donate で低い task の「錠」が解けること
//    7. 2 コア目の task
//  ★task_create / task_set_limit / task_ready は特権の呼び手が直接呼ぶ (測定に svc を足さない)。
#include "shizuku/kernel.hpp"
#include "shizuku/selftest.hpp"

#if defined(SHIZUKU_TASK_SELFTEST) && SHIZUKU_TASK_SELFTEST && defined(__ARM_ARCH_8M_MAIN__)
#include "shizuku/method_entry.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/task_callees.hpp"

namespace shizuku {
namespace selftest {

// kernel の friend の口。core の優先度 0 の task 時計 = 優先度 0 のスレッドが期限つきで走ったクロックの累計。
// 高い task が走った分は入らないので、眠りの前後で進んでいれば、その間に眠る task 以外が走っている。
struct task_test_access {
  static uint32_t task0_used(uint32_t core) {
    return __atomic_load_n(&kernel_instance.m_tasks[core][0].used, __ATOMIC_RELAXED);
  }
};

namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

constexpr uintptr_t OBJECT_HIGH = object_id::worker;
constexpr uintptr_t OBJECT_LEAF = object_id::hog;
// 番号の表は上限まで使っているので、ここより前に終わった試験の番号を作り直して使う。
constexpr uintptr_t kIrq = object_id::win_a, kCore1 = object_id::win_b;
constexpr uintptr_t kFaulter = object_id::trespasser, kUnpriv = object_id::unpriv_probe;
constexpr uintptr_t kHog = object_id::priv_probe, kCore1Root = object_id::counter;
constexpr uintptr_t kHolder = object_id::cost_leaf, kWaiter = object_id::cost_nest;
constexpr uint32_t SWITCH_ROUNDS = 1000;
constexpr uint32_t SLEEP_ROUNDS = 500;
constexpr uint32_t SLEEP_US = 200;
constexpr uint32_t CAP_US = 1000;
constexpr uint32_t PERIOD_US = 10000;
constexpr uint32_t CAP_RUN_US = 1000000;
constexpr uint32_t CORE1_SLEEPS = 100;
constexpr uint32_t CORE1_CAP_RUN_US = 200000;
constexpr uint32_t INTEGRITY_ROUNDS = 100000;
constexpr uint32_t IRQ_ROUNDS = 1000;
constexpr uint32_t IRQ_PRIORITY = 6;
constexpr uint64_t TIMEOUT_US = 1000000;

// RP2350 の番号 (SDK の timer 割り込みを使っていない組と、予備の IRQ)。
constexpr uint32_t ALARM_INDEX = 2;               // TIMER0 ALARM2 (SDK の既定の alarm pool は 3)
constexpr uint32_t IRQ_ALARM = 0 + ALARM_INDEX;   // TIMER0_IRQ_2
constexpr uint32_t IRQ_A = 46, IRQ_B = 47, IRQ_C = 48, IRQ_D = 49; // SPARE_IRQ_0..3
constexpr uintptr_t TIMER0 = 0x400b0000u;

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
uint32_t g_spawned = 0; // start() が作った task の根のスレッド

volatile uint32_t &reg(uintptr_t address) { return *reinterpret_cast<volatile uint32_t *>(address); }
volatile uint32_t &alarm_reg() { return reg(TIMER0 + 0x10u + 4u * ALARM_INDEX); }
volatile uint32_t &timer_low() { return reg(TIMER0 + 0x28u); }
void irq_pend(uint32_t irq) {
  reg(0xE000E200u + 4u * (irq / 32u)) = 1u << (irq % 32u); // NVIC ISPR
  __asm__ volatile("dsb\n isb" ::: "memory");
}
bool irq_is_enabled(uint32_t irq) { return (reg(0xE000E100u + 4u * (irq / 32u)) >> (irq % 32u)) & 1u; }

uint32_t g_source_alarm = 0, g_source_a = 0, g_source_b = 0, g_source_c = 0, g_source_d = 0;
volatile uint32_t g_alarms = 0, g_target = 0, g_raised_at = 0, g_order_count = 0;
volatile uint32_t g_order[4];
range g_irq_late, g_irq_cycles;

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

// 非特権の呼び先の data 窓と貸与窓 (横取りする側の呼び先は別の窓を持つ)。
alignas(32) volatile uint32_t g_hold_data[task_callees::WINDOW_WORDS];
alignas(32) volatile uint32_t g_hold_lent[task_callees::WINDOW_WORDS];
alignas(32) volatile uint32_t g_other_data[task_callees::WINDOW_WORDS];
alignas(32) volatile uint32_t g_other_lent[task_callees::WINDOW_WORDS];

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

// 非特権の呼び先。触るのはレジスタ、自分の stack、data 窓、貸与窓 (読むだけ)。戻り = 壊れていた数。
uintptr_t unpriv_hold(uintptr_t seed, uintptr_t, uintptr_t, uintptr_t) {
  return task_callees::hold((uint32_t)seed, g_hold_data, g_hold_lent, fpu_hold);
}

// 横取りした側が呼ぶ非特権の呼び先 (別の data 窓と貸与窓を張らせる)。
uintptr_t unpriv_other(uintptr_t x, uintptr_t, uintptr_t, uintptr_t) {
  return task_callees::other((uint32_t)x, g_other_data, g_other_lent);
}

// kObject を非特権にして data 窓と貸与窓を持たせる。
bool windowed_object(uintptr_t object, uintptr_t entry, volatile uint32_t *data,
                     volatile uint32_t *lent) {
  const uintptr_t lent_base = reinterpret_cast<uintptr_t>(lent);
  return register_data_bounds<ARCH>((uint32_t)object, reinterpret_cast<uintptr_t>(data),
                                    reinterpret_cast<uintptr_t>(data + 16)) &&
         api(object_api::CREATE_OBJECT, object, entry, OBJECT_REPLACE | OBJECT_UNPRIVILEGED).error ==
             (uintptr_t)object_error::OK &&
         api(object_api::GRANT_REGION, object, lent_base, lent_base + 64u).error ==
             (uintptr_t)object_error::OK;
}

// 横取りした側の呼出しの記録。
volatile bool g_other_ready = false;   // 呼び先の準備が通った
volatile uint32_t g_other_entered = 0; // 呼び先が data 窓へ書いた (= 中へ入った) 回数
volatile uint32_t g_other_errors = 0;  // 呼出しの失敗
uint32_t g_other_first_i = 0, g_other_first_error = 0, g_other_first_value = 0;

uintptr_t high_integrity(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  // CALL_METHOD は親子の間だけなので、横取りする側の呼び先はこの object が作る。
  g_other_ready =
      windowed_object(kHog, method_entry<ARCH, &unpriv_other>(), g_other_data, g_other_lent);
  uint32_t i = 0;
  while (!g_stop) {
    api(object_api::SLEEP_US, 20 + (i % 31)); // 位相をずらす
    clobber_fpu(0xdead0000u + i);
    const uint32_t k = i % task_callees::WINDOW_WORDS;
    g_other_lent[k] = i;
    g_other_data[k] = ~i;
    const auto other = api(object_api::CALL_METHOD, kHog, 0, i);
    const bool entered = g_other_data[k] == i;
    if (entered)
      g_other_entered = g_other_entered + 1u;
    if (other.error != (uintptr_t)object_error::OK || other.value != 0 || !entered) {
      if (g_other_errors == 0) {
        g_other_first_i = i;
        g_other_first_error = (uint32_t)other.error;
        g_other_first_value = (uint32_t)other.value;
      }
      g_other_errors = g_other_errors + 1u;
    }
    ++i;
    g_wakes = i;
  }
  g_done = true;
  return 0;
}

// priority の task を method を根にして作る。
bool start(uint32_t priority, uintptr_t entry, uint32_t cap_cycles = 0,
           uintptr_t object = OBJECT_HIGH) {
  g_done = false;
  g_stop = false;
  if (api(object_api::CREATE_OBJECT, object, entry, OBJECT_REPLACE).error !=
      (uintptr_t)object_error::OK)
    return false;
  const auto spawned = api(object_api::SPAWN, object, 0, 0);
  g_spawned = (uint32_t)spawned.value;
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

// ---- 割り込みと受付 ---------------------------------------------------------
uintptr_t irq_method(uintptr_t source, uintptr_t, uintptr_t, uintptr_t) {
  const uint32_t cycles = ARCH::cycle_counter_read();
  const uint32_t now = timer_low();
  if (source == g_source_alarm) {
    g_irq_late.add(now - g_target);
    reg(TIMER0 + 0x3cu) = 1u << ALARM_INDEX; // INTR を消す (レベルの要因)
    g_alarms = g_alarms + 1;
    if (g_alarms < IRQ_ROUNDS) {
      g_target = timer_low() + 20u + (g_alarms % 17u); // 呼び手との位相をずらす
      alarm_reg() = g_target;
    }
  } else if (source == g_source_a) {
    g_irq_cycles.add(cycles - g_raised_at);
    if (g_order_count == 0) {
      irq_pend(IRQ_C); // 番号の大きい方を先に届かせる
      irq_pend(IRQ_B);
    }
    if (g_order_count < 4) g_order[g_order_count] = (uint32_t)source;
    g_order_count = g_order_count + 1;
  } else {
    if (g_order_count < 4) g_order[g_order_count] = (uint32_t)source;
    g_order_count = g_order_count + 1;
  }
  return 0;
}

uintptr_t irq_faulter(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  *reinterpret_cast<volatile uint32_t *>(0xE000E200u) = 0; // 非特権の PPB 書込みは fault
  return 0;
}

bool add_source(uint32_t irq, uintptr_t object, bool edge, uint32_t &source) {
  irq_request request{irq, (uint32_t)object, 0, IRQ_PRIORITY, 0, 0, edge ? 1u : 0u};
  const auto r = api(object_api::REGISTER_IRQ, (uintptr_t)&request);
  source = (uint32_t)r.value;
  return r.error == (uintptr_t)object_error::OK;
}

template <class Done> bool wait_until(Done done) {
  const uint64_t until = BOARD::time_us() + TIMEOUT_US;
  while (!done())
    if (BOARD::time_us() > until) return false;
  return true;
}

void irq_selftest() {
  api(object_api::CREATE_OBJECT, kIrq, method_entry<ARCH, &irq_method>(),
      OBJECT_REPLACE);
  api(object_api::CREATE_OBJECT, kFaulter, method_entry<ARCH, &irq_faulter>(),
      OBJECT_REPLACE | OBJECT_UNPRIVILEGED);
  reg(TIMER0 + 0x3cu) = 1u << ALARM_INDEX;
  if (!add_source(IRQ_ALARM, kIrq, false, g_source_alarm) ||
      !add_source(IRQ_A, kIrq, true, g_source_a) ||
      !add_source(IRQ_B, kIrq, true, g_source_b) ||
      !add_source(IRQ_C, kIrq, true, g_source_c) ||
      !add_source(IRQ_D, kFaulter, true, g_source_d)) {
    check("register irq sources", false);
    return;
  }

  // 届いた順と、割り込みから走り出すまで (下は暇)。
  g_order_count = 0;
  g_raised_at = ARCH::cycle_counter_read();
  irq_pend(IRQ_A);
  check("irq methods ran", wait_until([] { return g_order_count >= 3; }));
  check("sources ran in arrival order", g_order[0] == g_source_a && g_order[1] == g_source_c &&
                                            g_order[2] == g_source_b);
  for (uint32_t i = 0; i < 100; ++i) {
    const uint32_t before = g_order_count;
    g_raised_at = ARCH::cycle_counter_read();
    irq_pend(IRQ_A);
    if (!wait_until([before] { return g_order_count != before; })) break;
  }
  report("irq-to-method(idle)", g_irq_cycles, "cycles");

  // 下の task が IPC を回し続ける中で、timer の割り込みを続けて受ける。
  uint32_t ipc_errors = 0, i = 0;
  g_alarms = 0;
  g_target = timer_low() + 100u;
  alarm_reg() = g_target;
  reg(TIMER0 + 0x2000u + 0x40u) = 1u << ALARM_INDEX; // INTE (atomic set の別名)
  const bool all = wait_until([&] {
    if (!call_ok(i++)) ++ipc_errors;
    return g_alarms >= IRQ_ROUNDS;
  });
  reg(TIMER0 + 0x3000u + 0x40u) = 1u << ALARM_INDEX; // INTE (atomic clear の別名)
  report("irq-to-method(ipc load)", g_irq_late, "us");
  check("no alarm irq was lost", all && g_irq_late.count == IRQ_ROUNDS);
  check("ipc preserved under irq", ipc_errors == 0);

  // fault した源だけが塞がる。
  irq_pend(IRQ_D);
  const uint32_t before = g_order_count;
  irq_pend(IRQ_B);
  check("receiver restarted after a fault", wait_until([before] { return g_order_count != before; }));
  check("only the faulted source stays masked",
        !irq_is_enabled(IRQ_D) && irq_is_enabled(IRQ_B) && irq_is_enabled(IRQ_A));

  for (uint32_t source : {g_source_alarm, g_source_a, g_source_b, g_source_c, g_source_d})
    (void)api(object_api::UNREGISTER_IRQ, source);
}

// ---- 代理実行 ---------------------------------------------------------------
volatile bool g_locked = false, g_holder_done = false;
volatile uint32_t g_holder_thread = 0, g_waited_us = 0;

uintptr_t lock_holder(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  g_locked = true;
  (void)kernel_instance.task_ready(5); // 錠を持ったまま高い task に取られる
  const uint64_t until = BOARD::time_us() + 2000u;
  while (BOARD::time_us() < until) {
  }
  g_locked = false;
  api(object_api::YIELD); // 代理実行を返す
  g_holder_done = true;
  return 0;
}

uintptr_t lock_hog(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  while (!g_stop) {
  }
  return 0;
}

uintptr_t lock_waiter(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  (void)kernel_instance.task_ready(3); // 持ち主より高い task を回し続ける
  const uint64_t start_us = BOARD::time_us();
  while (g_locked && BOARD::time_us() - start_us < 100000u)
    api(object_api::DONATE, g_holder_thread);
  g_waited_us = g_locked ? 0xffffffffu : (uint32_t)(BOARD::time_us() - start_us);
  g_stop = true;
  g_done = true;
  return 0;
}

void donate_selftest() {
  g_locked = false;
  g_holder_done = false;
  g_waited_us = 0xffffffffu;
  if (!start(3, method_entry<ARCH, &lock_hog>(), 0, kHog) ||
      !start(5, method_entry<ARCH, &lock_waiter>(), 0, kWaiter) ||
      !start(1, method_entry<ARCH, &lock_holder>(), 0, kHolder)) {
    check("create donation tasks", false);
    return;
  }
  g_holder_thread = g_spawned;
  (void)kernel_instance.task_ready(1);
  check("donation released the lock", wait_until([] { return g_done && g_holder_done; }) &&
                                          g_waited_us < 10000u);
  BOARD::diag_printf("[TASK] donate waited=%lu us (held 2000)\n", (unsigned long)g_waited_us);
}

// ---- 2 コア目の task ---------------------------------------------------------
volatile uint32_t g_core1_ran = 0;
volatile bool g_core1_done = false;

volatile uint32_t g_core1_low = 0; // core1_main の周回
// yielded = 眠っている間に優先度 0 が走った眠りの数。first_stuck = 走らなかった最初の回。
uint32_t g_core1_yielded = 0, g_core1_sleeps = 0, g_core1_first_stuck = 0xffffffffu;
range g_core1_late;

uintptr_t core1_root(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  const uint32_t core = BOARD::core_num();
  g_core1_ran = core + 1u;
  for (uint32_t i = 0; i < CORE1_SLEEPS; ++i) {
    const uint64_t target = BOARD::time_us() + SLEEP_US;
    const uint32_t ticks = g_core1_low;
    const uint32_t used = task_test_access::task0_used(core);
    api(object_api::SLEEP_US, SLEEP_US);
    const uint64_t now = BOARD::time_us();
    g_core1_late.add(now > target ? (uint32_t)(now - target) : 0u);
    // 優先度 0 のスレッドは順番に走るので、core1_main が進むとは限らない。task 時計は誰が走っても進む。
    // 期限なしで走る間は時計が止まるので、core1_main の周回も証拠にする。
    if (task_test_access::task0_used(core) != used || g_core1_low != ticks)
      ++g_core1_yielded;
    else if (g_core1_first_stuck == 0xffffffffu)
      g_core1_first_stuck = i;
    ++g_core1_sleeps;
  }
  return 0;
}

// core1 の優先度 0。眠る task と、上限つきで回り続ける task を順に作り、下で回る。
uintptr_t core1_main(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  auto spawned = api(object_api::SPAWN, kCore1Root, 0, 0);
  if (spawned.error == (uintptr_t)object_error::OK &&
      kernel_instance.task_create(2, spawned.value) == kernel_error::OK) {
    (void)kernel_instance.task_ready(2);
    for (const uint64_t until = BOARD::time_us() + TIMEOUT_US / 4u;
         g_core1_sleeps < CORE1_SLEEPS && BOARD::time_us() < until;)
      g_core1_low = g_core1_low + 1u;
  }
  spawned = api(object_api::SPAWN, kHolder, 0, 0);
  if (spawned.error == (uintptr_t)object_error::OK &&
      kernel_instance.task_create(3, spawned.value) == kernel_error::OK &&
      kernel_instance.task_set_limit(3, CAP_US * BOARD::cycles_per_us(), PERIOD_US) ==
          kernel_error::OK) {
    (void)kernel_instance.task_ready(3);
    for (const uint64_t until = BOARD::time_us() + CORE1_CAP_RUN_US; BOARD::time_us() < until;) {
    }
    g_stop = true;
    wait_done();
  }
  g_core1_done = true;
  return 0;
}

void core1_selftest() {
  g_done = false;
  g_stop = false;
  g_slice = range{};
  api(object_api::CREATE_OBJECT, kCore1Root, method_entry<ARCH, &core1_root>(),
      OBJECT_REPLACE);
  api(object_api::CREATE_OBJECT, kHolder, method_entry<ARCH, &high_spinner>(),
      OBJECT_REPLACE);
  api(object_api::CREATE_OBJECT, kCore1, method_entry<ARCH, &core1_main>(),
      OBJECT_REPLACE);
  api(object_api::SET_OBJECT_AFFINITY, kCore1Root, 2u);
  api(object_api::SET_OBJECT_AFFINITY, kHolder, 2u);
  api(object_api::SET_OBJECT_AFFINITY, kCore1, 2u);
  const auto spawned = api(object_api::SPAWN, kCore1, 0, 0);
  check("task on core 1", spawned.error == (uintptr_t)object_error::OK &&
                              wait_until([] { return g_core1_done; }) && g_core1_ran == 2u);
  report("core1-wake-late", g_core1_late, "us");
  report("core1-capped-slice", g_slice, "us (cap 1000)");
  BOARD::diag_printf("[TASK] core1 sleeps=%lu yielded=%lu first_stuck=%ld main_rounds=%lu\n",
                     (unsigned long)g_core1_sleeps, (unsigned long)g_core1_yielded,
                     (long)(int32_t)g_core1_first_stuck, (unsigned long)g_core1_low);
  check("core1 sleep lets the lower task run",
        g_core1_sleeps == CORE1_SLEEPS && g_core1_yielded == CORE1_SLEEPS);
  check("core1 main made progress", g_core1_low != 0);
  check("core1 alarm wakes in time", g_core1_late.max < 1000u);
  check("core1 capped task was refilled",
        g_done && g_slice.count >= CORE1_CAP_RUN_US / PERIOD_US - 3u);
  check("core1 capped slice within 10%",
        g_slice.min >= CAP_US * 9u / 10u && g_slice.max <= CAP_US * 11u / 10u);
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
  check("unprivileged callees with data and lent windows",
        windowed_object(kUnpriv, method_entry<ARCH, &unpriv_hold>(), g_hold_data, g_hold_lent));
  uint32_t unpriv_errors = 0, unpriv_preempted = 0;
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
    const uint32_t seed = 0x3f000000u ^ i;
    task_callees::fill_lent(seed, g_hold_lent);
    const uint32_t wakes = g_wakes;
    const auto held = api(object_api::CALL_METHOD, kUnpriv, 0, seed);
    if (g_wakes != wakes) ++unpriv_preempted;
    if (held.error != (uintptr_t)object_error::OK || held.value != 0) ++unpriv_errors;
    for (uint32_t k = 0; k < task_callees::WINDOW_WORDS; ++k)
      if (g_hold_data[k] != task_callees::data_word(seed, k) ||
          g_hold_lent[k] != task_callees::lent_word(seed, k))
        ++unpriv_errors;
    accumulator = accumulator + 1.0f;
  }
  g_stop = true;
  wait_done();
  BOARD::diag_printf("[TASK] integrity preemptions=%lu fpu_errors=%lu ipc_errors=%lu\n",
                     (unsigned long)g_wakes, (unsigned long)fpu_errors, (unsigned long)ipc_errors);
  check("preempted often", g_wakes > 100u);
  check("fpu preserved", fpu_errors == 0 && accumulator == (float)INTEGRITY_ROUNDS);
  check("ipc preserved", ipc_errors == 0);
  BOARD::diag_printf("[TASK] unprivileged preempted_calls=%lu errors=%lu\n",
                     (unsigned long)unpriv_preempted, (unsigned long)unpriv_errors);
  check("unprivileged callee preserved under preemption", unpriv_errors == 0);
  check("unprivileged callee was preempted", unpriv_preempted > 100u);
  BOARD::diag_printf(
      "[TASK] preempting calls=%lu entered=%lu errors=%lu first i=%lu error=%lu value=%lu\n",
      (unsigned long)g_wakes, (unsigned long)g_other_entered, (unsigned long)g_other_errors,
      (unsigned long)g_other_first_i, (unsigned long)g_other_first_error,
      (unsigned long)g_other_first_value);
  check("preempting task set up its own callee", g_other_ready);
  check("the preempting task used its own windows", g_other_entered != 0 && g_other_errors == 0);
  api(object_api::GRANT_REGION, kUnpriv, 0, 0);
  api(object_api::GRANT_REGION, kHog, 0, 0);

  irq_selftest();
  donate_selftest();
  core1_selftest();
  BOARD::diag_printf("[TASK] done\n");
}

} // namespace selftest
} // namespace shizuku
#endif
