// ===========================================================================
//  RP2350 (ARMv8-M): 非特権 (U-mode) 同士の IPC コスト実測
// ===========================================================================
//  呼び手 P (親) も呼び先 C (子) も非特権 (CONTROL.nPRIV=1)。
//  P と C はそれぞれ専用の data 窓を持ち、MPU 張替えが入る別保護ドメインの組。
//  P は 2048 回の呼出しループを時間を読まずに回し、特権側で DWT CYCCNT を
//  用いて全体の経過サイクルを測定。svc なしの空ループ (baseline) を引いて
//  1 回あたりの net mean サイクル数を算出し [COST] 形式で出力する。

#include <cstdint>
#include <cstddef>
#include <cstdio>
#include "shizuku/kernel.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"
#include "shizuku/u_cost_invariants.hpp"
#include "shizuku/u_cost_sram_window.hpp"
#include "shizuku/xip_cost.hpp"
#include "shizuku/armv8m_abi.hpp"
#include "shizuku/ipc_breakdown_probe.hpp"
#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_MTIME)
#include "hardware/sync.h"
// RP2350-E2: MTIME_CTRL writes also release hardware spinlock 9. The SDK
// must use atomic software locks before this diagnostic may configure MTIME.
static_assert(PICO_USE_SW_SPIN_LOCKS, "MTIME benchmark requires E2 software locks");
[[gnu::always_inline]] static inline uint32_t ipc_mtime() {
  asm volatile("" ::: "memory");
  const uint32_t t = *reinterpret_cast<volatile const uint32_t *>(0xd00001b0u);
  asm volatile("" ::: "memory");
  return t;
}
#endif

#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_BREAKDOWN)
extern "C" void shizuku_ipc_arm(uint32_t parent, uint32_t child, uint32_t api);
extern "C" void shizuku_ipc_disarm();
extern "C" bool shizuku_ipc_report(const char *route_name);
extern "C" void shizuku_ipc_route_begin(uint32_t parent, uint32_t child);
extern "C" void shizuku_ipc_route_report(const char *tag, const char *window);
#endif

// --//configs:layout_pad_bytes=N の詰め物。flash のコードと .bss を N バイト動かして、
// 計測値が配置に依らないことを確かめる (0 なら何も足さない)。pad は pool より前に並べる。
__attribute__((used, no_reorder, section(".text.u_cost_layout_pad")))
const uint8_t u_cost_layout_pad_flash[shizuku::layout_pad_bytes] = {};
__attribute__((used, no_reorder, section(".bss.u_cost_data")))
volatile uint8_t u_cost_layout_pad_bss[shizuku::layout_pad_bytes];

// P/C の可変データと probe 用領域はコード実行窓から分けた専用 SRAM section に置く。
// 各 object が使う data は従来どおり個別の MPU 窓でだけ開示する。
alignas(32) __attribute__((used, no_reorder, section(".bss.u_cost_data")))
uint8_t u_cost_p_data_pool[
#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_MTIME)
    256 + 2048 * sizeof(uint32_t)
#else
    256
#endif
];
alignas(32) __attribute__((used, no_reorder, section(".bss.u_cost_data")))
uint8_t u_cost_p_stack[1024];

// 子 C 用データ領域・スタック (32B 整列)
alignas(32) __attribute__((used, no_reorder, section(".bss.u_cost_data")))
uint8_t u_cost_c_data_pool[256];
alignas(32) __attribute__((used, no_reorder, section(".bss.u_cost_data")))
uint8_t u_cost_c_stack[1024];

// U 側のコード (P / C 本体と converter・svc stub・計測ループ) は 1 本の SRAM section
// `.time_critical.u_cost` に置く。flash の XIP キャッシュでカーネルと衝突して振れるのを避けるため。
// begin / end は同じ section の中のマーカーで、window は 32B 境界の [begin, end)。
// no_reorder が section 内の並び (begin → C → P → end) を固定する。
// 非特権に実行を開ける SRAM はこの範囲だけ (rp2350_u_cost() が region 1 に RO+X で張る)。
extern "C" {
uintptr_t u_cost_parent_worker(uintptr_t cmd, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
uintptr_t u_cost_parent_worker_fp(uintptr_t cmd, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
uintptr_t u_cost_child_worker(uintptr_t arg0, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3);
void u_cost_code_begin();
void u_cost_code_end_pad();
extern const char u_cost_code_end[];
// 窓の中のオブジェクト専用 stub 用プール (u_cost_stub_pool_holder が確保する)。
extern unsigned char u_cost_stub_pool_begin[];
extern unsigned char u_cost_stub_pool_end[];
void u_cost_probe_code_access();
void u_cost_probe_data_access();
void u_cost_denied_code();
extern const char u_cost_probe_data_fault_pc[];
}

#if defined(__ARM_ARCH_8M_MAIN__)
#define SHIZUKU_U_COST_CODE \
  __attribute__((section(".time_critical.u_cost"), used, noinline, no_reorder))

#if defined(SHIZUKU_RP2350_IPC_COMPARE) && !defined(SHIZUKU_RP2350_IPC_MTIME)
static shizuku::ipc_breakdown::histogram ipc_dwt_samples;
[[gnu::always_inline]] static inline uint32_t ipc_dwt_now() {
  asm volatile("" ::: "memory");
  const uint32_t t = *reinterpret_cast<volatile const uint32_t *>(0xe0001004u);
  asm volatile("" ::: "memory");
  return t;
}
#endif

SHIZUKU_U_COST_CODE __attribute__((naked, aligned(32))) void u_cost_code_begin() {
  asm volatile(".syntax unified\n.thumb\nnop\n");
}

SHIZUKU_U_COST_CODE __attribute__((naked)) uintptr_t u_cost_child_worker(uintptr_t arg0, uintptr_t, uintptr_t, uintptr_t) {
  asm volatile(
      ".syntax unified\n"
      ".thumb\n"
      "adds r0, r0, #1\n"
      "bx   lr\n"
  );
}

// These two probes stay inside the allowed code window, then deliberately cross it.
SHIZUKU_U_COST_CODE __attribute__((naked)) void u_cost_probe_code_access() {
  // 自分の literal を自分の直後へ置く (末尾の .ltorg まで離れると ldr = が届かない)。
  asm volatile(".syntax unified\n.thumb\nldr r0, =u_cost_denied_code\nbx r0\n.ltorg\n");
}

SHIZUKU_U_COST_CODE __attribute__((naked)) void u_cost_probe_data_access() {
  asm volatile(
      ".syntax unified\n.thumb\n"
      "ldr r0, =u_cost_p_stack\n"
      ".global u_cost_probe_data_fault_pc\n"
      "u_cost_probe_data_fault_pc:\n"
      "ldr r0, [r0]\n"
      "bx lr\n"
      ".ltorg\n");
}

// Registered only after timing so the measured child worker stays two instructions.
SHIZUKU_U_COST_CODE uintptr_t u_cost_denied_probe_worker(uintptr_t mode, uintptr_t,
                                                        uintptr_t, uintptr_t) {
  if (mode == 90) u_cost_probe_code_access();
  if (mode == 91) u_cost_probe_data_access();
#if defined(SHIZUKU_RP2350_IPC_MTIME)
  if (mode == 92) {
    auto *data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
    uint32_t control;
    asm volatile("mrs %0, control" : "=r"(control));
    const uint32_t a = ipc_mtime();
    asm volatile("nop\nnop\nnop\nnop" ::: "memory");
    const uint32_t b = ipc_mtime();
    data[50] = a; data[51] = b; data[52] = control;
    data[63] = 0x4d54494du;
  }
#endif
  return 0;
}

// This function is intentionally in a separate SRAM input section and is never called
// by privileged code. The U probe attempts to execute it while only u_cost is enabled.
__attribute__((used, noinline, aligned(32), section(".time_critical.u_cost_denied"), no_reorder, naked))
void u_cost_denied_code() {
  asm volatile(".syntax unified\n.thumb\nbx lr\n");
}

SHIZUKU_U_COST_CODE uintptr_t u_cost_parent_worker_fp(uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t);

SHIZUKU_U_COST_CODE uintptr_t u_cost_parent_worker(uintptr_t cmd, uintptr_t arg1, uintptr_t arg2, uintptr_t arg3) {
#if defined(SHIZUKU_RP2350_IPC_COMPARE) && !defined(SHIZUKU_RP2350_IPC_MTIME)
  if (cmd >= 93 && cmd <= 95) {
    uint32_t control;
    asm volatile("mrs %0, control" : "=r"(control));
    if ((control & 5u) != 0) return 0;  // DWT is privileged; this comparison uses FPCA=0.
    auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
    using shizuku::armv8m_abi::syscall;
    auto sample = [&](auto call) __attribute__((always_inline)) {
      uint32_t bad = 0;
      for (uint32_t i = 0; i < shizuku::ipc_breakdown::capacity; ++i) {
        const uint32_t before = ipc_dwt_now();
        const auto result = call();
        const uint32_t after = ipc_dwt_now();
        shizuku::ipc_breakdown::add(ipc_dwt_samples, uint32_t(after - before));
        bad += !result;
      }
      return bad;
    };
    uint32_t bad = 0;
    if (cmd == 93) {
      const uintptr_t target = data[54];
      bad = sample([&] { const auto r = syscall(4, target, 0, 41); return r.error == 0 && r.value == 42; });
    } else if (cmd == 94) {
      const uintptr_t target = data[62];
      bad = sample([&] { const auto r = syscall(33, target, 41); return r.error == 0 && r.value == 42; });
    } else {
      bad = sample([] { return true; });
    }
    data[56] = bad;
    return shizuku::ipc_breakdown::capacity;
  }
#endif
  if (cmd >= 20) return u_cost_parent_worker_fp(cmd, arg1, arg2, arg3);
  using shizuku::armv8m_abi::syscall;
  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  const uintptr_t child = data[0];
  const uintptr_t rounds = data[3];
#if defined(SHIZUKU_RP2350_IPC_COMPARE)
  if (cmd == 19) {
    const auto cr = syscall(1, data[54], data[1], data[57]);
    if (cr.error) return cr.error;
    const auto dr = syscall(32, data[54], 0);
    data[58] = dr.value;
    return dr.error;
  }
  if (cmd == 7 || cmd == 8 || cmd == 9) {
    const uintptr_t target = cmd == 8 ? data[62] : data[54];
    const uintptr_t n = data[61] ? data[61] : rounds;
    uint32_t ctrl_b = 0;
    asm volatile("mrs %0, control" : "=r"(ctrl_b));
    uintptr_t errors = 0, bad_values = 0;
    if (cmd == 7) {
      for (uintptr_t i = 0; i < n; ++i) {
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        const uint32_t t0 = ipc_mtime();
#endif
        const auto result = syscall(4, target, 0, 41);
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        const uint32_t t1 = ipc_mtime();
        data[64 + i] = t1 - t0;
#endif
        errors |= result.error;
        bad_values += result.value != 42;
      }
    } else if (cmd == 8) {
      for (uintptr_t i = 0; i < n; ++i) {
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        const uint32_t t0 = ipc_mtime();
#endif
        const auto result = syscall(33, target, 41);
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        const uint32_t t1 = ipc_mtime();
        data[64 + i] = t1 - t0;
#endif
        errors |= result.error;
        bad_values += result.value != 42;
      }
    } else {
      for (uintptr_t i = 0; i < n; ++i) {
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        const uint32_t t0 = ipc_mtime();
        const uint32_t t1 = ipc_mtime();
        data[64 + i] = t1 - t0;
#endif
        uintptr_t v = 42, e = 0;
        asm volatile("" : "+r"(v), "+r"(e) : "r"(target) : "memory");
        errors |= e;
        bad_values += v != 42;
      }
    }
    uint32_t ctrl_a = 0;
    asm volatile("mrs %0, control" : "=r"(ctrl_a));
    data[55] = errors;
    data[56] = bad_values;
    data[59] = ctrl_b;
    data[60] = ctrl_a;
    return n;
  }
#endif
  if (cmd == 1) return syscall(1, child, data[1], 2).error;
  if (cmd == 4) {
    const auto result = syscall(32, child);
    data[2] = result.value;
    return result.error;
  }
  const bool descriptor = cmd == 5 || cmd == 6 || cmd == 11 || cmd >= 15;
  const uintptr_t target = descriptor ? data[2] : child;
  const uintptr_t number = descriptor ? 33 : 4;
  auto call = [&](uintptr_t value) __attribute__((always_inline)) {
    return descriptor ? syscall(number, target, value) : syscall(number, target, 0, value);
  };
  if (cmd == 14 || cmd == 17) {
    const auto result = call(41);
    data[descriptor ? 15 : 10] = result.value;
    data[descriptor ? 16 : 11] = result.error;
    return 1;
  }
  if (cmd == 10 || cmd == 11) {
    for (uintptr_t i = 0; i < 32; ++i) (void)call(0);
    return 32;
  }
  if (cmd < 2 || cmd > 16 || cmd == 7 || cmd == 8 || cmd == 9) {
    // This cold command is used only after the timing runs. It adds no work to the
    // normal measured parent command paths.
    if (cmd == 18)
      return syscall(static_cast<uintptr_t>(shizuku::object_api::EXPORT_METHOD), 1,
                     reinterpret_cast<uintptr_t>(&u_cost_denied_probe_worker)).error;
    return 0;
  }
  const bool baseline = cmd == 2 || cmd == 5 || cmd == 12 || cmd == 15;
  const bool corrected = cmd >= 12;
  if (!corrected) {
    for (uintptr_t i = 0; i < 32; ++i) {
      if (!baseline) (void)call(0);
      else asm volatile("" : : "r"(number), "r"(target) : "memory");
    }
  }
  uintptr_t value = 0, error = 0;
  for (uintptr_t i = 0; i < rounds; ++i) {
    if (baseline) {
      if (corrected) ++value;
      asm volatile("" : "+r"(value), "+r"(error) : "r"(number), "r"(target) : "memory");
    } else {
      const auto result = call(corrected ? value : 0);
      value = result.value;
      error |= result.error;
    }
  }
  if (corrected) {
    const unsigned index = descriptor ? (baseline ? 24 : 27) : (baseline ? 18 : 21);
    data[index] = value;
    data[index + 1] = error;
    data[index + 2] = rounds;
  } else {
    data[descriptor ? (baseline ? 6 : 7) : (baseline ? 4 : 5)] = rounds;
    if (!baseline) {
      const auto result = call(41);
      data[descriptor ? 15 : 10] = result.value;
      data[descriptor ? 16 : 11] = result.error;
    }
  }
  return rounds;
}

// [COST-FP] 用の親 worker。cmd = 20/30 + sub_cmd (0 warm-up method, 1 warm-up desc,
// 2 baseline method, 3 measure method, 4 check method, 5 baseline desc, 6 measure desc, 7 check desc)。
// 計測ループの前後で CONTROL を生のまま data[base+0/1] へ残す (FPCA は bit2)。
SHIZUKU_U_COST_CODE uintptr_t u_cost_parent_worker_fp(uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t) {
  using shizuku::armv8m_abi::syscall;
  auto *const data = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
  const uintptr_t child = data[0];
  const uintptr_t rounds = data[3];

  uint32_t ctrl_b = 0;
  asm volatile("mrs %0, control" : "=r"(ctrl_b));

  const uint32_t sub_cmd = static_cast<uint32_t>(cmd % 10);
  const bool descriptor = sub_cmd == 1 || sub_cmd >= 5;
  const uintptr_t target = descriptor ? data[2] : child;
  const uintptr_t number = descriptor ? 33 : 4;
  auto call = [&](uintptr_t value) __attribute__((always_inline)) {
    return descriptor ? syscall(number, target, value) : syscall(number, target, 0, value);
  };

  if (sub_cmd == 4 || sub_cmd == 7) {
    const auto result = call(41);
    data[descriptor ? 52 : 50] = result.value;
    data[descriptor ? 53 : 51] = result.error;
    return 1;
  }
  if (sub_cmd == 0 || sub_cmd == 1) {
    for (uintptr_t i = 0; i < 32; ++i) (void)call(0);
    return 32;
  }

  const bool baseline = (sub_cmd == 2 || sub_cmd == 5);
  uintptr_t value = 0, error = 0;
  for (uintptr_t i = 0; i < rounds; ++i) {
    if (baseline) {
      ++value;
      asm volatile("" : "+r"(value), "+r"(error) : "r"(number), "r"(target) : "memory");
    } else {
      const auto result = call(value);
      value = result.value;
      error |= result.error;
    }
  }

  uint32_t ctrl_a = 0;
  asm volatile("mrs %0, control" : "=r"(ctrl_a));

  const unsigned base_idx = descriptor ? (baseline ? 40 : 45) : (baseline ? 30 : 35);
  data[base_idx + 0] = ctrl_b;
  data[base_idx + 1] = ctrl_a;
  data[base_idx + 2] = value;
  data[base_idx + 3] = error;
  data[base_idx + 4] = rounds;

  return rounds;
}

// オブジェクト専用の U 側 stub (call_entry / return_stub の複製) を置く SRAM コード領域のプール。
// 窓の中に居るので、窓が開いている間は U から RO+X、窓が閉じている setup 中だけ特権が書ける (W^X)。
// P / C の本体より後ろ (窓の末尾) に置くのは、P / C の配置とループのアラインを従来から動かさないため。
// 先に literal pool を吐いてから領域を取り、手前の関数の literal の到達距離を伸ばさない。
SHIZUKU_U_COST_CODE __attribute__((naked)) void u_cost_stub_pool_holder() {
  asm volatile(
      ".syntax unified\n.thumb\n"
      ".ltorg\n"
      ".balign 32\n"
      ".global u_cost_stub_pool_begin\n"
      "u_cost_stub_pool_begin:\n"
      ".space 512, 0\n"
      ".global u_cost_stub_pool_end\n"
      "u_cost_stub_pool_end:\n");
}

// 最後のliteral poolを窓内にflushしてから32B境界へalignし、window終端を置く。
SHIZUKU_U_COST_CODE __attribute__((naked)) void u_cost_code_end_pad() {
  asm volatile(".ltorg\n.balign 32\n.global u_cost_code_end\nu_cost_code_end:\n");
}

#else
// ホスト環境用スタブ
extern "C" {
uintptr_t u_cost_parent_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }
uintptr_t u_cost_parent_worker_fp(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }
uintptr_t u_cost_child_worker(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }
void u_cost_code_begin() {}
void u_cost_code_end_pad() {}
const char u_cost_code_end[1] = {};
unsigned char u_cost_stub_pool_begin[1] = {};
unsigned char u_cost_stub_pool_end[1] = {};
}
#endif

namespace shizuku::selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;

constexpr uintptr_t OBJECT_U_COST_P = object_id::cost_u_parent;
constexpr uintptr_t OBJECT_U_COST_C = object_id::cost_u_child;
constexpr uint32_t ROUNDS = 2048;
#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_COMPARE)
#if defined(SHIZUKU_RP2350_IPC_MTIME)
static ipc_breakdown::histogram ipc_compare_total;
static ipc_breakdown::histogram ipc_compare_empty;
#endif
static uint32_t ipc_report_words[14 * 1024 / sizeof(uint32_t)];
static size_t ipc_report_size = 0;
static bool ipc_report_overflow = false;
#endif

// 例外の入口別カウンタ (fault 各種と SysTick) の前後差。DWT 窓の外で読むだけで、
// SVC/PendSV には何も足さない。常時有効 (配置を動かす probe 切替えにしない)。
struct exception_window {
  KERNEL::exception_counts before, after;
};
struct exception_windows {
  static inline exception_window windows[16] = {};  // 0..7 既存の計測、8..15 は [COST-SRAM]
  static void begin(unsigned i) { windows[i].before = kernel_instance.exception_snapshot(); }
  static void end(unsigned i) { windows[i].after = kernel_instance.exception_snapshot(); }
  // 飽和 (UINT32_MAX) や巻き戻りは差を信用しない。
  static void report(unsigned i, const char *name) {
    const auto &w = windows[i];
    auto delta = [](uint32_t b, uint32_t a, bool &valid) -> unsigned long {
      if (b == UINT32_MAX || a == UINT32_MAX || a < b) { valid = false; return 0; }
      return a - b;
    };
    bool valid = true;
    const unsigned long mm = delta(w.before.memmanage, w.after.memmanage, valid);
    const unsigned long bf = delta(w.before.busfault, w.after.busfault, valid);
    const unsigned long uf = delta(w.before.usagefault, w.after.usagefault, valid);
    const unsigned long hf = delta(w.before.hardfault, w.after.hardfault, valid);
    const unsigned long st = delta(w.before.systick, w.after.systick, valid);
    const unsigned long fc = delta(w.before.faults, w.after.faults, valid);
    BOARD::diag_printf("[FAULTS] %s memmanage=%lu busfault=%lu usagefault=%lu "
                       "hardfault=%lu systick=%lu faults_total=%lu valid=%u\n",
                       name, mm, bf, uf, hf, st, fc, (unsigned)valid);
    []<class B = BOARD>() { if constexpr (requires { B::diag_drain(); }) B::diag_drain(); }();
  }
};


// Snapshots sit outside the DWT interval. Storage is only referenced when the
// opt-in route probe is enabled; individual bucket reads can be interrupted.
struct route_window {
  cost_probe::route_snapshot before, after;
  unsigned before_core, after_core;
};
template<bool Enabled> struct route_windows {
  static inline route_window windows[16] = {};  // 0..7 既存の計測、8..15 は [COST-SRAM]
  template<class A> static void begin(unsigned i) {
    exception_windows::begin(i); // 例外カウンタは probe 設定と無関係に常時
    if constexpr (Enabled) {
      auto &w = windows[i];
      w.before_core = typename A::core_num{}.index();
      w.before = cost_probe::routes<true>::snapshot(w.before_core);
    }
  }
  template<class A> static void end(unsigned i) {
    exception_windows::end(i);
    if constexpr (Enabled) {
      auto &w = windows[i];
      w.after_core = typename A::core_num{}.index();
      w.after = cost_probe::routes<true>::snapshot(w.after_core);
    }
  }
  template<class B> static void report(unsigned i, const char *name) {
    exception_windows::report(i, name);
    if constexpr (Enabled) {
      const auto &w = windows[i];
      const bool same_core = w.before_core == w.after_core;
      B::diag_printf("[ROUTE] %s core_before=%u core_after=%u same_core=%u\n",
                     name, w.before_core, w.after_core, (unsigned)same_core);
      if constexpr (requires { B::diag_drain(); }) B::diag_drain();
      for (unsigned api = 0; api < cost_probe::bucket_count; ++api) {
        const auto d = cost_probe::difference(w.before.direct[api], w.after.direct[api]);
        const auto g = cost_probe::difference(w.before.generic[api], w.after.generic[api]);
        if (d.value || g.value || !d.valid || !g.valid || !same_core) {
          B::diag_printf("[ROUTE] %s api=%u direct=%lu dvalid=%u generic=%lu gvalid=%u\n",
                         name, api, (unsigned long)d.value, (unsigned)(same_core && d.valid),
                         (unsigned long)g.value, (unsigned)(same_core && g.valid));
          if constexpr (requires { B::diag_drain(); }) B::diag_drain();
        }
      }
      const auto p = cost_probe::difference(w.before.pendsv_unknown, w.after.pendsv_unknown);
      B::diag_printf("[ROUTE] %s pendsv_unknown=%lu valid=%u\n", name,
                     (unsigned long)p.value, (unsigned)(same_core && p.valid));
      if constexpr (requires { B::diag_drain(); }) B::diag_drain();
    }
  }
};
using route_measure = route_windows<route_cost_probe_enabled>;

template <typename A> inline uint32_t cycles_now() {
#if defined(__arm__) || defined(__thumb__)
  __asm__ volatile("dmb" ::: "memory");
  const uint32_t cycles = A::cycle_counter_read();
  __asm__ volatile("dmb" ::: "memory");
  return cycles;
#elif defined(__riscv)
  __asm__ volatile("fence" ::: "memory");
  const uint32_t cycles = A::cycle_counter_read();
  __asm__ volatile("fence" ::: "memory");
  return cycles;
#else
  return 0;
#endif
}

struct shizuku_rp2350_u_cost_record_t {
  uint32_t magic;                 // 0x55554353 ("UUCS")
  uint32_t version;               // 3
  uint32_t rounds;                // 2048
  uint32_t baseline_method_mean;  // baseline mean for method call (legacy)
  uint32_t baseline_desc_mean;    // baseline mean for desc call (legacy)
  uint32_t method_raw_mean;       // (legacy)
  uint32_t method_net_mean;       // (legacy)
  uint32_t desc_raw_mean;         // (legacy)
  uint32_t desc_net_mean;         // (legacy)
  uint32_t checked_ok;            // (legacy)
  // 6A Corrected series:
  uint32_t corr_baseline_method_mean;
  uint32_t corr_baseline_desc_mean;
  uint32_t corr_method_raw_mean;
  uint32_t corr_method_net_mean;
  uint32_t corr_desc_raw_mean;
  uint32_t corr_desc_net_mean;
  uint32_t corr_checked_ok;
};
static_assert(sizeof(shizuku_rp2350_u_cost_record_t) == 68, "shizuku_rp2350_u_cost_record_t size");

volatile shizuku_rp2350_u_cost_record_t shizuku_rp2350_u_cost_record = {};
volatile uint32_t shizuku_rp2350_u_cost_stage = 0;

template <typename BOARD_TYPE>
void drain_diag_if_supported() {
  if constexpr (requires { BOARD_TYPE::diag_drain(); }) BOARD_TYPE::diag_drain();
}

void record_check(const char *name, bool ok, unsigned long got, unsigned long want) {
  account_selftest_check(passed, failed, ok);
  if (ok) {
    BOARD::diag_printf("[COST] PASS %s (=%lu)\n", name, got);
  } else {
    record_fail(name, got, want);
    BOARD::diag_printf("[COST] FAIL %s: got %lu want %lu\n", name, got, want);
  }
  drain_diag_if_supported<BOARD>();
}

} // namespace

#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_COMPARE)
void ipc_cdc_report::mark_incomplete() {
  ipc_report_overflow = true;
}

void ipc_cdc_report::append(const char *format, renderer render, const uint32_t *words, size_t count) {
  constexpr size_t capacity = sizeof(ipc_report_words) / sizeof(ipc_report_words[0]);
  if (3 + count > capacity - ipc_report_size) {
    mark_incomplete();
    return;
  }
  ipc_report_words[ipc_report_size++] = reinterpret_cast<uintptr_t>(format);
  ipc_report_words[ipc_report_size++] = reinterpret_cast<uintptr_t>(render);
  ipc_report_words[ipc_report_size++] = count;
  for (size_t i = 0; i < count; ++i)
    ipc_report_words[ipc_report_size++] = words[i];
}

void replay_ipc_report() {
  static size_t cursor = 0;
  if (ipc_report_size == 0) return;
  if (cursor == 0) {
    BOARD::diag_printf("[IPC-REPLAY] bytes=%lu overflow=%u\n",
                       (unsigned long)(ipc_report_size * sizeof(uint32_t)), unsigned(ipc_report_overflow));
    drain_diag_if_supported<BOARD>();
  }
  for (unsigned line = 0; line < 12 && cursor < ipc_report_size; ++line) {
    using render_fn = int (*)(char *, size_t, const char *, const uint32_t *);
    const auto format = reinterpret_cast<const char *>(ipc_report_words[cursor++]);
    const auto render = reinterpret_cast<render_fn>(ipc_report_words[cursor++]);
    const size_t count = ipc_report_words[cursor++];
    static char text[384];
    const int written = render(text, sizeof(text), format, ipc_report_words + cursor);
    cursor += count;
    if (written > 0 && static_cast<size_t>(written) < sizeof(text))
      BOARD::diag_printf("%s", text);
    else
      BOARD::diag_printf("[IPC-REPLAY] line format failed\n");
    drain_diag_if_supported<BOARD>();
  }
  if (cursor == ipc_report_size) cursor = 0;
}
#endif

void rp2350_u_cost() {
#if defined(__ARM_ARCH_8M_MAIN__) || defined(SHIZUKU_RP2350)
  if constexpr (ARCH::HAS_CYCLE_COUNTER) {
    ARCH::cycle_counter_enable();

    // 1. 親 P と子 C の保護窓を登録
    if constexpr (requires { ARCH::set_object_bounds(0, 0, 0, 0, 0); }) {
      ARCH::set_object_bounds(
          OBJECT_U_COST_P,
          reinterpret_cast<uintptr_t>(u_cost_p_data_pool),
          reinterpret_cast<uintptr_t>(u_cost_p_data_pool) + sizeof(u_cost_p_data_pool),
          0, 0);
      ARCH::set_object_bounds(
          OBJECT_U_COST_C,
          reinterpret_cast<uintptr_t>(u_cost_c_data_pool),
          reinterpret_cast<uintptr_t>(u_cost_c_data_pool) + sizeof(u_cost_c_data_pool),
          0, 0);
    }

    // 1b. U 側コードの SRAM window を検査して region 1 (REGION_UNUSED) に RO+X で張る。
    //     非特権に実行を開ける SRAM はこの 1 本だけで、計測が終わったら閉じる。
    //     MPU は core ごとなので、P / C が走る (= この) core にだけ張る。
    const u_cost_sram::range code_window{
        u_cost_sram::code_address(reinterpret_cast<uintptr_t>(&u_cost_code_begin)),
        reinterpret_cast<uintptr_t>(u_cost_code_end)};
    // 1a. オブジェクト専用 stub の複製を、窓の中のプールへ実行時に割り当てて書く。書込みは特権で、まだ
    //     この窓 (RO+X) は開いていない: 書き終えてから窓を開けるので、U から見える間は書換え不能。
    //     登録 (カーネルがその呼び先に使う call_entry の切替え) は、既存の計測が済んだ後に行う。
    //     ここでは何も切り替えないので、[COST-CORRECTED] / [COST-FP] は従来の flash の stub のまま測れる。
    struct stub_pool_t {
      uintptr_t next, end;
      void *alloc(size_t bytes) {  // 32B 境界で切る (窓の粒度。P と C が同じ line を共有しない)
        const uintptr_t size = (bytes + 31u) & ~uintptr_t(31);
        if (next + size > end) return nullptr;
        void *out = reinterpret_cast<void *>(next);
        next += size;
        return out;
      }
    } stub_pool{reinterpret_cast<uintptr_t>(u_cost_stub_pool_begin),
                reinterpret_cast<uintptr_t>(u_cost_stub_pool_end)};
    void *stub_image_p = nullptr;
    void *stub_image_c = nullptr;
    bool stub_images_ok = false;
    if constexpr (requires { ARCH::copy_stub_image(nullptr, 0u); }) {
      stub_image_p = stub_pool.alloc(ARCH::stub_image_bytes());
      stub_image_c = stub_pool.alloc(ARCH::stub_image_bytes());
      stub_images_ok = stub_image_p != nullptr && stub_image_c != nullptr &&
                       ARCH::copy_stub_image(stub_image_p, ARCH::stub_image_bytes()) &&
                       ARCH::copy_stub_image(stub_image_c, ARCH::stub_image_bytes());
      BOARD::diag_printf("[UCODE] stub_pool=%08lx..%08lx image_bytes=%lu p=%08lx c=%08lx ok=%u\n",
                         (unsigned long)reinterpret_cast<uintptr_t>(u_cost_stub_pool_begin),
                         (unsigned long)reinterpret_cast<uintptr_t>(u_cost_stub_pool_end),
                         (unsigned long)ARCH::stub_image_bytes(),
                         (unsigned long)reinterpret_cast<uintptr_t>(stub_image_p),
                         (unsigned long)reinterpret_cast<uintptr_t>(stub_image_c),
                         (unsigned)stub_images_ok);
      drain_diag_if_supported<BOARD>();
      if (!stub_images_ok) BOARD::panic("rp2350_u_cost: cannot place per-object stub images");
    }
    {
      // 窓の中に居なければならない関数/stub。stub の image も entries に入れて窓内を検査する。
      const uintptr_t entries[] = {reinterpret_cast<uintptr_t>(&u_cost_parent_worker),
                                   reinterpret_cast<uintptr_t>(&u_cost_child_worker),
                                   stub_image_p ? reinterpret_cast<uintptr_t>(stub_image_p)
                                                : reinterpret_cast<uintptr_t>(&u_cost_child_worker),
                                   stub_image_c ? reinterpret_cast<uintptr_t>(stub_image_c)
                                                : reinterpret_cast<uintptr_t>(&u_cost_child_worker)};
      if (stub_images_ok && (stub_pool.end > code_window.end ||
                             stub_pool.next > stub_pool.end))
        BOARD::panic("rp2350_u_cost: stub pool is not inside the U code window");
      const u_cost_sram::range protected_ranges[] = {
          {reinterpret_cast<uintptr_t>(u_cost_p_data_pool),
           reinterpret_cast<uintptr_t>(u_cost_p_data_pool) + sizeof(u_cost_p_data_pool)},
          {reinterpret_cast<uintptr_t>(u_cost_p_stack),
           reinterpret_cast<uintptr_t>(u_cost_p_stack) + sizeof(u_cost_p_stack)},
          {reinterpret_cast<uintptr_t>(u_cost_c_data_pool),
           reinterpret_cast<uintptr_t>(u_cost_c_data_pool) + sizeof(u_cost_c_data_pool)},
          {reinterpret_cast<uintptr_t>(u_cost_c_stack),
           reinterpret_cast<uintptr_t>(u_cost_c_stack) + sizeof(u_cost_c_stack)}};
      const auto verdict = u_cost_sram::check_code_window(
          code_window, {CHIP::kSramBase, CHIP::kSramEnd}, entries, protected_ranges);
      // pad のアドレスを出すのは --gc-sections に pad を捨てさせないため (配置確認にも使う)。
      BOARD::diag_printf("[UCODE] window=%08lx..%08lx bytes=%lu entries=%08lx,%08lx pad=%lu "
                         "pad_flash=%08lx pad_bss=%08lx verdict=%u\n",
                         (unsigned long)code_window.begin, (unsigned long)code_window.end,
                         (unsigned long)(code_window.end - code_window.begin),
                         (unsigned long)entries[0], (unsigned long)entries[1],
                         (unsigned long)shizuku::layout_pad_bytes,
                         (unsigned long)u_cost_layout_pad_flash,
                         (unsigned long)u_cost_layout_pad_bss, (unsigned)verdict);
      drain_diag_if_supported<BOARD>();
      if (verdict != u_cost_sram::verdict::ok) {
        BOARD::panic("rp2350_u_cost: U code window is not a valid SRAM window");
      }
      if (!u_cost_sram::denied_code_entry(
              code_window, {CHIP::kSramBase, CHIP::kSramEnd},
              reinterpret_cast<uintptr_t>(&u_cost_denied_code))) {
        BOARD::panic("rp2350_u_cost: denied-code probe is not outside the U code window");
      }
    }
    // 2. スタックのカナリア初期化
    constexpr uint32_t U_STACK_CANARY = 0x5A5A5A5Au;
    auto *p_stack_words = reinterpret_cast<uint32_t *>(u_cost_p_stack);
    for (size_t i = 0; i < sizeof(u_cost_p_stack) / sizeof(uint32_t); ++i) {
      p_stack_words[i] = U_STACK_CANARY;
    }
    auto *c_stack_words = reinterpret_cast<uint32_t *>(u_cost_c_stack);
    for (size_t i = 0; i < sizeof(u_cost_c_stack) / sizeof(uint32_t); ++i) {
      c_stack_words[i] = U_STACK_CANARY;
    }

    // 3. 共有データ窓の初期化
    auto *shared = reinterpret_cast<volatile uint32_t *>(u_cost_p_data_pool);
    for (size_t i = 0; i < sizeof(u_cost_p_data_pool) / sizeof(uint32_t); ++i) {
      shared[i] = 0;
    }
    shared[0] = OBJECT_U_COST_C;
    shared[1] = reinterpret_cast<uintptr_t>(&u_cost_child_worker);
    shared[2] = 0; // desc_index
    shared[3] = ROUNDS; // 2048

    // REGION_UNUSED is core-global, so keep it open only for this U-cost test interval.
    // Normal completion closes it by RAII; the only failure exits below are noreturn panic.
    const auto sync_mpu = [] { asm volatile("dsb\nisb" ::: "memory"); };
    u_cost_sram::scoped_code_window<ARCH, decltype(sync_mpu)> code_window_scope(
        code_window, sync_mpu);

    // 4. 親 P を CREATE_OBJECT (非特権フラグ OBJECT_UNPRIVILEGED=2 を指定)
    shizuku_rp2350_u_cost_stage = 0xC05010u;
    const auto create_p_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CREATE_OBJECT),
        OBJECT_U_COST_P,
        reinterpret_cast<uintptr_t>(&u_cost_parent_worker),
        OBJECT_UNPRIVILEGED);
    if (create_p_res.error != 0) {
      BOARD::panic("rp2350_u_cost: failed to create parent P");
    }

    // 5. 親 P に cmd=1 (子 C 作成) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05020u;
    const auto create_c_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        1 /* cmd=1 */);
    if (create_c_res.error != 0) {
      BOARD::panic("rp2350_u_cost: failed to create child C via P");
    }

    // 6. 親 P に cmd=2 (baseline method) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05030u;
    route_measure::begin<ARCH>(0);
    const auto base_meth_xip_before = xip_cost_start();
    const uint32_t t_base_meth_start = cycles_now<ARCH>();
    const auto base_meth_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        2 /* cmd=2: baseline method */);
    const uint32_t t_base_meth_end = cycles_now<ARCH>();
    const auto base_meth_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(0);
    const uint32_t base_meth_cycles = t_base_meth_end - t_base_meth_start;

    // 7. 親 P に cmd=3 (measure method) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05040u;
    route_measure::begin<ARCH>(1);
    const auto meth_xip_before = xip_cost_start();
    const uint32_t t_meth_start = cycles_now<ARCH>();
    const auto meth_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        3 /* cmd=3: measure method */);
    const uint32_t t_meth_end = cycles_now<ARCH>();
    const auto meth_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(1);
    const uint32_t meth_cycles = t_meth_end - t_meth_start;

    // 8. 親 P に cmd=4 (create desc) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05050u;
    const auto desc_create_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        4 /* cmd=4: create desc */);

    // 9. 親 P に cmd=5 (baseline desc) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05060u;
    route_measure::begin<ARCH>(2);
    const auto base_desc_xip_before = xip_cost_start();
    const uint32_t t_base_desc_start = cycles_now<ARCH>();
    const auto base_desc_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        5 /* cmd=5: baseline desc */);
    const uint32_t t_base_desc_end = cycles_now<ARCH>();
    const auto base_desc_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(2);
    const uint32_t base_desc_cycles = t_base_desc_end - t_base_desc_start;

    // 10. 親 P に cmd=6 (measure desc) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05070u;
    route_measure::begin<ARCH>(3);
    const auto desc_xip_before = xip_cost_start();
    const uint32_t t_desc_start = cycles_now<ARCH>();
    const auto desc_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P,
        0,
        6 /* cmd=6: measure desc */);
    const uint32_t t_desc_end = cycles_now<ARCH>();
    const auto desc_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(3);
    const uint32_t desc_cycles = t_desc_end - t_desc_start;
    xip_cost_report<BOARD>("U-U method baseline", base_meth_xip_before, base_meth_xip_after);
    xip_cost_report<BOARD>("U-U desc baseline", base_desc_xip_before, base_desc_xip_after);
    xip_cost_report<BOARD>("U-U method legacy", meth_xip_before, meth_xip_after);
    xip_cost_report<BOARD>("U-U desc legacy", desc_xip_before, desc_xip_after);
    route_measure::report<BOARD>(0, "U-U method baseline legacy");
    route_measure::report<BOARD>(1, "U-U method legacy");
    route_measure::report<BOARD>(2, "U-U desc baseline legacy");
    route_measure::report<BOARD>(3, "U-U desc legacy");

    // ループ完走の検証
    if (base_meth_res.error != 0 || base_meth_res.value != ROUNDS || shared[4] != ROUNDS) {
      BOARD::diag_printf("[COST] WARN baseline method mismatch: err=%lu res=%lu shared=%lu want=%lu\n",
                         (unsigned long)base_meth_res.error,
                         (unsigned long)base_meth_res.value,
                         (unsigned long)shared[4],
                         (unsigned long)ROUNDS);
    }
    if (meth_res.error != 0 || meth_res.value != ROUNDS || shared[5] != ROUNDS) {
      BOARD::diag_printf("[COST] WARN measure method mismatch: err=%lu res=%lu shared=%lu want=%lu\n",
                         (unsigned long)meth_res.error,
                         (unsigned long)meth_res.value,
                         (unsigned long)shared[5],
                         (unsigned long)ROUNDS);
    }
    if (base_desc_res.error != 0 || base_desc_res.value != ROUNDS || shared[6] != ROUNDS) {
      BOARD::diag_printf("[COST] WARN baseline desc mismatch: err=%lu res=%lu shared=%lu want=%lu\n",
                         (unsigned long)base_desc_res.error,
                         (unsigned long)base_desc_res.value,
                         (unsigned long)shared[6],
                         (unsigned long)ROUNDS);
    }
    if (desc_res.error != 0 || desc_res.value != ROUNDS || shared[7] != ROUNDS) {
      BOARD::diag_printf("[COST] WARN measure desc mismatch: err=%lu res=%lu shared=%lu want=%lu\n",
                         (unsigned long)desc_res.error,
                         (unsigned long)desc_res.value,
                         (unsigned long)shared[7],
                         (unsigned long)ROUNDS);
    }

    // 結果の集計と表示
    const uint32_t meth_val = shared[10]; // offset 40
    const uint32_t meth_err = shared[11]; // offset 44

    const uint32_t desc_val = shared[15]; // offset 60
    const uint32_t desc_err = shared[16]; // offset 64

    const uint32_t base_meth_mean = base_meth_cycles / ROUNDS;
    const uint32_t meth_raw_mean = meth_cycles / ROUNDS;
    const uint32_t net_meth_mean = meth_cycles > base_meth_cycles
                                       ? (meth_cycles - base_meth_cycles) / ROUNDS
                                       : 0;

    const uint32_t base_desc_mean = base_desc_cycles / ROUNDS;
    const uint32_t desc_raw_mean = desc_cycles / ROUNDS;
    const uint32_t net_desc_mean = desc_cycles > base_desc_cycles
                                       ? (desc_cycles - base_desc_cycles) / ROUNDS
                                       : 0;

    BOARD::diag_printf(
        "[COST-LEGACY] %-24s net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
        "U->U method call (1 hop)",
        (unsigned long)net_meth_mean,
        (unsigned long)meth_raw_mean,
        (unsigned long)base_meth_mean);
    BOARD::diag_printf(
        "[COST-LEGACY] %-24s net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
        "U->U desc call (1 hop)",
        (unsigned long)net_desc_mean,
        (unsigned long)desc_raw_mean,
        (unsigned long)base_desc_mean);

    // =======================================================================
    // 6A Corrected series:
    // =======================================================================
    shizuku_rp2350_u_cost_stage = 0xC05100u;
    const bool counter_enabled = ARCH::cycle_counter_enable();

    // 11. 親 P に cmd=10 (warm-up method: 計測区間外) を実行させる
    const auto corr_meth_warmup_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), OBJECT_U_COST_P, 0, 10 /* cmd=10 */);

    // 12. 親 P に cmd=12 (baseline method corrected) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05110u;
    route_measure::begin<ARCH>(4);
    const auto corr_base_meth_xip_before = xip_cost_start();
    const uint32_t t_corr_base_meth_start = cycles_now<ARCH>();
    const auto corr_base_meth_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 12 /* cmd=12 */);
    const uint32_t t_corr_base_meth_end = cycles_now<ARCH>();
    const auto corr_base_meth_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(4);
    const uint32_t corr_base_meth_cycles = t_corr_base_meth_end - t_corr_base_meth_start;

    // 13. 親 P に cmd=13 (measure method corrected) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05120u;
    route_measure::begin<ARCH>(5);
    const auto corr_meth_xip_before = xip_cost_start();
    const uint32_t t_corr_meth_start = cycles_now<ARCH>();
    const auto corr_meth_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 13 /* cmd=13 */);
    const uint32_t t_corr_meth_end = cycles_now<ARCH>();
    const auto corr_meth_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(5);
    const uint32_t corr_meth_cycles = t_corr_meth_end - t_corr_meth_start;

    // 14. 親 P に cmd=14 (verify method check 41->42: 計測区間外) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05130u;
    const auto corr_meth_check_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 14 /* cmd=14 */);

    // 15. 親 P に cmd=11 (warm-up desc: 計測区間外) を実行させる
    const auto corr_desc_warmup_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), OBJECT_U_COST_P, 0, 11 /* cmd=11 */);

    // 16. 親 P に cmd=15 (baseline desc corrected) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05140u;
    route_measure::begin<ARCH>(6);
    const auto corr_base_desc_xip_before = xip_cost_start();
    const uint32_t t_corr_base_desc_start = cycles_now<ARCH>();
    const auto corr_base_desc_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 15 /* cmd=15 */);
    const uint32_t t_corr_base_desc_end = cycles_now<ARCH>();
    const auto corr_base_desc_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(6);
    const uint32_t corr_base_desc_cycles = t_corr_base_desc_end - t_corr_base_desc_start;

    // 17. 親 P に cmd=16 (measure desc corrected) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05150u;
    route_measure::begin<ARCH>(7);
    const auto corr_desc_xip_before = xip_cost_start();
    const uint32_t t_corr_desc_start = cycles_now<ARCH>();
    const auto corr_desc_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 16 /* cmd=16 */);
    const uint32_t t_corr_desc_end = cycles_now<ARCH>();
    const auto corr_desc_xip_after = xip_cost_snapshot();
    route_measure::end<ARCH>(7);
    const uint32_t corr_desc_cycles = t_corr_desc_end - t_corr_desc_start;
    xip_cost_report<BOARD>("U-U method baseline corrected", corr_base_meth_xip_before, corr_base_meth_xip_after);
    xip_cost_report<BOARD>("U-U desc baseline corrected", corr_base_desc_xip_before, corr_base_desc_xip_after);
    xip_cost_report<BOARD>("U-U method corrected", corr_meth_xip_before, corr_meth_xip_after);
    xip_cost_report<BOARD>("U-U desc corrected", corr_desc_xip_before, corr_desc_xip_after);
    route_measure::report<BOARD>(4, "U-U method baseline corrected");
    route_measure::report<BOARD>(5, "U-U method corrected");
    route_measure::report<BOARD>(6, "U-U desc baseline corrected");
    route_measure::report<BOARD>(7, "U-U desc corrected");

    // 18. 親 P に cmd=17 (verify desc check 41->42: 計測区間外) を実行させる
    shizuku_rp2350_u_cost_stage = 0xC05160u;
    const auto corr_desc_check_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD),
        OBJECT_U_COST_P, 0, 17 /* cmd=17 */);

    // Probe both SRAM execute denial and data denial while the bounded code window is open.
    // Use a separate thread because faults stop only the offending thread.
    const auto export_probe_res = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), OBJECT_U_COST_P, 0, 18);
    record_check("u_cost denied-probe method registered",
                 export_probe_res.error == 0 && export_probe_res.value == 0,
                 export_probe_res.value, 0);
    auto run_denied_probe = [&](uintptr_t mode, const char *name, bool code_probe) {
      const uint32_t faults_before = kernel_instance.faults().count;
      const auto spawned = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN),
                                         OBJECT_U_COST_P, 1, mode);
      const bool spawn_ok = spawned.error == 0 && spawned.value != 0;
      if (spawn_ok) {
        for (uint32_t guard = 0;
             guard < 200 && kernel_instance.faults().count == faults_before; ++guard)
          ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD));
      }
      const auto &fault = kernel_instance.faults();
      const bool new_fault = spawn_ok && fault.count == faults_before + 1;
      bool expected_fault = new_fault && fault.thread == spawned.value;
      if (code_probe) {
        expected_fault = expected_fault && (fault.status & 0x1u) != 0 &&
                         (fault.pc & ~uintptr_t(1)) ==
                             u_cost_sram::code_address(
                                 reinterpret_cast<uintptr_t>(&u_cost_denied_code));
      } else {
        expected_fault = expected_fault && (fault.status & 0x82u) == 0x82u &&
                         fault.address == reinterpret_cast<uintptr_t>(u_cost_p_stack) &&
                         (fault.pc & ~uintptr_t(1)) ==
                             u_cost_sram::code_address(
                                 reinterpret_cast<uintptr_t>(u_cost_probe_data_fault_pc));
      }
      record_check(name, expected_fault, fault.status,
                   code_probe ? 0x1u : 0x82u);
      record_check("u_cost SRAM deny probe stopped only its thread",
                   new_fault && fault.thread == spawned.value,
                   fault.thread, spawned.value);
      BOARD::diag_printf("[UCODE-DENY] mode=%lu spawn=%lu faults=%lu thread=%lu "
                         "pc=%08lx address=%08lx cfsr=%08lx\n",
                         (unsigned long)mode, (unsigned long)spawned.value,
                         (unsigned long)fault.count, (unsigned long)fault.thread,
                         (unsigned long)fault.pc, (unsigned long)fault.address,
                         (unsigned long)fault.status);
      drain_diag_if_supported<BOARD>();
    };
    run_denied_probe(90, "u_cost SRAM code outside executable window faults", true);
    run_denied_probe(91, "u_cost SRAM data outside object window faults", false);

    // 結果抽出
    const uint32_t corr_meth_final = shared[21];       // offset 84 (want ROUNDS)
    const uint32_t corr_meth_accum_err = shared[22];   // offset 88 (want 0)
    const uint32_t corr_desc_final = shared[27];       // offset 108 (want ROUNDS)
    const uint32_t corr_desc_accum_err = shared[28];   // offset 112 (want 0)

    const uint32_t corr_meth_check_val = shared[10];   // offset 40 (want 42)
    const uint32_t corr_meth_check_err = shared[11];   // offset 44 (want 0)
    const uint32_t corr_desc_check_val = shared[15];   // offset 60 (want 42)
    const uint32_t corr_desc_check_err = shared[16];   // offset 64 (want 0)

    const uint32_t corr_base_meth_mean = corr_base_meth_cycles / ROUNDS;
    const uint32_t corr_meth_raw_mean = corr_meth_cycles / ROUNDS;
    const uint32_t corr_net_meth_mean = corr_meth_cycles > corr_base_meth_cycles
                                           ? (corr_meth_cycles - corr_base_meth_cycles) / ROUNDS
                                           : 0;

    const uint32_t corr_base_desc_mean = corr_base_desc_cycles / ROUNDS;
    const uint32_t corr_desc_raw_mean = corr_desc_cycles / ROUNDS;
    const uint32_t corr_net_desc_mean = corr_desc_cycles > corr_base_desc_cycles
                                           ? (corr_desc_cycles - corr_base_desc_cycles) / ROUNDS
                                           : 0;

    BOARD::diag_printf(
        "[COST-CORRECTED] %-24s net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
        "U->U method call (1 hop)",
        (unsigned long)corr_net_meth_mean,
        (unsigned long)corr_meth_raw_mean,
        (unsigned long)corr_base_meth_mean);
    drain_diag_if_supported<BOARD>();
    BOARD::diag_printf(
        "[COST-CORRECTED] %-24s net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
        "U->U desc call (1 hop)",
        (unsigned long)corr_net_desc_mean,
        (unsigned long)corr_desc_raw_mean,
        (unsigned long)corr_base_desc_mean);
    drain_diag_if_supported<BOARD>();

    // RAM レコードへの記録
    shizuku_rp2350_u_cost_record.magic = 0x55554353u; // "UUCS"
    shizuku_rp2350_u_cost_record.version = 3;
    shizuku_rp2350_u_cost_record.rounds = ROUNDS;
    shizuku_rp2350_u_cost_record.baseline_method_mean = base_meth_mean;
    shizuku_rp2350_u_cost_record.baseline_desc_mean = base_desc_mean;
    shizuku_rp2350_u_cost_record.method_raw_mean = meth_raw_mean;
    shizuku_rp2350_u_cost_record.method_net_mean = net_meth_mean;
    shizuku_rp2350_u_cost_record.desc_raw_mean = desc_raw_mean;
    shizuku_rp2350_u_cost_record.desc_net_mean = net_desc_mean;

    shizuku_rp2350_u_cost_record.corr_baseline_method_mean = corr_base_meth_mean;
    shizuku_rp2350_u_cost_record.corr_baseline_desc_mean = corr_base_desc_mean;
    shizuku_rp2350_u_cost_record.corr_method_raw_mean = corr_meth_raw_mean;
    shizuku_rp2350_u_cost_record.corr_method_net_mean = corr_net_meth_mean;
    shizuku_rp2350_u_cost_record.corr_desc_raw_mean = corr_desc_raw_mean;
    shizuku_rp2350_u_cost_record.corr_desc_net_mean = corr_net_desc_mean;

    // PASS/FAIL アサーション (D7 Legacy)
    const bool meth_ok = (meth_err == 0 && meth_val == 42);
    record_check("u_cost [LEGACY]: U->U method call returns 42", meth_ok, meth_val, 42);

    const bool desc_ok = (desc_err == 0 && desc_val == 42);
    record_check("u_cost [LEGACY]: U->U descriptor call returns 42", desc_ok, desc_val, 42);

    shizuku_rp2350_u_cost_record.checked_ok = (meth_ok && desc_ok) ? 1u : 0u;

    // PASS/FAIL アサーション (6A Corrected)
    const bool counter_ok = counter_enabled &&
                            (corr_base_meth_cycles > 0) &&
                            (corr_meth_cycles > corr_base_meth_cycles) &&
                            (corr_base_desc_cycles > 0) &&
                            (corr_desc_cycles > corr_base_desc_cycles);
    record_check("u_cost [CORRECTED]: DWT cycle counter progressed and valid", counter_ok, counter_ok ? 1 : 0, 1);

    const uint32_t desc_create_inner_error = static_cast<uint32_t>(desc_create_res.value);
    const bool desc_create_ok = (desc_create_res.error == 0 && desc_create_inner_error == 0);
    record_check("u_cost [CORRECTED]: CREATE_METHOD_DESCRIPTOR succeeded", desc_create_ok,
                 desc_create_ok ? 0 : 1, 0);

    u_cost_eval_input_t meth_eval{
        .counter_enabled = counter_enabled,
        .base_cycles = corr_base_meth_cycles,
        .measure_cycles = corr_meth_cycles,
        .final_chain_value = corr_meth_final,
        .accumulated_error = corr_meth_accum_err,
        .verify_value = corr_meth_check_val,
        .verify_error = corr_meth_check_err,
        .verify_outer_error = static_cast<uint32_t>(corr_meth_check_res.error),
        .verify_outer_value = static_cast<uint32_t>(corr_meth_check_res.value),
        .desc_create_error = desc_create_inner_error,
        .desc_create_outer_error = static_cast<uint32_t>(desc_create_res.error),
        .expected_rounds = ROUNDS,
        .outer_error = static_cast<uint32_t>(corr_meth_res.error),
        .outer_value = static_cast<uint32_t>(corr_meth_res.value),
        .executed_rounds = shared[23],
        .baseline_outer_error = static_cast<uint32_t>(corr_base_meth_res.error),
        .baseline_outer_value = static_cast<uint32_t>(corr_base_meth_res.value),
        .baseline_executed_rounds = shared[20],
        .warmup_outer_error = static_cast<uint32_t>(corr_meth_warmup_res.error),
        .warmup_rounds = static_cast<uint32_t>(corr_meth_warmup_res.value),
    };
    const bool corr_meth_ok = evaluate_u_cost_invariants(meth_eval);
    record_check("u_cost [CORRECTED]: method call chain & error accumulation", corr_meth_ok, corr_meth_final, ROUNDS);

    u_cost_eval_input_t desc_eval{
        .counter_enabled = counter_enabled,
        .base_cycles = corr_base_desc_cycles,
        .measure_cycles = corr_desc_cycles,
        .final_chain_value = corr_desc_final,
        .accumulated_error = corr_desc_accum_err,
        .verify_value = corr_desc_check_val,
        .verify_error = corr_desc_check_err,
        .verify_outer_error = static_cast<uint32_t>(corr_desc_check_res.error),
        .verify_outer_value = static_cast<uint32_t>(corr_desc_check_res.value),
        .desc_create_error = desc_create_inner_error,
        .desc_create_outer_error = static_cast<uint32_t>(desc_create_res.error),
        .expected_rounds = ROUNDS,
        .outer_error = static_cast<uint32_t>(corr_desc_res.error),
        .outer_value = static_cast<uint32_t>(corr_desc_res.value),
        .executed_rounds = shared[29],
        .baseline_outer_error = static_cast<uint32_t>(corr_base_desc_res.error),
        .baseline_outer_value = static_cast<uint32_t>(corr_base_desc_res.value),
        .baseline_executed_rounds = shared[26],
        .warmup_outer_error = static_cast<uint32_t>(corr_desc_warmup_res.error),
        .warmup_rounds = static_cast<uint32_t>(corr_desc_warmup_res.value),
    };
    const bool corr_desc_ok = evaluate_u_cost_invariants(desc_eval);
    record_check("u_cost [CORRECTED]: descriptor call chain & error accumulation", corr_desc_ok, corr_desc_final, ROUNDS);

    shizuku_rp2350_u_cost_record.corr_checked_ok = (counter_ok && desc_create_ok && corr_meth_ok && corr_desc_ok) ? 1u : 0u;

    // =======================================================================
    // [COST-FP]: caller の FP 状態 (CONTROL.FPCA = 0 / 1) 別の U→U 往復。
    // 特権側が P を呼ぶ直前に FPCA を設定し、P の計測ループ前後で CONTROL を読み戻して
    // 本当にその状態で測れたかを確認する。[COST-CORRECTED] の出力・値は変えない。
    // =======================================================================
    auto set_boot_fpca = [](uint32_t want_fpca) -> uint32_t {
#if defined(__ARM_ARCH_8M_MAIN__)
      if (want_fpca == 0) {
        asm volatile(
            "mrs r0, control\n"
            "bic r0, r0, #4\n"
            "msr control, r0\n"
            "isb\n"
            ::: "r0", "memory");
      } else {
        asm volatile(
            "movs r0, #0\n"
            "vmov s0, r0\n"
            "isb\n"
            ::: "r0", "s0", "memory");
      }
      uint32_t ctrl = 0;
      asm volatile("mrs %0, control" : "=r"(ctrl));
      return (ctrl >> 2) & 1u;
#else
      return want_fpca;
#endif
    };

    // sram=true は [COST-SRAM]: 同じ計測を、P / C が専用の SRAM stub を使い、region 0 (flash 実行窓) を
    // 外した状態で行う。区間ごとに XIP カウンタと例外カウンタ (systick など) も読む。sram=false の出力・値・
    // 呼び出し順は従来と同じ ([XIP] 等は出さない)。
    auto run_fp_condition = [&](uint32_t want_fpca, uint32_t cmd_base, bool sram = false) {
      const char *const tag = sram ? "COST-SRAM" : "COST-FP";
      const unsigned rw = 8u + want_fpca * 4u;  // route_measure の窓 (sram 時のみ)
      xip_snapshot xip_b[4] = {}, xip_a[4] = {};
      auto xip_begin = [&](unsigned k) {
        if (sram) { route_measure::begin<ARCH>(rw + k); xip_b[k] = xip_cost_start(); }
      };
      auto xip_end = [&](unsigned k) {
        if (sram) { xip_a[k] = xip_cost_snapshot(); route_measure::end<ARCH>(rw + k); }
      };
      u_cost_fp_invariants_input_t fp_inv{};
      fp_inv.expected_fpca = want_fpca;
      auto fpca_of = [](uint32_t control) -> uint32_t { return (control >> 2) & 1u; };
      auto call_p = [&](uint32_t sub) {
        return ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                             OBJECT_U_COST_P, 0, cmd_base + sub);
      };

      set_boot_fpca(want_fpca);
      const auto fp_warm_meth_res = call_p(0);

      fp_inv.priv_meth_base = set_boot_fpca(want_fpca);
      xip_begin(0);
      const uint32_t t_base_meth_start = cycles_now<ARCH>();
      const auto fp_base_meth_res = call_p(2);
      const uint32_t t_base_meth_end = cycles_now<ARCH>();
      xip_end(0);
      const uint32_t fp_base_meth_cycles = t_base_meth_end - t_base_meth_start;

      fp_inv.priv_meth_meas = set_boot_fpca(want_fpca);
      xip_begin(1);
      const uint32_t t_meth_start = cycles_now<ARCH>();
      const auto fp_meth_res = call_p(3);
      const uint32_t t_meth_end = cycles_now<ARCH>();
      xip_end(1);
      const uint32_t fp_meth_cycles = t_meth_end - t_meth_start;

      set_boot_fpca(want_fpca);
      const auto fp_meth_check_res = call_p(4);

      set_boot_fpca(want_fpca);
      const auto fp_warm_desc_res = call_p(1);

      fp_inv.priv_desc_base = set_boot_fpca(want_fpca);
      xip_begin(2);
      const uint32_t t_base_desc_start = cycles_now<ARCH>();
      const auto fp_base_desc_res = call_p(5);
      const uint32_t t_base_desc_end = cycles_now<ARCH>();
      xip_end(2);
      const uint32_t fp_base_desc_cycles = t_base_desc_end - t_base_desc_start;

      fp_inv.priv_desc_meas = set_boot_fpca(want_fpca);
      xip_begin(3);
      const uint32_t t_desc_start = cycles_now<ARCH>();
      const auto fp_desc_res = call_p(6);
      const uint32_t t_desc_end = cycles_now<ARCH>();
      xip_end(3);
      const uint32_t fp_desc_cycles = t_desc_end - t_desc_start;

      set_boot_fpca(want_fpca);
      const auto fp_desc_check_res = call_p(7);

      // shared[30..34] method baseline, [35..39] method measure,
      // [40..44] desc baseline, [45..49] desc measure: {CONTROL before, CONTROL after, value, error, rounds}
      const uint32_t meth_meas_ctrl_before = shared[35];
      fp_inv.u_meth_base_before = fpca_of(shared[30]);
      fp_inv.u_meth_base_after = fpca_of(shared[31]);
      fp_inv.u_meth_meas_before = fpca_of(shared[35]);
      fp_inv.u_meth_meas_after = fpca_of(shared[36]);
      const uint32_t meth_base_rounds = shared[34];
      const uint32_t meth_final = shared[37];
      const uint32_t meth_accum_err = shared[38];
      const uint32_t meth_rounds = shared[39];

      const uint32_t desc_meas_ctrl_before = shared[45];
      fp_inv.u_desc_base_before = fpca_of(shared[40]);
      fp_inv.u_desc_base_after = fpca_of(shared[41]);
      fp_inv.u_desc_meas_before = fpca_of(shared[45]);
      fp_inv.u_desc_meas_after = fpca_of(shared[46]);
      const uint32_t desc_base_rounds = shared[44];
      const uint32_t desc_final = shared[47];
      const uint32_t desc_accum_err = shared[48];
      const uint32_t desc_rounds = shared[49];

      const uint32_t meth_check_val = shared[50];
      const uint32_t meth_check_err = shared[51];
      const uint32_t desc_check_val = shared[52];
      const uint32_t desc_check_err = shared[53];

      BOARD::diag_printf(
          "[%s] caller CONTROL=0x%08lx (method, fpca=%lu) / 0x%08lx (desc, fpca=%lu) at measure-loop start, want fpca=%lu\n",
          tag, (unsigned long)meth_meas_ctrl_before, (unsigned long)fpca_of(meth_meas_ctrl_before),
          (unsigned long)desc_meas_ctrl_before, (unsigned long)fpca_of(desc_meas_ctrl_before),
          (unsigned long)want_fpca);
      drain_diag_if_supported<BOARD>();

      const uint32_t fp_base_meth_mean = fp_base_meth_cycles / ROUNDS;
      const uint32_t fp_meth_raw_mean = fp_meth_cycles / ROUNDS;
      const uint32_t fp_net_meth_mean = fp_meth_cycles > fp_base_meth_cycles
                                            ? (fp_meth_cycles - fp_base_meth_cycles) / ROUNDS
                                            : 0;
      const uint32_t fp_base_desc_mean = fp_base_desc_cycles / ROUNDS;
      const uint32_t fp_desc_raw_mean = fp_desc_cycles / ROUNDS;
      const uint32_t fp_net_desc_mean = fp_desc_cycles > fp_base_desc_cycles
                                            ? (fp_desc_cycles - fp_base_desc_cycles) / ROUNDS
                                            : 0;

      BOARD::diag_printf(
          "[%s] %-24s fpca=%lu net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
          tag, "U->U method call (1 hop)", (unsigned long)want_fpca,
          (unsigned long)fp_net_meth_mean, (unsigned long)fp_meth_raw_mean,
          (unsigned long)fp_base_meth_mean);
      drain_diag_if_supported<BOARD>();
      BOARD::diag_printf(
          "[%s] %-24s fpca=%lu net mean %5lu cyc  [raw mean %lu, baseline mean %lu]\n",
          tag, "U->U desc call (1 hop)", (unsigned long)want_fpca,
          (unsigned long)fp_net_desc_mean, (unsigned long)fp_desc_raw_mean,
          (unsigned long)fp_base_desc_mean);
      drain_diag_if_supported<BOARD>();
      if (sram) {
        // flash を取っていないことの読み方: access / hit / miss が 0 (または 2048 回のループに依らない
        // 小さな定数) で、systick が 0 (割込みハンドラが flash を取らなかった) なら、ループ中の命令は SRAM だけ。
        // XIP カウンタは両コア共有: もう一方のコアの flash アクセスも混ざる (その場合 access が正になる)。
        const char *const nm = want_fpca == 0 ? "fpca=0" : "fpca=1";
        char label[64];
        const char *const kinds[4] = {"U-U method SRAM baseline", "U-U method SRAM",
                                      "U-U desc SRAM baseline", "U-U desc SRAM"};
        for (unsigned k = 0; k < 4; ++k) {
          snprintf(label, sizeof(label), "%s %s", kinds[k], nm);
          xip_cost_report<BOARD>(label, xip_b[k], xip_a[k]);
          route_measure::report<BOARD>(rw + k, label);
        }
      }

      // record_fail は名前のポインタを保持するので、必ず文字列リテラルを渡す。
      const bool f0 = want_fpca == 0;
      const char *const n_counter =
          sram ? (f0 ? "u_cost [SRAM]: DWT cycle counter progressed and valid (fpca=0)"
                     : "u_cost [SRAM]: DWT cycle counter progressed and valid (fpca=1)")
               : (f0 ? "u_cost [FP]: DWT cycle counter progressed and valid (fpca=0)"
                     : "u_cost [FP]: DWT cycle counter progressed and valid (fpca=1)");
      const char *const n_readback =
          sram ? (f0 ? "u_cost [SRAM]: CONTROL.FPCA readback matched 0 (priv & user before/after)"
                     : "u_cost [SRAM]: CONTROL.FPCA readback matched 1 (priv & user before/after)")
               : (f0 ? "u_cost [FP]: CONTROL.FPCA readback matched 0 (priv & user before/after)"
                     : "u_cost [FP]: CONTROL.FPCA readback matched 1 (priv & user before/after)");
      const char *const n_meth =
          sram ? (f0 ? "u_cost [SRAM]: method call chain & error accumulation (fpca=0)"
                     : "u_cost [SRAM]: method call chain & error accumulation (fpca=1)")
               : (f0 ? "u_cost [FP]: method call chain & error accumulation (fpca=0)"
                     : "u_cost [FP]: method call chain & error accumulation (fpca=1)");
      const char *const n_desc =
          sram ? (f0 ? "u_cost [SRAM]: descriptor call chain & error accumulation (fpca=0)"
                     : "u_cost [SRAM]: descriptor call chain & error accumulation (fpca=1)")
               : (f0 ? "u_cost [FP]: descriptor call chain & error accumulation (fpca=0)"
                     : "u_cost [FP]: descriptor call chain & error accumulation (fpca=1)");

      const bool fp_counter_ok = counter_enabled && fp_base_meth_cycles > 0 &&
                                 fp_meth_cycles > fp_base_meth_cycles && fp_base_desc_cycles > 0 &&
                                 fp_desc_cycles > fp_base_desc_cycles;
      record_check(n_counter, fp_counter_ok, fp_counter_ok ? 1 : 0, 1);

      const bool fp_readback_ok = evaluate_u_cost_fp_invariants(fp_inv);
      record_check(n_readback, fp_readback_ok,
                   fp_readback_ok ? want_fpca : (want_fpca ^ 1u), want_fpca);

      u_cost_eval_input_t fp_meth_eval{
          .counter_enabled = counter_enabled,
          .base_cycles = fp_base_meth_cycles,
          .measure_cycles = fp_meth_cycles,
          .final_chain_value = meth_final,
          .accumulated_error = meth_accum_err,
          .verify_value = meth_check_val,
          .verify_error = meth_check_err,
          .verify_outer_error = static_cast<uint32_t>(fp_meth_check_res.error),
          .verify_outer_value = static_cast<uint32_t>(fp_meth_check_res.value),
          .desc_create_error = desc_create_inner_error,
          .desc_create_outer_error = static_cast<uint32_t>(desc_create_res.error),
          .expected_rounds = ROUNDS,
          .outer_error = static_cast<uint32_t>(fp_meth_res.error),
          .outer_value = static_cast<uint32_t>(fp_meth_res.value),
          .executed_rounds = meth_rounds,
          .baseline_outer_error = static_cast<uint32_t>(fp_base_meth_res.error),
          .baseline_outer_value = static_cast<uint32_t>(fp_base_meth_res.value),
          .baseline_executed_rounds = meth_base_rounds,
          .warmup_outer_error = static_cast<uint32_t>(fp_warm_meth_res.error),
          .warmup_rounds = static_cast<uint32_t>(fp_warm_meth_res.value),
      };
      record_check(n_meth,
                   evaluate_u_cost_invariants(fp_meth_eval), meth_final, ROUNDS);

      u_cost_eval_input_t fp_desc_eval{
          .counter_enabled = counter_enabled,
          .base_cycles = fp_base_desc_cycles,
          .measure_cycles = fp_desc_cycles,
          .final_chain_value = desc_final,
          .accumulated_error = desc_accum_err,
          .verify_value = desc_check_val,
          .verify_error = desc_check_err,
          .verify_outer_error = static_cast<uint32_t>(fp_desc_check_res.error),
          .verify_outer_value = static_cast<uint32_t>(fp_desc_check_res.value),
          .desc_create_error = desc_create_inner_error,
          .desc_create_outer_error = static_cast<uint32_t>(desc_create_res.error),
          .expected_rounds = ROUNDS,
          .outer_error = static_cast<uint32_t>(fp_desc_res.error),
          .outer_value = static_cast<uint32_t>(fp_desc_res.value),
          .executed_rounds = desc_rounds,
          .baseline_outer_error = static_cast<uint32_t>(fp_base_desc_res.error),
          .baseline_outer_value = static_cast<uint32_t>(fp_base_desc_res.value),
          .baseline_executed_rounds = desc_base_rounds,
          .warmup_outer_error = static_cast<uint32_t>(fp_warm_desc_res.error),
          .warmup_rounds = static_cast<uint32_t>(fp_warm_desc_res.value),
      };
      record_check(n_desc,
                   evaluate_u_cost_invariants(fp_desc_eval), desc_final, ROUNDS);
    };

    uint32_t default_control = 0;
#if defined(__ARM_ARCH_8M_MAIN__)
    asm volatile("mrs %0, control" : "=r"(default_control));
#endif
    const uint32_t default_fpca = (default_control >> 2) & 1u;
    BOARD::diag_printf("[COST-FP] default CONTROL=0x%08lx (fpca=%lu); [COST-CORRECTED] ran with this caller state\n",
                       (unsigned long)default_control, (unsigned long)default_fpca);
    drain_diag_if_supported<BOARD>();

    shizuku_rp2350_u_cost_stage = 0xC05200u;
    run_fp_condition(0, 20);
    shizuku_rp2350_u_cost_stage = 0xC05210u;
    run_fp_condition(1, 30);
    set_boot_fpca(default_fpca);

    // =======================================================================
    // [COST-SRAM]: 計測ループ中に U が flash から 1 命令も取らない状態の U→U 往復。
    //   (1) P / C は専用の SRAM stub (1a で窓の中へ複製した call_entry / return_stub) を使う。
    //   (2) 計測の間だけ region 0 (全 U 共通の flash 実行窓) を外し、U が flash を実行/読出しした
    //       ら MemManage になるようにする = 「SRAM だけ」をハードウェアに強制させる。
    //   (3) 区間ごとに XIP カウンタ ([XIP]) と例外カウンタ (systick 等) を読む。
    // 登録は既存の計測がすべて済んだ後なので、[COST-CORRECTED] / [COST-FP] の値は従来と同じ stub で測れている。
    // =======================================================================
    if constexpr (requires { ARCH::register_object_stubs(0u, nullptr); ARCH::object_call_entry(0u); }) {
      shizuku_rp2350_u_cost_stage = 0xC05300u;
      const bool registered = ARCH::register_object_stubs(OBJECT_U_COST_P, stub_image_p) &&
                              ARCH::register_object_stubs(OBJECT_U_COST_C, stub_image_c);
      const uintptr_t ce_p = ARCH::object_call_entry(OBJECT_U_COST_P);
      const uintptr_t ce_c = ARCH::object_call_entry(OBJECT_U_COST_C);
      const bool stubs_in_window = registered && ce_p != ce_c &&
                                   u_cost_sram::contains(code_window, u_cost_sram::code_address(ce_p)) &&
                                   u_cost_sram::contains(code_window, u_cost_sram::code_address(ce_c));
      BOARD::diag_printf("[COST-SRAM] stubs p_call_entry=%08lx c_call_entry=%08lx flash_call_entry=%08lx "
                         "in_window=%u\n",
                         (unsigned long)ce_p, (unsigned long)ce_c,
                         (unsigned long)reinterpret_cast<uintptr_t>(&shizuku_armv8m_call_entry),
                         (unsigned)stubs_in_window);
      drain_diag_if_supported<BOARD>();
      record_check("u_cost [SRAM]: per-object stubs registered inside the U code window",
                   stubs_in_window, stubs_in_window ? 1 : 0, 1);
      if (stubs_in_window) {
        {
          u_cost_sram::scoped_region_off<ARCH, decltype(sync_mpu)> flash_exec_off(ARCH::REGION_FLASH, sync_mpu);
          BOARD::diag_printf("[COST-SRAM] region0 (flash execute window) disabled=%u during measurement\n",
                             (unsigned)flash_exec_off.active());
          drain_diag_if_supported<BOARD>();
          record_check("u_cost [SRAM]: flash execute window (region 0) disabled during measurement",
                       flash_exec_off.active(), flash_exec_off.active() ? 1 : 0, 1);
          shizuku_rp2350_u_cost_stage = 0xC05310u;
          run_fp_condition(0, 20, true);
          shizuku_rp2350_u_cost_stage = 0xC05320u;
          run_fp_condition(1, 30, true);
          set_boot_fpca(default_fpca);
        }  // region 0 を戻す (以後の flash 実行は元どおり)
        ARCH::uninstall_object_stubs(OBJECT_U_COST_P);
        ARCH::uninstall_object_stubs(OBJECT_U_COST_C);
      }
    }

#if defined(__ARM_ARCH_8M_MAIN__) && defined(SHIZUKU_RP2350_IPC_COMPARE)
#if defined(SHIZUKU_RP2350_IPC_MTIME)
    auto &mtime_ctrl = *reinterpret_cast<volatile uint32_t *>(0xd00001a4u);
    const uint32_t saved_mtime_ctrl = mtime_ctrl;
    constexpr uintptr_t mtime_window_begin = 0xd00001a0u;
    constexpr uintptr_t mtime_window_end = 0xd00001bfu;
    uint32_t saved_sio_rbar, saved_sio_rlar;
    ARCH::region_get(7, saved_sio_rbar, saved_sio_rlar);
    bool mtime_window_available = (saved_sio_rlar & 1u) == 0;
    for (uint32_t i = 0; i < 7; ++i) {
      uint32_t rbar, rlar;
      ARCH::region_get(i, rbar, rlar);
      if ((rlar & 1u) && (rbar & ~31u) <= mtime_window_end &&
          ((rlar & ~31u) | 31u) >= mtime_window_begin)
        mtime_window_available = false;
    }
    BOARD::diag_printf("[IPC-CLOCK] configuring MTIME before opening the MPU window\n");
    drain_diag_if_supported<BOARD>();
    // MTIME_CTRL shares the 32-byte MPU granule with MTIME. AP=RO_ALL
    // blocks even privileged writes, so configure before installing it.
    if (mtime_window_available)
      mtime_ctrl = saved_mtime_ctrl | 3u;
    asm volatile("dsb\nisb" ::: "memory");
    const uint32_t ctrl_readback = mtime_ctrl;
    bool mtime_ok = mtime_window_available && (ctrl_readback & 3u) == 3u;
    for (uint32_t n : {128u, 1024u, 8192u}) {
      const uint32_t m0 = ipc_mtime();
      const uint32_t d0 = cycles_now<ARCH>();
      asm volatile("1: subs %0, %0, #1\nbne 1b" : "+r"(n) :: "cc", "memory");
      const uint32_t d1 = cycles_now<ARCH>();
      const uint32_t m1 = ipc_mtime();
      const int32_t offset = int32_t((m1 - m0) - (d1 - d0));
      mtime_ok &= m1 != m0 && offset >= 0 && offset <= 64;
      BOARD::diag_printf("[IPC-CLOCK] ctrl_old=%08lx ctrl=%08lx mtime=%lu dwt=%lu offset=%ld swlocks=%u\n",
          (unsigned long)saved_mtime_ctrl, (unsigned long)ctrl_readback,
          (unsigned long)(m1-m0), (unsigned long)(d1-d0), (long)offset, unsigned(PICO_USE_SW_SPIN_LOCKS));
      drain_diag_if_supported<BOARD>();
    }
    if (mtime_ok) {
      ARCH::region_set(7, mtime_window_begin, mtime_window_end, ARCH::ACCESS_RO_ALL, true, 2);
      asm volatile("dsb\nisb" ::: "memory");
      BOARD::diag_printf("[IPC-CLOCK-U] testing the read-only window\n");
      drain_diag_if_supported<BOARD>();
    }
    const bool mtime_probe_enabled = mtime_ok;
    shared[63] = 0;
    const auto faults_before_mtime = kernel_instance.faults().count;
    if (mtime_probe_enabled) {
      const auto mtime_probe =
          ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), OBJECT_U_COST_P, 1, 92);
      for (unsigned guard = 0; guard < 200 && shared[63] == 0 &&
           kernel_instance.faults().count == faults_before_mtime; ++guard)
        ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD));
      mtime_ok = mtime_probe.error == 0 && shared[63] == 0x4d54494du &&
                 (shared[52] & 1u) != 0 && shared[51] != shared[50] &&
                 kernel_instance.faults().count == faults_before_mtime;
    }
    BOARD::diag_printf("[IPC-CLOCK-U] ok=%u ctrl=%08lx a=%lu b=%lu faults=%lu\n", unsigned(mtime_ok),
        (unsigned long)shared[52], (unsigned long)shared[50], (unsigned long)shared[51],
        (unsigned long)(kernel_instance.faults().count - faults_before_mtime));
    drain_diag_if_supported<BOARD>();
    record_check("IPC MTIME fullspeed 1:1 and Secure U read", mtime_ok, mtime_ok, 1);
    // A denied U read faults only the spawned probe thread. Never retry it in
    // the boot thread; the existing outer-window measurements remain available.
    if (mtime_ok) {
#endif
    // These IDs are used only by the RISC-V benchmark in call_cost.cpp. On
    // ARM they give the symmetric P/U 4-way matrix distinct parent relationships.
    constexpr uintptr_t P_CALLER = object_id::cost_driver;
    constexpr uintptr_t P_P_LEAF = object_id::cost_dleaf;
    constexpr uintptr_t P_U_LEAF = object_id::cost_dnest;
    constexpr uintptr_t U_P_LEAF = object_id::cost_dinner;

    const auto create_p_caller = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CREATE_OBJECT), P_CALLER,
        reinterpret_cast<uintptr_t>(&u_cost_parent_worker), 0);

    shared[54] = P_P_LEAF;
    shared[57] = 0;
    const auto create_pp_child = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), P_CALLER, 0, 19);
    const uint32_t desc_pp = shared[58];

    shared[54] = P_U_LEAF;
    shared[57] = OBJECT_UNPRIVILEGED;
    const auto create_pu_child = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), P_CALLER, 0, 19);
    const uint32_t desc_pu = shared[58];
    if constexpr (requires { ARCH::set_object_bounds(0, 0, 0, 0, 0); }) {
      ARCH::set_object_bounds(
          P_U_LEAF,
          reinterpret_cast<uintptr_t>(u_cost_c_data_pool),
          reinterpret_cast<uintptr_t>(u_cost_c_data_pool) + sizeof(u_cost_c_data_pool),
          0, 0);
    }

    shared[54] = U_P_LEAF;
    shared[57] = 0;
    const auto create_up_child = ARCH::syscall(
        static_cast<uintptr_t>(object_api::CALL_METHOD), OBJECT_U_COST_P, 0, 19);
    const uint32_t desc_up = shared[58];
    const uint32_t desc_uu = shared[2];

    const bool objects_ok =
        create_p_caller.error == 0 &&
        create_pp_child.error == 0 && create_pp_child.value == 0 &&
        create_pu_child.error == 0 && create_pu_child.value == 0 &&
        create_up_child.error == 0 && create_up_child.value == 0;
    record_check("IPC compare: symmetric targets and descriptors created", objects_ok, objects_ok, 1);

    if (objects_ok) {
      struct route_spec {
        const char *tag;
        uintptr_t caller;
        uintptr_t callee;
        uint32_t desc;
        uint32_t fpca;
        bool priv_caller;
        bool use_desc;
        const char *val_check;
        const char *probe_check;
      };
      const route_spec routes[] = {
          {"P-P_m4_fp0",  P_CALLER,        P_P_LEAF,        0,       0, true,  false, "IPC compare P-P m4 fpca=0 ok",  "IPC breakdown P-P m4 fpca=0 1024 pairs"},
          {"P-U_m4_fp0",  P_CALLER,        P_U_LEAF,        0,       0, true,  false, "IPC compare P-U m4 fpca=0 ok",  "IPC breakdown P-U m4 fpca=0 1024 pairs"},
          {"U-P_m4_fp0",  OBJECT_U_COST_P, U_P_LEAF,        0,       0, false, false, "IPC compare U-P m4 fpca=0 ok",  "IPC breakdown U-P m4 fpca=0 1024 pairs"},
          {"U-U_m4_fp0",  OBJECT_U_COST_P, OBJECT_U_COST_C, 0,       0, false, false, "IPC compare U-U m4 fpca=0 ok",  "IPC breakdown U-U m4 fpca=0 1024 pairs"},
          {"P-P_d33_fp0", P_CALLER,        P_P_LEAF,        desc_pp, 0, true,  true,  "IPC compare P-P d33 fpca=0 ok", "IPC breakdown P-P d33 fpca=0 1024 pairs"},
          {"P-U_d33_fp0", P_CALLER,        P_U_LEAF,        desc_pu, 0, true,  true,  "IPC compare P-U d33 fpca=0 ok", "IPC breakdown P-U d33 fpca=0 1024 pairs"},
          {"U-P_d33_fp0", OBJECT_U_COST_P, U_P_LEAF,        desc_up, 0, false, true,  "IPC compare U-P d33 fpca=0 ok", "IPC breakdown U-P d33 fpca=0 1024 pairs"},
          {"U-U_d33_fp0", OBJECT_U_COST_P, OBJECT_U_COST_C, desc_uu, 0, false, true,  "IPC compare U-U d33 fpca=0 ok", "IPC breakdown U-U d33 fpca=0 1024 pairs"},
          {"P-P_m4_fp1",  P_CALLER,        P_P_LEAF,        0,       1, true,  false, "IPC compare P-P m4 fpca=1 ok",  "IPC breakdown P-P m4 fpca=1 1024 pairs"},
          {"U-U_m4_fp1",  OBJECT_U_COST_P, OBJECT_U_COST_C, 0,       1, false, false, "IPC compare U-U m4 fpca=1 ok",  "IPC breakdown U-U m4 fpca=1 1024 pairs"},
      };

      auto ctrl_matches = [](uint32_t c, bool want_priv, uint32_t want_fpca) {
        return ((c & 1u) == (want_priv ? 0u : 1u)) && (((c >> 2) & 1u) == want_fpca);
      };

      for (const auto &r : routes) {
        if (r.fpca != 0 || r.callee == P_U_LEAF) continue;
        set_boot_fpca(r.fpca);
        shared[54] = r.callee;
        shared[62] = r.desc;
        shared[61] = 32;
        (void)ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), r.caller, 0, r.use_desc ? 8 : 7);

        set_boot_fpca(r.fpca);
        shared[54] = r.callee;
        shared[62] = r.desc;
        shared[61] = ROUNDS;
        const uint32_t tb0 = cycles_now<ARCH>();
        const auto res_base = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), r.caller, 0, 9);
        const uint32_t tb1 = cycles_now<ARCH>();
        const uint32_t base_cyc = tb1 - tb0;
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        ipc_compare_empty = {};
        for (uint32_t i = 0; i < ROUNDS; ++i)
          ipc_breakdown::add(ipc_compare_empty, shared[64 + i]);
        const auto mtime_empty_med = ipc_breakdown::median(ipc_compare_empty);
#endif
        const bool base_ok = res_base.error == 0 && res_base.value == ROUNDS &&
                             shared[55] == 0 && shared[56] == 0 &&
                             ctrl_matches(shared[59], r.priv_caller, r.fpca) &&
                             ctrl_matches(shared[60], r.priv_caller, r.fpca);

        set_boot_fpca(r.fpca);
        shared[54] = r.callee;
        shared[62] = r.desc;
        shared[61] = ROUNDS;
        const auto call_worker = [&] {
          return ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                               r.caller, 0, r.use_desc ? 8 : 7);
        };
        const auto valid_worker = [&](const auto &result) {
          return result.error == 0 && result.value == ROUNDS && shared[55] == 0 && shared[56] == 0 &&
                 ctrl_matches(shared[59], r.priv_caller, r.fpca) &&
                 ctrl_matches(shared[60], r.priv_caller, r.fpca);
        };
        const uint32_t plain_start = cycles_now<ARCH>();
        const auto plain_result = call_worker();
        const uint32_t plain_cycles = cycles_now<ARCH>() - plain_start;
        const bool plain_ok = valid_worker(plain_result);
#if defined(SHIZUKU_RP2350_IPC_BREAKDOWN)
        set_boot_fpca(r.fpca);
        shizuku_ipc_arm(r.caller, r.callee, r.use_desc ? 33u : 4u);
        shizuku_ipc_route_begin(r.caller, r.callee);
        const uint32_t tm0 = cycles_now<ARCH>();
        const auto res_meas = call_worker();
        const uint32_t tm1 = cycles_now<ARCH>();
        const bool instrumented_ok = valid_worker(res_meas);
        shizuku_ipc_disarm();
        shizuku_ipc_route_report(r.tag, "measurement");
        const uint32_t instrumented_cycles = tm1 - tm0;
        ipc_cdc_report::diag_printf("[IPC-INTRUSION] route=%s rounds=%lu disarmed=%lu armed=%lu delta=%ld ok=%u\n",
            r.tag, (unsigned long)ROUNDS, (unsigned long)plain_cycles, (unsigned long)instrumented_cycles,
            (long)(int64_t(instrumented_cycles) - plain_cycles), unsigned(plain_ok && instrumented_ok));
        drain_diag_if_supported<BOARD>();
        record_check("IPC instrumented worker completed", instrumented_ok, instrumented_ok, 1);
#endif
        const uint32_t meas_cyc = plain_cycles;
#if defined(SHIZUKU_RP2350_IPC_MTIME)
        ipc_compare_total = {};
        for (uint32_t i = 0; i < ROUNDS; ++i)
          ipc_breakdown::add(ipc_compare_total, shared[64 + i]);
        ipc_cdc_report::diag_printf("[IPC-PERCALL] route=%s clock=MTIME n=%lu\n", r.tag, (unsigned long)ROUNDS);
        drain_diag_if_supported<BOARD>();
        ipc_breakdown::report_histogram_simple<ipc_cdc_report>(r.tag, ipc_compare_total,
            mtime_empty_med.known, mtime_empty_med.lo);
        ipc_breakdown::report_histogram_simple<ipc_cdc_report>("MTIME empty", ipc_compare_empty, false, 0);
#endif
        const bool meas_ok = plain_ok;
        const uint32_t outer_net = meas_cyc > base_cyc ? (meas_cyc - base_cyc) / ROUNDS : 0;
        const uint32_t outer_raw = meas_cyc / ROUNDS;
        const uint32_t base_mean = base_cyc / ROUNDS;
        ipc_cdc_report::diag_printf(
            "[IPC-COMPARE] route=%s api=%u fpca=%lu priv=%u rounds=%lu base_cyc=%lu meas_cyc=%lu "
            "outer_net_mean=%lu outer_raw_mean=%lu base_mean=%lu ctrl_b=0x%08lx ctrl_a=0x%08lx ok=%u\n",
            r.tag, r.use_desc ? 33u : 4u, (unsigned long)r.fpca, r.priv_caller ? 1u : 0u,
            (unsigned long)ROUNDS, (unsigned long)base_cyc, (unsigned long)meas_cyc,
            (unsigned long)outer_net, (unsigned long)outer_raw, (unsigned long)base_mean,
            (unsigned long)shared[59], (unsigned long)shared[60],
            (unsigned)(base_ok && meas_ok));
        drain_diag_if_supported<BOARD>();
        record_check(r.val_check, base_ok && meas_ok, base_ok && meas_ok, 1);
#if defined(SHIZUKU_RP2350_IPC_BREAKDOWN)
        const bool probe_ok = shizuku_ipc_report(r.tag);
        record_check(r.probe_check, probe_ok, probe_ok, 1);
#endif
#if !defined(SHIZUKU_RP2350_IPC_MTIME)
        if (r.priv_caller) {
          const auto sample_worker = [&](uintptr_t command) {
            set_boot_fpca(r.fpca);
            ipc_dwt_samples = {};
            const auto result = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                              r.caller, 0, command);
            return result.error == 0 && result.value == ipc_breakdown::capacity &&
                   shared[56] == 0 && ipc_dwt_samples.count == ipc_breakdown::capacity;
          };
          const bool empty_ok = sample_worker(95);
          const auto empty = ipc_breakdown::median(ipc_dwt_samples);
          const bool samples_ok = sample_worker(r.use_desc ? 94 : 93);
          ipc_cdc_report::diag_printf("[IPC-PERCALL] route=%s clock=DWT n=%lu ok=%u\n",
              r.tag, (unsigned long)ipc_dwt_samples.count, unsigned(empty_ok && samples_ok));
          ipc_breakdown::report_histogram_simple<ipc_cdc_report>(r.tag, ipc_dwt_samples,
              empty_ok && empty.known, empty.lo);
          record_check("IPC privileged per-call samples complete", empty_ok && samples_ok,
                       ipc_dwt_samples.count, ipc_breakdown::capacity);
        }
#endif
      }
      set_boot_fpca(default_fpca);
    }
#if defined(SHIZUKU_RP2350_IPC_MTIME)
    }
    if (mtime_probe_enabled) {
      ARCH::region_restore(7, saved_sio_rbar, saved_sio_rlar);
      asm volatile("dsb\nisb" ::: "memory");
    }
    if (mtime_window_available) {
      mtime_ctrl = saved_mtime_ctrl;
      asm volatile("dsb\nisb" ::: "memory");
    }
#endif
#endif
    shizuku_rp2350_u_cost_stage = 0xC050FFu;
  }
#endif
}

} // namespace shizuku::selftest
