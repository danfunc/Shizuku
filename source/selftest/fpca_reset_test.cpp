// FPU を使い終わったスレッドが FPCA=0 (未使用) に戻ること (ARMv8-M, FPU あり)。
// 判定はすべて、そのスレッドが実際に読んだ CONTROL.FPCA と s0-s31 で行う。
//
// ★FP の asm は s レジスタを clobber に書かない。書くとコンパイラが prologue で vpush し、
//   確かめたい FPCA=0 の状態が崩れる。これらの関数の呼び手は FP の値を持たない (softfp)。
#include <cstdint>
#include "shizuku/kernel.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/selftest.hpp"
#include "shizuku/armv8m_abi.hpp"
#include "shizuku/method_entry.hpp"

#if defined(__ARM_ARCH_8M_MAIN__) && defined(__ARM_FP)

namespace {

// caller の窓: [0]=子の ID, [1]=失敗ビット, [2]=繰返し回数, [3]=汚し役の停止合図, [4]=入口, [8..]=作業。
alignas(32) uint32_t fpr_caller_data[64];
alignas(32) uint32_t fpr_callee_data[32];

constexpr uint32_t STRESS_ROUNDS = 2000;

// 失敗ビット
constexpr uint32_t FAIL_A = 1u << 0;      // FP を使い終えた caller が呼出し後も FPCA=1
constexpr uint32_t FAIL_B = 1u << 1;      // FPCA=0 の caller が汚れた値を見る / FPCA=1 になる
constexpr uint32_t FAIL_C = 1u << 2;      // callee の入口が FPCA=1 か s0-s31 が非 0
constexpr uint32_t FAIL_D = 1u << 3;      // 生かした s16-s31 が壊れた
constexpr uint32_t FAIL_D_ZERO = 1u << 4; // s16-s31 が全部 0 の caller が呼出し後に 0 でないか FPCA=1
constexpr uint32_t FAIL_NEST = 1u << 5;   // 入れ子の呼出し
constexpr uint32_t FAIL_F = 1u << 6;      // float / double の戻り値
constexpr uint32_t FAIL_F_KEEP = 1u << 7; // float / double の戻りをまたぐ s16-s31
constexpr uint32_t FAIL_CALL = 1u << 8;   // 呼出し自体の失敗

// callee の命令
constexpr uintptr_t CMD_DIRTY = 1, CMD_PLAIN = 2, CMD_NEST = 3, CMD_EXPORT = 4;
// caller の命令
constexpr uintptr_t CMD_SETUP = 0, CMD_CHECK = 1, CMD_STRESS = 2, CMD_DIRTIER = 3, CMD_NESTED = 4;

[[gnu::always_inline]] inline uint32_t read_control() {
  uint32_t control;
  asm volatile("mrs %0, control" : "=r"(control));
  return control;
}
[[gnu::always_inline]] inline bool fpca() { return (read_control() & 4u) != 0; }
[[gnu::always_inline]] inline void load_all(const uint32_t (&v)[32]) {
  asm volatile("vldmia %0, {s0-s31}" : : "r"(v) : "memory");
}
[[gnu::always_inline]] inline void store_all(uint32_t (&v)[32]) {
  asm volatile("vstmia %0, {s0-s31}" : : "r"(v) : "memory");
}
[[gnu::always_inline]] inline void load_upper(const uint32_t (&v)[16]) {
  asm volatile("vldmia %0, {s16-s31}" : : "r"(v) : "memory");
}
[[gnu::always_inline]] inline bool upper_equals(const uint32_t (&want)[16]) {
  uint32_t got[16];
  asm volatile("vstmia %0, {s16-s31}" : : "r"(got) : "memory");
  uint32_t diff = 0;
  for (unsigned i = 0; i < 16; ++i) diff |= got[i] ^ want[i];
  return diff == 0;
}
[[gnu::always_inline]] inline bool all_registers_zero() {
  uint32_t got[32];
  store_all(got);
  uint32_t any = 0;
  for (unsigned i = 0; i < 32; ++i) any |= got[i];
  return any == 0;
}
[[gnu::always_inline]] inline void dirty_all() {
  uint32_t v[32];
  for (unsigned i = 0; i < 32; ++i) v[i] = 0xcafe0000u + i;
  load_all(v);
}
// s16-s31 の型: 0=全部非 0, 1=s16 だけ, 2=s31 だけ, 3=s20 の -0.0 だけ, 4=全部 0。
inline void fill_pattern(uint32_t (&v)[16], unsigned kind) {
  for (unsigned i = 0; i < 16; ++i) v[i] = kind == 0 ? 0x3f800100u + i : 0u;
  if (kind == 1) v[0] = 1u;
  if (kind == 2) v[15] = 1u;
  if (kind == 3) v[4] = 0x80000000u;
}

float fpr_float_result(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  dirty_all(); // s16-s31 も汚して戻る (消すのはカーネル)
  return 1.5f;
}
double fpr_double_result(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  dirty_all();
  return 1.5;
}

uintptr_t fpr_callee_worker(uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t) {
  using shizuku::armv8m_abi::syscall;
  if (cmd == CMD_EXPORT) {
    const auto f = syscall(3, 1, shizuku::method_entry<shizuku::KERNEL::ARCH, &fpr_float_result>());
    const auto d = syscall(3, 2, shizuku::method_entry<shizuku::KERNEL::ARCH, &fpr_double_result>());
    return f.error | d.error;
  }
  if (cmd == CMD_PLAIN) return 0;
  // 入口の状態: CONTROL を FP 命令より前に読む。
  uint32_t bad = fpca() ? FAIL_C : 0u;
  if (!all_registers_zero()) bad |= FAIL_C;
  if (cmd == CMD_NEST) {
    uint32_t keep[16];
    fill_pattern(keep, 0);
    load_upper(keep);
    const auto r = syscall(4, shizuku::object_id::fpr_caller, 0, CMD_NESTED); // 親を呼び返す
    if (r.error != 0 || r.value != 0 || !upper_equals(keep)) bad |= FAIL_NEST;
  }
  dirty_all(); // 汚したまま戻る
  return bad;
}

// (a)-(d), (f) を 1 回。戻り値は失敗ビット。
uint32_t fpr_checks(uintptr_t child) {
  using shizuku::armv8m_abi::syscall;
  uint32_t bad = 0;
  const auto call = [&](uintptr_t cmd) __attribute__((always_inline)) {
    const auto r = syscall(4, child, 0, cmd);
    if (r.error != 0) bad |= FAIL_CALL;
    return static_cast<uint32_t>(r.value);
  };
  // (a) FP を使い終えた (s16-s31 は 0) caller は、次の呼出しの後 FPCA=0。
  uint32_t zero[16];
  fill_pattern(zero, 4);
  load_upper(zero);
  if (!fpca()) bad |= FAIL_A; // 前提: 使った
  (void)call(CMD_PLAIN);
  if (fpca()) bad |= FAIL_A;
  // (b) FPCA=0 の caller は、callee が s0-s31 を汚して戻っても FPCA=0 のまま、読む値は全部 0。
  if (fpca()) bad |= FAIL_B;
  bad |= call(CMD_DIRTY);
  if (fpca()) bad |= FAIL_B;
  if (!all_registers_zero()) bad |= FAIL_B;
  // (c) FPCA=1 の caller から呼ばれた callee は、入口で FPCA=0 かつ s0-s31 が 0。
  uint32_t canary[32];
  for (unsigned i = 0; i < 32; ++i) canary[i] = 0x3f800200u + i;
  load_all(canary);
  if (!fpca()) bad |= FAIL_C;
  bad |= call(CMD_DIRTY);
  // (d) 生かした s16-s31 は呼出し後も同じ (全部非 0 / 1 本だけ / -0.0 だけ)。
  for (unsigned kind = 0; kind < 4; ++kind) {
    uint32_t keep[16];
    fill_pattern(keep, kind);
    load_upper(keep);
    bad |= call(CMD_DIRTY);
    if (!upper_equals(keep)) bad |= FAIL_D;
  }
  // 全部 0 なら退避を省く: 呼出し後も 0 で、FPCA=0。
  load_upper(zero);
  bad |= call(CMD_DIRTY);
  if (fpca()) bad |= FAIL_D_ZERO;
  if (!upper_equals(zero)) bad |= FAIL_D_ZERO;
  // 入れ子。
  {
    uint32_t keep[16];
    fill_pattern(keep, 0);
    load_upper(keep);
    bad |= call(CMD_NEST);
    if (!upper_equals(keep)) bad |= FAIL_D;
  }
  // (f) float / double の戻り値。s16-s31 が 0 の caller と非 0 の caller の両方。
  for (unsigned kind = 0; kind <= 4; kind += 4) {
    for (uintptr_t method = 1; method <= 2; ++method) {
      uint32_t keep[16];
      fill_pattern(keep, kind);
      load_upper(keep);
      uint32_t seen[17];
      for (unsigned i = 0; i < 17; ++i) seen[i] = 0xffffffffu;
      const auto r = syscall<false, false, true>(4, child, method, 0,
                                                 reinterpret_cast<uintptr_t>(seen));
      if (r.error != 0) bad |= FAIL_CALL;
      const uint32_t s0 = method == 1 ? 0x3fc00000u : 0u;
      const uint32_t s1 = method == 1 ? 0u : 0x3ff80000u;
      if (seen[0] != s0 || seen[1] != s1) bad |= FAIL_F;
      for (unsigned i = 2; i < 16; ++i)
        if (seen[i] != 0) bad |= FAIL_F;
      if (!upper_equals(keep)) bad |= FAIL_F_KEEP;
    }
  }
  load_upper(zero);
  return bad;
}

uintptr_t fpr_caller_worker(uintptr_t cmd, uintptr_t, uintptr_t, uintptr_t) {
  using shizuku::armv8m_abi::syscall;
  volatile uint32_t *const data = fpr_caller_data;
  if (cmd == CMD_SETUP) {
    const auto created = syscall(1, data[0], data[4], 2);
    if (created.error != 0) return created.error;
    const auto exported = syscall(4, data[0], 0, CMD_EXPORT);
    return exported.error | exported.value;
  }
  if (cmd == CMD_NESTED) {
    uint32_t bad = fpca() ? FAIL_C : 0u;
    if (!all_registers_zero()) bad |= FAIL_C;
    dirty_all();
    return bad;
  }
  if (cmd == CMD_DIRTIER) {
    // FP を使ったまま回り続ける (期限切れの PendSV で切り替えられる)。
    dirty_all();
    while (data[3] == 0) dirty_all();
    return 0;
  }
  const uint32_t rounds = cmd == CMD_STRESS ? STRESS_ROUNDS : 1u;
  for (uint32_t i = 0; i < rounds; ++i) {
    data[1] |= fpr_checks(data[0]);
    data[2] = i + 1;
  }
  return 0;
}

} // namespace

namespace shizuku::selftest {
namespace {
using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;
void fpr_record(const char *name, bool ok, unsigned long got, unsigned long want) {
  if (ok) { ++passed; BOARD::diag_printf("[SELFTEST] PASS %s\n", name); }
  else { ++failed; record_fail(name, got, want);
    BOARD::diag_printf("[SELFTEST] FAIL %s: got %lu want %lu\n", name, got, want); }
}
} // namespace

void fpca_reset_test() {
  constexpr uintptr_t caller = object_id::fpr_caller;
  constexpr uintptr_t callee = object_id::fpr_callee;
  register_data_bounds<ARCH>(caller, reinterpret_cast<uintptr_t>(fpr_caller_data),
                             reinterpret_cast<uintptr_t>(fpr_caller_data) + sizeof(fpr_caller_data));
  register_data_bounds<ARCH>(callee, reinterpret_cast<uintptr_t>(fpr_callee_data),
                             reinterpret_cast<uintptr_t>(fpr_callee_data) + sizeof(fpr_callee_data));
  volatile uint32_t *const data = fpr_caller_data;
  for (unsigned i = 0; i < 64; ++i) data[i] = 0;
  data[0] = callee;
  data[4] = reinterpret_cast<uintptr_t>(&fpr_callee_worker);
  const auto created = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), caller,
                                     reinterpret_cast<uintptr_t>(&fpr_caller_worker),
                                     OBJECT_UNPRIVILEGED);
  if (created.error) BOARD::panic("fpca_reset_test: failed to create caller");
  const auto setup = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), caller, 0, CMD_SETUP);
  fpr_record("fpca setup", setup.error == 0 && setup.value == 0, setup.error | setup.value, 0);

  // 新しいスレッドは基本フレーム (FPCA=0) で始まる。
  const auto spawn = [=](uintptr_t command) -> uintptr_t {
    const auto spawned = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), caller, 0, command);
    if (spawned.error != 0 || spawned.value == 0) BOARD::panic("fpca_reset_test: spawn failed");
    return spawned.value;
  };
  const auto run = [](uintptr_t thread, uint32_t us) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR), thread,
                         us * BOARD::cycles_per_us());
  };
  const auto finished = [](const ARCH::syscall_result &r) {
    return r.error == 0 && r.value == (uintptr_t)grant_end::YIELDED;
  };

  const auto once = run(spawn(CMD_CHECK), 100000u);
  const uint32_t mask = data[1];
  const bool ran = finished(once) && data[2] == 1;
  fpr_record("fpca (a) used caller returns to FPCA=0", ran && !(mask & (FAIL_A | FAIL_CALL)), mask, 0);
  fpr_record("fpca (b) inactive caller sees zeros", ran && !(mask & FAIL_B), mask & FAIL_B, 0);
  fpr_record("fpca (c) callee entry FPCA=0 and zeros", ran && !(mask & FAIL_C), mask & FAIL_C, 0);
  fpr_record("fpca (d) live s16-s31 preserved", ran && !(mask & (FAIL_D | FAIL_D_ZERO | FAIL_NEST)),
             mask & (FAIL_D | FAIL_D_ZERO | FAIL_NEST), 0);
  fpr_record("fpca (f) float/double results", ran && !(mask & (FAIL_F | FAIL_F_KEEP)),
             mask & (FAIL_F | FAIL_F_KEEP), 0);

  // (e) s16-s31 に 0.0 を持つ FPCA=0 のスレッド (この特権スレッド) が、FP を使う別スレッドへの
  //     切替えをまたいでも 0.0 を読む。汚し役は期限切れで横取りされるので、切替えは PendSV。
  data[3] = 0;
  const uintptr_t dirtier = spawn(CMD_DIRTIER);
  uint32_t zero[16];
  fill_pattern(zero, 4);
  load_upper(zero);
  asm volatile("mrs r0, control\n bic r0, r0, #4\n msr control, r0\n isb\n" ::: "r0", "memory");
  const uint32_t before = read_control();
  const auto slice = run(dirtier, 200u);
  const uint32_t after = read_control();
  const bool zeros = upper_equals(zero);
  fpr_record("fpca (e) 0.0 survives a switch to an FP thread",
             slice.error == 0 && slice.value == (uintptr_t)grant_end::EXPIRED &&
             (before & 4u) == 0 && (after & 4u) == 0 && zeros,
             (before & 4u) | ((after & 4u) << 1) | (zeros ? 0u : 1u), 0);

  // (g) タイマ割込みと切替えを重ねて (a)-(d), (f) を繰り返す。
  data[1] = 0;
  data[2] = 0;
  const uintptr_t stress = spawn(CMD_STRESS);
  uint32_t expirations = 0;
  bool stressed = false;
  for (uint32_t i = 0; i < 2000000u; ++i) {
    const auto r = run(stress, 37u);
    if (r.error != 0) break;
    if (r.value == (uintptr_t)grant_end::YIELDED) { stressed = true; break; }
    ++expirations;
    if (run(dirtier, 11u).error != 0) break;
  }
  data[3] = 1;
  const bool dirtier_done = finished(run(dirtier, 100000u));
  fpr_record("fpca (g) repeated under expiry switches",
             stressed && dirtier_done && data[2] == STRESS_ROUNDS && data[1] == 0 && expirations > 10,
             data[1], 0);
}
} // namespace shizuku::selftest

#else
namespace shizuku::selftest {
void fpca_reset_test() {}
} // namespace shizuku::selftest
#endif
