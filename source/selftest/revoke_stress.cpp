// ===========================================================================
//  取消しの競合と、途中で来る締め切りの負荷試験 (RP2350、2 コア)。--config=revoke_stress
// ===========================================================================
//  目的は壊れる条件を探すこと。判定は緩めない。当たり回数 0 の項目は FAIL。
//  役者:
//    driver (core0, 起動 thread, 特権)  : 取消しを撃つ・期限を貸す・集計する
//    agent  (core1, 特権, OBJECT_AGENT) : 依頼された取消し・貸し出し・割込み禁止をする
//    caller C (非特権, 使い捨て)        : 呼び先 K の子。呼び続ける
//    callee K (非特権 / 特権, 差し替える): C の親。C.leaf を入れ子で呼べる
//  U の object は mail (data 窓) と貸与窓の buffer にしか触らない。
#if SHIZUKU_REVOKE_STRESS
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"
#include "shizuku/revoke_stress_retry.hpp"
#include "shizuku/selftest.hpp"
#include "hardware/structs/watchdog.h"
#include "hardware/watchdog.h"
#ifndef SHIZUKU_REVOKE_STRESS_MARKS
#define SHIZUKU_REVOKE_STRESS_MARKS 0
#endif
#if SHIZUKU_REVOKE_STRESS_MARKS
#include "shizuku/revoke_stress_marks.hpp"
#endif

#ifndef SHIZUKU_REVOKE_STRESS_SECONDS
#define SHIZUKU_REVOKE_STRESS_SECONDS 60
#endif
#ifndef SHIZUKU_REVOKE_STRESS_SEED
#define SHIZUKU_REVOKE_STRESS_SEED 1
#endif

namespace shizuku {
namespace selftest {
namespace {

using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;
using table = ARCH::bounds_table;

// ★番号は増やさない (製品・計測像の番号を動かさない)。この構成では他の selftest は走らない。
constexpr uintptr_t OBJECT_K = object_id::leaf;
constexpr uintptr_t OBJECT_C = object_id::nest;
constexpr uintptr_t OBJECT_Y = object_id::deep;   // 両コア同時取消しのもう 1 つの呼び先
constexpr uintptr_t OBJECT_AGENT = object_id::namer;
constexpr uintptr_t OBJECT_R = object_id::hog;    // 取消しを出して期限切れになる側
constexpr uintptr_t OBJECT_N = object_id::worker; // 入れ子の貸し出しの中間 B

constexpr uintptr_t FOREVER = 0xFFFFFFFFu;
constexpr uint32_t WAIT_US = 200'000;
constexpr uint32_t DESCRIPTOR_ROUNDS = 14; // 容量 16。REVOKED は再利用しない

// K.method0 の引数 / C.method0 の引数。下位 8 bit が命令、上位が値。
enum : uintptr_t { K_PLAIN = 0, K_SPIN, K_EXPORT, K_NEST, K_HOLD, K_MAKE, K_TOUCH, K_PERSIST };
enum : uintptr_t { C_RACE = 1, C_WINDOW, C_EXPIRY, C_NEST, C_BOTH, C_LEAF, C_RETURN, C_PERSIST, C_QUICK };

// 予期しないエラーが出た場所。名前の順は kSiteName と同じ。
enum : uint32_t {
  AT_RACE_CREATE, AT_RACE_WARMUP, AT_RACE_AFTER, AT_RACE_RESULT, AT_WINDOW_CALL, AT_NEST_INNER,
  AT_NEST_OUTER, AT_EXPIRY_CREATE, AT_EXPIRY_CALL, AT_RETURN_CALL, AT_MIDDLE_LEND, AT_SITES
};
const char *const kSiteName[AT_SITES] = {
    "race-create", "race-warmup", "race-after-revoke", "race-raced", "window-call", "nest-inner",
    "nest-outer", "expiry-create", "expiry-call", "return-call", "middle-lend"};
struct site_t {
  volatile uint32_t count, api, error, stage, kind, round;
};

// 取消しの種類
enum : uint32_t { REV_GRANT, REV_REPLACE, REV_EXPORT, REV_BOUNDS_SET, REV_BOUNDS_REVOKE, REV_KINDS };
const char *const kRevName[REV_KINDS] = {"GRANT_REGION", "OBJECT_REPLACE", "EXPORT_METHOD",
                                         "bounds_set", "bounds_revoke"};

// ---- U からも見える領域 -----------------------------------------------------
struct mail_t {
  // driver -> U
  volatile uint32_t go, fire, done, release, stop, mode, expect_fault;
  volatile uint32_t grant_sel;      // いま公開中の貸与先 (0 = gA, 1 = gB, 2 = 閉)
  volatile uint32_t data_sel;       // いま公開中の data 窓 (0 = x, 1 = y)
  volatile uint32_t expect_tag;     // 取消しが返った後に API 4 が返すべき tag
  volatile uint32_t revoked_gen;    // 止まっている間の取消しの世代
  volatile uint32_t delay_call, callee_spin, leaf_spin;
  // U -> driver
  volatile uint32_t armed, finished, phase, reading, ready, caller_done;
  volatile uint32_t result_error, issued_after_done, result_round;
  volatile uint32_t calls_ok, calls_stale, violation_after, violation_tag, unexpected, last_error;
  volatile uint32_t bad_value, bad_regs, bad_stack, bad_priv, bad_window, iterations;
  volatile uint32_t stale_expected, stale_seen, nest_expired, nest_loops;
  volatile uint32_t in_revoke, revokes, revoke_errors;
  volatile uint32_t stage, returns[2], nest_no_time;
  volatile uint32_t inflight;    // 呼んでいる最中の取消しの数 (revoking_t)
  volatile uint32_t after_calls; // 取消しが返った後に K が leaf を呼んだ回数
  // 呼び先に入った回数 / 成功して返った CALL の回数 / 実在する相手に返った BAD_OBJECT
  volatile uint32_t entered, succeeded, bad_object;
  revoke_stress_retry::stats_t retry;
  site_t site[AT_SITES]; // 場所ごとの最後の 1 件と回数
};
constexpr uint32_t WORDS = 8;
struct alignas(32) shared_t {
  mail_t mail;
  alignas(32) volatile uint32_t x[WORDS];
  alignas(32) volatile uint32_t y[WORDS];
  alignas(32) volatile uint32_t z[WORDS];
};
shared_t g_shared;
alignas(128) volatile uint32_t g_grant_a[WORDS];
alignas(128) volatile uint32_t g_grant_b[WORDS];

#define MAIL g_shared.mail

// ---- U / P 共通の小道具 ------------------------------------------------------
[[gnu::always_inline]] inline void spin(uint32_t n) {
  if (n) asm volatile("1: subs %0, #1\n bne 1b" : "+r"(n) :: "cc");
}
[[gnu::always_inline]] inline uint32_t control() {
  uint32_t v;
  asm volatile("mrs %0, control" : "=r"(v));
  return v;
}
// r4-r11 に型を入れて n 回空転し、崩れていないかを返す (0 = 無傷)。途中の切替えを跨ぐ。
[[gnu::noinline]] uint32_t registers_survive(uint32_t seed, uint32_t n) {
  register uint32_t r0 asm("r0") = seed;
  register uint32_t r1 asm("r1") = n;
  register uint32_t r2 asm("r2") = 0;
  asm volatile("push {r4-r11}\n"
               "mov r4, r0\n add r5, r0, #1\n add r6, r0, #2\n add r7, r0, #3\n"
               "add r8, r0, #4\n add r9, r0, #5\n add r10, r0, #6\n add r11, r0, #7\n"
               "1: subs r1, r1, #1\n bne 1b\n"
               "subs r3, r4, r0\n orr r2, r2, r3\n"
               "sub r3, r5, r0\n eor r3, r3, #1\n orr r2, r2, r3\n"
               "sub r3, r6, r0\n eor r3, r3, #2\n orr r2, r2, r3\n"
               "sub r3, r7, r0\n eor r3, r3, #3\n orr r2, r2, r3\n"
               "sub r3, r8, r0\n eor r3, r3, #4\n orr r2, r2, r3\n"
               "sub r3, r9, r0\n eor r3, r3, #5\n orr r2, r2, r3\n"
               "sub r3, r10, r0\n eor r3, r3, #6\n orr r2, r2, r3\n"
               "sub r3, r11, r0\n eor r3, r3, #7\n orr r2, r2, r3\n"
               "pop {r4-r11}\n"
               : "+r"(r0), "+r"(r1), "+r"(r2) :: "r3", "cc", "memory");
  return r2;
}
[[gnu::always_inline]] inline auto sys(object_api number, uintptr_t a1 = 0, uintptr_t a2 = 0,
                                       uintptr_t a3 = 0) {
  return ARCH::syscall((uintptr_t)number, a1, a2, a3);
}
[[gnu::always_inline]] inline void bump(volatile uint32_t &word, uint32_t by = 1) {
  word = word + by;
}
// 両コアが同時に数え、合否が一致を見る数。
[[gnu::always_inline]] inline void count(volatile uint32_t &word) {
  __atomic_add_fetch(&word, 1u, __ATOMIC_SEQ_CST);
}
// CALL と記述子の作成。RETRY は呼び直し、呼び手には最後の結果だけを見せる。
constexpr uint32_t RETRY_LIMIT = 100'000; // 1 回 1 us 前後。行の書換えはこれよりずっと短い
[[gnu::always_inline]] inline auto sys_retry(object_api number, uintptr_t a1 = 0,
                                             uintptr_t a2 = 0, uintptr_t a3 = 0) {
  const auto r = revoke_stress_retry::call(MAIL.retry, RETRY_LIMIT,
                                           revoke_stress_retry::retry_code(),
                                           [&] { return sys(number, a1, a2, a3); });
  if (r.error == 0 && number != object_api::CREATE_METHOD_DESCRIPTOR) count(MAIL.succeeded);
  // この試験の呼び先はいつも実在するので、BAD_OBJECT は誤り。
  if (r.error == (uintptr_t)object_error::BAD_OBJECT) count(MAIL.bad_object);
  return r;
}
constexpr uint32_t pattern(uint32_t sel) { return sel == 0 ? 0xA5A50000u : 0x5A5A0000u; }

// 取消しの呼出しを囲む。両コアと非特権の呼び先が使うので atomic で数える。
struct revoking_t {
  [[gnu::always_inline]] revoking_t() { __atomic_add_fetch(&MAIL.inflight, 1u, __ATOMIC_SEQ_CST); }
  [[gnu::always_inline]] ~revoking_t() { __atomic_sub_fetch(&MAIL.inflight, 1u, __ATOMIC_SEQ_CST); }
};

[[gnu::always_inline]] inline void unexpected(uint32_t at, object_api api, uint32_t error,
                                              uint32_t round) {
  bump(MAIL.unexpected);
  MAIL.last_error = error;
  site_t &site = MAIL.site[at];
  bump(site.count);
  site.api = (uint32_t)api;
  site.error = error;
  site.stage = MAIL.stage;
  site.kind = MAIL.mode;
  site.round = round;
}

// 公開中の貸与窓を読む。窓が古ければここで fault する (= 検出)。
[[gnu::always_inline]] inline void touch_current_grant() {
  MAIL.reading = 1;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  const uint32_t sel = MAIL.grant_sel;
  if (sel < 2) {
    const volatile uint32_t *from = sel == 0 ? g_grant_a : g_grant_b;
    if (from[1] != pattern(sel) + 1u) bump(MAIL.bad_window);
  }
  MAIL.reading = 0;
}
[[gnu::always_inline]] inline void touch_current_data() {
  MAIL.reading = 1; // 読んでいる間は貸し手が窓を変えない
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  volatile uint32_t *to = MAIL.data_sel == 0 ? g_shared.x : g_shared.y;
  to[0] = to[0] + 1u;
  MAIL.reading = 0;
}

// ---- callee K -------------------------------------------------------------
uintptr_t caller_entry();
template <unsigned TAG>
uintptr_t callee(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  const uintptr_t command = arg & 0xFFu;
  const uint32_t value = (uint32_t)(arg >> 8);
  count(MAIL.entered); // RETRY を返した呼出しはここへ来ない
  if (command == K_EXPORT) {
    const revoking_t revoking;
    return sys(object_api::EXPORT_METHOD, 1, method_entry<ARCH, &callee<TAG>>()).error == 0 ? 0 : 1;
  }
  if (command == K_MAKE) {
    const revoking_t revoking;
    // P の作り手として caller C を作り直す (creator = K になる。以後 K を差し替えても親子は残る)。
    return sys(object_api::CREATE_OBJECT, OBJECT_C, caller_entry(),
               OBJECT_UNPRIVILEGED | (value ? OBJECT_REPLACE : 0)).error;
  }
  if (command == K_PLAIN) return 100u + TAG;
  if (command == K_TOUCH) { // K の貸与窓 (gA) が開いていることを読んで確かめる
    if (g_grant_a[1] != pattern(0) + 1u) bump(MAIL.bad_window);
    return 7u;
  }
  if (command == K_SPIN) {
    MAIL.phase = 2;
    const uint32_t user = control() & 1u;
    if (registers_survive(0x1000u + value, MAIL.callee_spin + 1u)) bump(MAIL.bad_regs);
    if ((control() & 1u) != user) bump(MAIL.bad_priv);
    volatile uint32_t *mine = g_shared.y;
    mine[1] = value;
    if (mine[1] != value) bump(MAIL.bad_window);
    MAIL.phase = 3;
    return value + 1u;
  }
  if (command == K_HOLD) { // driver が窓を変え終わるまで中に居る
    MAIL.phase = 2;
    MAIL.ready = value;
    for (uint32_t i = 0; MAIL.release != value && i < 4'000'000u; ++i) {
    }
    g_shared.y[1] = value;
    MAIL.phase = 3;
    return value + 1u;
  }
  if (command == K_PERSIST) {
    // 取消しの間も返った後も leaf を呼び続ける: 戻りで K の像を書き戻す回を取消しに重ねる。
    uint32_t after = 0;
    for (uint32_t i = 0; after < 32 && i < 200'000u && !MAIL.stop; ++i) {
      const bool returned = MAIL.done == value && MAIL.inflight == 0;
      const auto inner = sys_retry(object_api::CALL_METHOD, OBJECT_C, 0, C_QUICK);
      if (inner.error != 0)
        unexpected(AT_NEST_INNER, object_api::CALL_METHOD, inner.error, value);
      else if (returned)
        ++after;
    }
    bump(MAIL.after_calls, after);
    if (MAIL.done == value) touch_current_grant();
    return value + 1u;
  }
  if (command == K_NEST) { // 入口直後に入れ子で呼ぶ。戻ったら公開中の貸与窓を読む
    const auto inner = sys_retry(object_api::CALL_METHOD, OBJECT_C, 0, C_LEAF | ((uintptr_t)value << 8));
    if (inner.error != 0) unexpected(AT_NEST_INNER, object_api::CALL_METHOD, inner.error, value);
    if (MAIL.done == value) touch_current_grant();
    return value + 1u;
  }
  return 0;
}

// ---- caller C -------------------------------------------------------------
uintptr_t call_leaf(uintptr_t round) {
  MAIL.ready = (uint32_t)round;
  for (uint32_t i = 0; MAIL.done != round && i < 4'000'000u; ++i) {
  }
  return 0;
}

// 1 項目 1・2・3: 呼び続け、driver が取り消す。
void race_rounds(uint32_t first) {
  uint32_t desc = 0;
  bool have = false;
  for (uint32_t i = 0; i < DESCRIPTOR_ROUNDS; ++i) {
    const uint32_t round = first + i;
    for (uint32_t w = 0; MAIL.go != round; ++w)
      if (MAIL.stop || w > 40'000'000u) return;
    if (!have) {
      const auto made = sys_retry(object_api::CREATE_METHOD_DESCRIPTOR, OBJECT_K, 0);
      if (made.error != 0) {
        unexpected(AT_RACE_CREATE, object_api::CREATE_METHOD_DESCRIPTOR, made.error, round);
        return;
      }
      desc = made.value;
      have = true;
    }
    const bool by_descriptor = (round & 1u) != 0;
    const auto call = [&](uintptr_t arg) {
      return by_descriptor ? sys_retry(object_api::CALL_METHOD_DESCRIPTOR, desc, arg)
                           : sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, arg);
    };
    const object_api api =
        by_descriptor ? object_api::CALL_METHOD_DESCRIPTOR : object_api::CALL_METHOD;
    for (uint32_t w = 0; w < 4; ++w) {
      const auto r = call(K_PLAIN);
      if (r.error != 0) unexpected(AT_RACE_WARMUP, api, r.error, round);
    }
    MAIL.phase = 1;
    MAIL.armed = round;
    for (uint32_t w = 0; MAIL.fire != round; ++w)
      if (MAIL.stop || w > 40'000'000u) return;
    spin(MAIL.delay_call);
    const bool after = MAIL.done == round;
    const auto raced = call(K_SPIN | ((uintptr_t)round << 8));
    MAIL.phase = 4;
    MAIL.issued_after_done = after;
    MAIL.result_error = raced.error;
    MAIL.result_round = round;
    if (raced.error == 0 && raced.value != round + 1u) bump(MAIL.bad_value);
    for (uint32_t w = 0; MAIL.done != round; ++w) {
      if (MAIL.stop || w > 2'000'000u) return;
      (void)call(K_PLAIN);
    }
    const bool revokes_descriptor = MAIL.mode <= REV_EXPORT;
    for (uint32_t w = 0; w < 4; ++w) {
      const auto r = call(K_PLAIN);
      if (by_descriptor && revokes_descriptor) {
        if (r.error == 0) bump(MAIL.violation_after);
        else if (r.error == (uintptr_t)object_error::STALE_DESCRIPTOR) bump(MAIL.calls_stale);
        else unexpected(AT_RACE_AFTER, api, r.error, round);
      } else if (r.error != 0) {
        unexpected(AT_RACE_AFTER, api, r.error, round);
      } else {
        bump(MAIL.calls_ok);
        if (r.value != 100u + MAIL.expect_tag) bump(MAIL.violation_tag);
      }
    }
    touch_current_grant();
    touch_current_data();
    if (revokes_descriptor) have = false;
    MAIL.finished = round;
  }
}

// 項目 4: 呼び先の中に居る間に caller の窓が変わる。
void window_rounds(uint32_t first) {
  for (uint32_t i = 0; i < 64; ++i) {
    const uint32_t round = first + i;
    for (uint32_t w = 0; MAIL.go != round; ++w)
      if (MAIL.stop || w > 40'000'000u) return;
    touch_current_grant();
    touch_current_data();
    MAIL.phase = 1;
    const auto r = sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, K_HOLD | ((uintptr_t)round << 8));
    MAIL.phase = 4;
    if (r.error != 0) unexpected(AT_WINDOW_CALL, object_api::CALL_METHOD, r.error, round);
    else if (r.value != round + 1u) bump(MAIL.bad_value);
    if (MAIL.expect_fault) {
      // driver が貸与窓を閉じた回。読めたら取り消した窓が残っている。
      const uint32_t leaked = g_grant_a[1] + g_grant_b[1];
      (void)leaked;
      bump(MAIL.violation_after);
    }
    touch_current_grant();
    touch_current_data();
    MAIL.finished = round;
  }
  // 最後の回の後も user で待つ。ここで終わると driver は特権の agent に戻った後の影を比べる。
  for (uint32_t w = 0; !MAIL.stop && w <= 40'000'000u; ++w) {
  }
}

// K の入口直後の入れ子呼出しに貸与窓の取消しを当てる (C -> K -> C.leaf)。
void nest_rounds(uint32_t first, uintptr_t k_command) {
  for (uint32_t round = first; !MAIL.stop; ++round) {
    for (uint32_t w = 0; MAIL.go != round; ++w)
      if (MAIL.stop || w > 40'000'000u) return;
    spin(MAIL.delay_call);
    const auto r = sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, k_command | ((uintptr_t)round << 8));
    if (r.error != 0) unexpected(AT_NEST_OUTER, object_api::CALL_METHOD, r.error, round);
    else if (r.value != round + 1u) bump(MAIL.bad_value);
    for (uint32_t w = 0; MAIL.done != round; ++w)
      if (MAIL.stop || w > 4'000'000u) return;
    touch_current_grant();
    MAIL.finished = round;
  }
}

// 項目 5・6・8: 期限切れで何度も止められながら呼び続ける借り手。
void expiry_loop() {
  uint32_t desc = 0, desc_gen = ~0u, made = 0;
  for (uint32_t n = 0; !MAIL.stop; ++n) {
    uint32_t canary[16];
    for (uint32_t i = 0; i < 16; ++i) canary[i] = n * 31u + i;
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    while (desc_gen == ~0u) {
      const uint32_t gen = MAIL.revoked_gen;
      const auto d = sys_retry(object_api::CREATE_METHOD_DESCRIPTOR, OBJECT_K, 0);
      if (d.error != 0) {
        unexpected(AT_EXPIRY_CREATE, object_api::CREATE_METHOD_DESCRIPTOR, d.error, n);
        return;
      }
      desc = d.value;
      ++made;
      // 世代を読んでから作成が終わるまでに止められ取り消されると、新旧が判らない: 作り直す。
      if (gen == MAIL.revoked_gen || made >= 15) desc_gen = gen;
    }
    const uint32_t a = n ^ 0x11111111u, b = n * 3u, c = n * 5u, d = n * 7u, e = n + 9u, f = ~n;
    MAIL.phase = 1;
    const bool stale_due = desc_gen != MAIL.revoked_gen;
    const bool by_descriptor = (n & 1u) != 0 || stale_due;
    const uintptr_t arg = K_SPIN | ((uintptr_t)(n & 0xFFFFu) << 8);
    const auto r = by_descriptor ? sys_retry(object_api::CALL_METHOD_DESCRIPTOR, desc, arg)
                                 : sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, arg);
    MAIL.phase = 4;
    if (by_descriptor && stale_due) {
      bump(MAIL.stale_expected);
      if (r.error == (uintptr_t)object_error::STALE_DESCRIPTOR) bump(MAIL.stale_seen);
      else bump(MAIL.violation_after);
      desc_gen = ~0u; // 次で作り直す
    } else if (r.error == (uintptr_t)object_error::STALE_DESCRIPTOR &&
               desc_gen != MAIL.revoked_gen) {
      desc_gen = ~0u; // 発行の直前に取り消された
    } else if (r.error != 0) {
      unexpected(AT_EXPIRY_CALL,
                 by_descriptor ? object_api::CALL_METHOD_DESCRIPTOR : object_api::CALL_METHOD,
                 r.error, n);
    } else if (r.value != (n & 0xFFFFu) + 1u) {
      bump(MAIL.bad_value);
    }
    if (a != (n ^ 0x11111111u) || b != n * 3u || c != n * 5u || d != n * 7u || e != n + 9u ||
        f != ~n)
      bump(MAIL.bad_regs);
    if (registers_survive(n, 40)) bump(MAIL.bad_regs);
    if ((control() & 1u) == 0) bump(MAIL.bad_priv);
    touch_current_grant();
    touch_current_data();
    for (uint32_t i = 0; i < 16; ++i)
      if (canary[i] != n * 31u + i) bump(MAIL.bad_stack);
    bump(MAIL.iterations);
    if (made >= 12) break; // 記述子の容量: driver が C を作り直す
  }
}

// 貸与窓を持たない caller が、貸与窓を開いた呼び先を呼んで戻り続ける。
void return_rounds(uint32_t which) {
  while (!MAIL.stop) {
    const auto r = sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, K_TOUCH);
    if (r.error != 0) unexpected(AT_RETURN_CALL, object_api::CALL_METHOD, r.error, which);
    else if (r.value != 7u) bump(MAIL.bad_value);
    touch_current_data();
    bump(MAIL.returns[which & 1u]);
  }
}

uintptr_t caller(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  const uintptr_t command = arg & 0xFFu;
  const uint32_t value = (uint32_t)(arg >> 8);
  if (command == C_QUICK) {
    count(MAIL.entered);
    spin(MAIL.leaf_spin);
    return 0;
  }
  if (command == C_LEAF) {
    count(MAIL.entered);
    MAIL.phase = 2;
    spin(MAIL.leaf_spin);
    (void)call_leaf(value);
    return 0;
  }
  if (command == C_RACE) race_rounds(value);
  if (command == C_WINDOW) window_rounds(value);
  if (command == C_NEST) nest_rounds(value, K_NEST);
  if (command == C_PERSIST) nest_rounds(value, K_PERSIST);
  if (command == C_EXPIRY) expiry_loop();
  if (command == C_RETURN) return_rounds(value);
  MAIL.caller_done = 1;
  return 0;
}
uintptr_t caller_entry() { return method_entry<ARCH, &caller>(); }

// ---- agent (core1) --------------------------------------------------------
enum : uint32_t { A_NONE, A_LEND, A_MASK, A_REVOKE, A_EXIT };
struct agent_t {
  volatile uint32_t seq, done, op, a, b, result, error, alive, masked, lending, started;
} g_agent;

uint32_t revoke_target(uint32_t target, uint32_t kind, uint32_t i);

uintptr_t agent(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  g_agent.alive = 1;
  uint32_t seen = 0;
  for (;;) {
    if (g_agent.seq == seen) continue;
    seen = g_agent.seq;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    const uint32_t op = g_agent.op;
    if (op == A_LEND) {
      g_agent.lending = 1;
      const auto r = sys(object_api::RUN_FOR, g_agent.a, g_agent.b);
      g_agent.lending = 0;
      g_agent.error = r.error;
      g_agent.result = r.value;
    } else if (op == A_MASK) {
      asm volatile("cpsid i" ::: "memory");
      g_agent.masked = 1;
      const uint64_t from = BOARD::time_us();
      while (BOARD::time_us() - from < g_agent.a) {
      }
      g_agent.masked = 0;
      asm volatile("cpsie i" ::: "memory");
    } else if (op == A_REVOKE) {
      uint32_t errors = 0;
      g_agent.started = seen;
      for (uint32_t i = 0; i < g_agent.b; ++i)
        errors += revoke_target(g_agent.a, i % 3u == 2u ? REV_BOUNDS_SET : REV_GRANT, i);
      g_agent.result = errors;
    } else if (op == A_EXIT) {
      break;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_agent.done = seen;
  }
  g_agent.done = seen;
  return 0;
}

// ---- driver の道具 ----------------------------------------------------------
uint32_t g_random = SHIZUKU_REVOKE_STRESS_SEED ? SHIZUKU_REVOKE_STRESS_SEED : 1u;
uint32_t random_below(uint32_t n) {
  g_random ^= g_random << 13;
  g_random ^= g_random >> 17;
  g_random ^= g_random << 5;
  return n ? g_random % n : 0;
}
const char *g_stage = "setup";
uint32_t g_stage_id, g_round_now;
uint64_t g_printed_at;

// 失敗と集計は配列に残し、終了後に間を空けて繰り返し出す (診断は溢れると行を捨てる)。
constexpr uint32_t FAILS = 48;
struct fail_t {
  const char *name;
  unsigned long got, want;
  uint32_t stage, round;
} g_fails[FAILS];
uint32_t g_fail_count;
struct report_t {
  uint32_t per_kind[REV_KINDS], ok[REV_KINDS], stale[REV_KINDS], center[2][3];
  uint32_t at_pre, at_callee, at_after;
  uint32_t revoker_expired, revoker_in_revoke, revoker_revokes;
  uint32_t nested_expired, nested_at_callee, nested_orphans;
} g_report;

// 診断の行を吐き出させてから次を書く。
void pace() {
  BOARD::diag_drain();
  const uint64_t from = BOARD::time_us();
  while (BOARD::time_us() - from < 10'000) {
  }
}

// step は固まった / panic した場所の手がかり (scratch[3])。
void step(uint32_t n) { watchdog_hw->scratch[3] = n; }

// 固まったら watchdog で落ち、次の起動で「どこで」を出す。
void mark(uint32_t round) {
  g_round_now = round;
  watchdog_hw->scratch[1] = g_stage_id;
  watchdog_hw->scratch[2] = round;
  watchdog_update();
  const uint64_t now = BOARD::time_us();
  if (now - g_printed_at > 5'000'000) {
    g_printed_at = now;
    BOARD::diag_printf("[STRESS] stage=%s round=%lu\n", g_stage, (unsigned long)round);
  }
}
void stage(uint32_t id, const char *name) {
  g_stage_id = id;
  g_stage = name;
  g_printed_at = 0;
  MAIL.stage = id;
#if SHIZUKU_REVOKE_STRESS_MARKS
  // 遅延を入れる段: 1 = 呼出しと取消しの競走 (A・B・書き手)、5 と 12 = 貸与窓と再開 (B・書き手)。
  using namespace revoke_stress_marks;
  delay_points = id == 1               ? DELAY_CALL | DELAY_RESUME | DELAY_WRITER
                 : id == 5 || id == 12 ? DELAY_RESUME | DELAY_WRITER
                                       : 0u;
#endif
  step(0);
  mark(0);
}

void check(const char *name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    ++passed;
    BOARD::diag_printf("[SELFTEST] PASS %s (=%lu)\n", name, got);
  } else {
    ++failed;
    record_fail(name, got, want);
    if (g_fail_count < FAILS) g_fails[g_fail_count] = {name, got, want, g_stage_id, g_round_now};
    ++g_fail_count;
    BOARD::diag_printf("[SELFTEST] FAIL %s: got %lu want %lu (stage=%s round=%lu seed=%lu)\n", name,
                       got, want, g_stage, (unsigned long)g_round_now,
                       (unsigned long)SHIZUKU_REVOKE_STRESS_SEED);
  }
  pace();
}
void zero(const char *name, uint32_t got) { check(name, got == 0, got, 0); }
void hit(const char *name, uint32_t got) { check(name, got != 0, got, 1); }

bool await(const volatile uint32_t &word, uint32_t value) {
  const uint64_t start = BOARD::time_us();
  while (word != value) {
    if (BOARD::time_us() - start > WAIT_US) return false;
  }
  return true;
}

void post(uint32_t op, uint32_t a = 0, uint32_t b = 0) {
  g_agent.op = op;
  g_agent.a = a;
  g_agent.b = b;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  g_agent.seq = g_agent.seq + 1;
}
bool agent_idle() { return await(g_agent.done, g_agent.seq); }

object_bounds bounds_of(uintptr_t end) {
  object_bounds value{};
  value.data = {reinterpret_cast<uintptr_t>(&g_shared), end};
  return value;
}
uintptr_t end_mail() { return reinterpret_cast<uintptr_t>(&g_shared.x[0]); }
uintptr_t end_x() { return reinterpret_cast<uintptr_t>(&g_shared.y[0]); }
uintptr_t end_y() { return reinterpret_cast<uintptr_t>(&g_shared.z[0]); }
uintptr_t end_z() { return reinterpret_cast<uintptr_t>(&g_shared.z[0]) + sizeof(g_shared.z); }

uint32_t set_bounds(uintptr_t id, uintptr_t end) {
  const revoking_t revoking;
  // 同じ行をもう一方のコアが書いている間は BUSY (仕様)。やり直す。
  for (uint32_t i = 0; i < 100'000; ++i) {
    const auto r = table::set((uint32_t)id, bounds_of(end));
    if (r == bounds_error::OK) return 0;
    if (r != bounds_error::BUSY) return 1;
  }
  return 1;
}
uint32_t grant(uintptr_t id, uint32_t sel) {
  const revoking_t revoking;
  const uintptr_t base = sel == 0   ? reinterpret_cast<uintptr_t>(&g_grant_a[0])
                         : sel == 1 ? reinterpret_cast<uintptr_t>(&g_grant_b[0])
                                    : 0;
  // limit は内包ではなく排他的終端として張られる (grant_window_entry)。
  return sys(object_api::GRANT_REGION, id, base, base ? base + sizeof(g_grant_a) : 0).error ? 1 : 0;
}

uint32_t g_tag;
bool g_stopped_privileged;
uint32_t replace_callee(bool privileged) {
  const revoking_t revoking;
  const uintptr_t entry = g_tag ? method_entry<ARCH, &callee<1>>() : method_entry<ARCH, &callee<0>>();
  return sys(object_api::CREATE_OBJECT, OBJECT_K, entry,
             (privileged ? OBJECT_PRIVILEGED : OBJECT_UNPRIVILEGED) | OBJECT_REPLACE)
                 .error
             ? 1
             : 0;
}

bool revoke_bounds(uintptr_t id) {
  const revoking_t revoking;
  return table::revoke((uint32_t)id) == bounds_error::OK;
}
// 段の準備で作る (差し替える) object。差し替えは取消しなので数える。
void create_counted(uintptr_t id, uintptr_t entry, uintptr_t flags) {
  const revoking_t revoking;
  sys(object_api::CREATE_OBJECT, id, entry, flags | OBJECT_REPLACE);
}

uint32_t revoke_target(uint32_t target, uint32_t kind, uint32_t i) {
  if (kind == REV_BOUNDS_SET) return set_bounds(target, (i & 1u) ? end_x() : end_y());
  return grant(target, i & 1u);
}

// K を P の作り手にして C を作り直し、K を呼び先として作り直す。C の窓と affinity も張る。
bool prepare(bool callee_privileged) {
  static bool created = false;
  uint32_t errors = 0;
  step(20);
  errors += replace_callee(true);
  step(21);
  const auto made = sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, K_MAKE | ((created ? 1u : 0u) << 8));
  errors += made.error || made.value ? 1 : 0;
  created = true;
  step(22);
  errors += replace_callee(callee_privileged);
  step(23);
  errors += set_bounds(OBJECT_C, end_x());
  errors += set_bounds(OBJECT_K, end_y());
  errors += sys(object_api::SET_OBJECT_AFFINITY, OBJECT_C, 1u << 1).error ? 1 : 0;
  step(24);
  errors += grant(OBJECT_C, 0);
  errors += grant(OBJECT_K, 0);
  step(25);
  MAIL.grant_sel = 0;
  MAIL.data_sel = 0;
  MAIL.expect_tag = g_tag;
  MAIL.mode = REV_BOUNDS_SET;
  return errors == 0;
}

// 終了した thread の枠と stack は schedule() が回収する。driver は自分からは譲らないので、
// 段の区切りで 1 回譲る (走り残しがあればここで走り切る)。
void reclaim() { (void)sys(object_api::YIELD); }

// C を起こして agent に借り手として走らせる (fault しても agent に戻り、系は止まらない)。
uint32_t g_tid;
bool start_caller(uintptr_t command, uint32_t first) {
  MAIL.caller_done = 0;
  MAIL.go = MAIL.fire = MAIL.done = MAIL.release = MAIL.armed = MAIL.finished = MAIL.ready = 0;
  MAIL.stop = 0;
  MAIL.expect_fault = 0;
  step(30);
  if (!agent_idle()) return false;
  step(31);
  const auto spawned = sys(object_api::SPAWN, OBJECT_C, 0, command | ((uintptr_t)first << 8));
  if (spawned.error != 0) return false;
  g_tid = spawned.value;
  step(32);
  post(A_LEND, g_tid, FOREVER);
  return true;
}
// C が終わる (または死ぬ) のを待つ。true = 正常に終えた。
bool finish_caller() {
  MAIL.stop = 1;
  step(10);
  const bool back = agent_idle();
  step(11);
  reclaim();
  step(12);
  return back && MAIL.caller_done;
}

struct totals {
  uint32_t dead, setup, rounds;
} g_total;

// ---- 項目 1・2・3 (API 33 / API 4 と 5 種の取消し、U->U と U->P) ---------------
void race_stage(uint64_t until) {
  stage(1, "revoke-vs-call");
  auto &per_kind_ok = g_report.ok;
  auto &per_kind_stale = g_report.stale;
  auto &per_kind = g_report.per_kind;
  uint32_t &at_pre = g_report.at_pre, &at_callee = g_report.at_callee, &at_after = g_report.at_after;
  uint32_t revoke_errors = 0, round = 1, batch = 0;
  // 呼出しが通る / 拒まれる境目は、取消しの種類と呼び先の特権で大きく違うので別々に追う。
  constexpr uint32_t CENTER_MIN = 72, CENTER_MAX = 8000, CENTER_STEP = 16;
  for (auto &row : g_report.center)
    for (auto &c : row) c = 400;
  while (BOARD::time_us() < until) {
    const bool privileged = (batch / 2u) & 1u; // U->U と U->P
    const uint32_t kind = batch % REV_KINDS;
    ++batch;
    if (!prepare(privileged)) { ++g_total.setup; break; }
    if (!start_caller(C_RACE, round)) { ++g_total.setup; break; }
    for (uint32_t i = 0; i < DESCRIPTOR_ROUNDS; ++i, ++round) {
      mark(round);
      MAIL.mode = kind;
      // 3/4 は境目 (呼出しが通る / 拒まれる) の近く、1/4 は全域。1 単位 ≒ 3 cycle。
      uint32_t &center = g_report.center[privileged][kind <= REV_EXPORT ? kind : 0];
      const uint32_t delay = random_below(4) == 0 ? random_below(3000)
                                                  : center + random_below(128) - 64u;
      MAIL.delay_call = delay;
      MAIL.callee_spin = random_below(300);
      MAIL.go = round;
      if (!await(MAIL.armed, round)) break;
      MAIL.fire = round;
      spin(400 + random_below(4));
      const uint32_t phase = MAIL.phase;
      const uint32_t result_seen = MAIL.result_round == round;
      switch (kind) {
      case REV_GRANT: {
        const uint32_t next = MAIL.grant_sel ^ 1u;
        MAIL.grant_sel = 2; // 切替え中は読まない
        __atomic_thread_fence(__ATOMIC_SEQ_CST);
        (void)await(MAIL.reading, 0);
        // 競わせる記述子は K 宛。先に取り消さないと、C の貸し替えの猶予が丸ごと前に入る。
        revoke_errors += grant(OBJECT_K, next);
        revoke_errors += grant(OBJECT_C, next);
        MAIL.grant_sel = next;
        break;
      }
      case REV_REPLACE:
        g_tag ^= 1u;
        revoke_errors += replace_callee(privileged);
        MAIL.expect_tag = g_tag;
        break;
      case REV_EXPORT: {
        const auto r = sys_retry(object_api::CALL_METHOD, OBJECT_K, 0, K_EXPORT);
        revoke_errors += r.error || r.value ? 1 : 0;
        break;
      }
      case REV_BOUNDS_SET:
        // round の偶奇は記述子で呼ぶかどうか。範囲をそれで選ぶと組が固定するので乱数にする。
        revoke_errors += set_bounds(OBJECT_K, random_below(2) ? end_z() : end_y());
        break;
      case REV_BOUNDS_REVOKE:
        // 走っている U の窓を消すと正当に fault する。U->P の回は K (特権は窓を使わない)、
        // U->U の回は誰も走っていない Y を消して、面の切替えと猶予期間だけを C の呼出しに当てる。
        if (privileged) {
          revoke_errors += !revoke_bounds(OBJECT_K);
          revoke_errors += set_bounds(OBJECT_K, end_y());
        } else {
          revoke_errors += !revoke_bounds(OBJECT_Y);
        }
        break;
      }
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.done = round;
      if (!await(MAIL.finished, round)) break;
      ++per_kind[kind];
      if (result_seen || phase >= 4) ++at_after;
      else if (phase >= 2) ++at_callee;
      else ++at_pre;
      if ((round & 1u) && kind <= REV_EXPORT && !MAIL.issued_after_done) {
        if (MAIL.result_error == 0) {
          ++per_kind_ok[kind];
          if (kind <= REV_EXPORT) center = center < CENTER_MAX ? center + CENTER_STEP : center;
        } else if (MAIL.result_error == (uintptr_t)object_error::STALE_DESCRIPTOR) {
          ++per_kind_stale[kind];
          if (kind <= REV_EXPORT) center = center > CENTER_MIN ? center - CENTER_STEP : center;
        } else {
          unexpected(AT_RACE_RESULT, object_api::CALL_METHOD_DESCRIPTOR, MAIL.result_error, round);
        }
      } else if (MAIL.issued_after_done && MAIL.result_error == 0 && (round & 1u) &&
                 kind <= REV_EXPORT) {
        bump(MAIL.violation_after);
      }
      ++g_total.rounds;
      if (BOARD::time_us() >= until) { ++round; break; }
    }
    if (!finish_caller()) ++g_total.dead;
    round += 1;
  }
  for (uint32_t k = 0; k < REV_KINDS; ++k) {
    hit("race: rounds per revoke kind", per_kind[k]);
    if (k <= REV_EXPORT) {
      hit("race: revoke landed after the descriptor check (call succeeded)", per_kind_ok[k]);
      hit("race: revoke landed before the descriptor check (STALE)", per_kind_stale[k]);
    }
  }
  hit("race: revoke issued before callee entry", at_pre);
  hit("race: revoke issued while caller was in callee", at_callee);
  zero("race: revoke operations succeeded", revoke_errors);
}

// ---- 猶予期間を本当に待つか: core1 が割込みを止めている間、取消しは返らない ----
void grace_stage() {
  stage(2, "grace-wait");
  uint32_t hits = 0, early = 0;
  if (!prepare(false)) { ++g_total.setup; return; }
  for (uint32_t i = 1; i <= 200; ++i) {
    mark(i);
    if (!agent_idle()) break;
    g_agent.masked = 0;
    post(A_MASK, 300);
    if (!await(g_agent.masked, 1)) break;
    const uint64_t from = BOARD::time_us();
    const uint32_t which = i % 3u;
    uint32_t error = 0;
    if (which == 0) error = grant(OBJECT_K, i & 1u);
    else if (which == 1) error = set_bounds(OBJECT_K, (i & 1u) ? end_x() : end_y());
    else error = replace_callee(false);
    const uint32_t elapsed = (uint32_t)(BOARD::time_us() - from);
    if (!error) ++hits;
    if (elapsed < 200) ++early;
    if (!agent_idle()) break;
  }
  hit("grace: revokes issued while core1 masked interrupts", hits);
  zero("grace: a revoke returned before core1 could acknowledge", early);
}

// ---- 項目 3: 両コア同時の取消し ---------------------------------------------
void both_stage(uint64_t until) {
  stage(3, "both-cores");
  uint32_t same = 0, cross = 0, errors = 0, stuck = 0;
  if (!prepare(false)) { ++g_total.setup; return; }
  create_counted(OBJECT_Y, method_entry<ARCH, &callee<0>>(), OBJECT_UNPRIVILEGED);
  // 呼び先は入口で MAIL へ書く。非特権の Y は窓が無いと fault して呼び手が止まる (race 段でも消える)。
  if (set_bounds(OBJECT_Y, end_x())) { ++g_total.setup; return; }
  for (uint32_t i = 1; BOARD::time_us() < until; ++i) {
    mark(i);
    if (!agent_idle()) { ++stuck; break; }
    const bool crossed = i & 1u;
    const uint32_t theirs = crossed ? (uint32_t)OBJECT_Y : (uint32_t)OBJECT_K;
    const uint32_t mine = OBJECT_K;
    post(A_REVOKE, theirs, 16);
    if (!await(g_agent.started, g_agent.seq)) { ++stuck; break; }
    for (uint32_t n = 0; n < 16; ++n) {
      errors += revoke_target(mine, n % 3u == 1u ? REV_BOUNDS_SET : REV_GRANT, n + 1);
      // 互いに相手が取り消している呼び先を呼ぶ。
      const auto r = sys_retry(object_api::CALL_METHOD, crossed ? OBJECT_Y : OBJECT_K, 0, K_PLAIN);
      errors += r.error != 0;
    }
    if (!agent_idle()) { ++stuck; break; }
    errors += g_agent.result;
    crossed ? ++cross : ++same;
  }
  hit("both: concurrent revokes of the same callee", same);
  hit("both: concurrent revokes of each other's callee", cross);
  zero("both: errors", errors);
  zero("both: a core stopped", stuck);
}

// ---- 項目 4: 呼び先の中に居る間に caller の窓を変える ------------------------
void window_stage(uint64_t until) {
  stage(4, "window-under-call");
  uint32_t changed = 0, unchanged = 0, closed = 0, faults_seen = 0, errors = 0, shadow_bad = 0,
           compared = 0;
  uint32_t round = 1;
  for (uint32_t batch = 0; BOARD::time_us() < until; ++batch) {
    if (!prepare((batch & 1u) != 0)) { ++g_total.setup; break; }
    if (!start_caller(C_WINDOW, round)) { ++g_total.setup; break; }
    bool expected_death = false;
    for (uint32_t i = 0; i < 64 && BOARD::time_us() < until; ++i, ++round) {
      mark(round);
      MAIL.go = round;
      if (!await(MAIL.ready, round)) break;
      const uint32_t what = random_below(4); // 0 = 何も変えない (書き戻しが効く回)
      // 8 組に 2 組 (batch 3, 6)。(batch & 3) == 3 だと batch の偶奇 (呼び先の特権) が固定する。
      const bool close = i == 63 && ((batch & 7u) == 3u || (batch & 7u) == 6u);
      if (close) {
        errors += grant(OBJECT_C, 2);
        MAIL.grant_sel = 2;
        MAIL.expect_fault = 1;
        expected_death = true;
        ++closed;
      } else if (what == 1 || what == 3) {
        const uint32_t next = MAIL.grant_sel ^ 1u;
        errors += grant(OBJECT_C, next);
        MAIL.grant_sel = next;
      }
      if (what == 2 || what == 3) {
        const uint32_t next = MAIL.data_sel ^ 1u;
        errors += set_bounds(OBJECT_C, next ? end_y() : end_x());
        MAIL.data_sel = next;
      }
      // 返った時点で、core1 の影は呼び先の窓 (C の窓ではない) になっている。
      what ? ++changed : ++unchanged;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.release = round;
      if (close) break;
      if (!await(MAIL.finished, round)) break;
      // C は user code で次の go を待っている: core1 の region 5..7 は公開値のはず。
      const auto &data = ARCH::s_programmed_region[1][ARCH::REGION_DATA];
      const auto &lent = ARCH::s_programmed_region[1][ARCH::GRANT_REGION_INDEX];
      const uintptr_t base = reinterpret_cast<uintptr_t>(
          MAIL.grant_sel ? &g_grant_b[0] : &g_grant_a[0]);
      const auto want = ARCH::grant_window_entry(base, base + sizeof(g_grant_a));
      if (data.rlar != table::image_of(OBJECT_C).data.rlar || lent.rlar != want.rlar ||
          lent.rbar != want.rbar)
        ++shadow_bad;
      ++compared;
      ++g_total.rounds;
    }
    const bool alive = finish_caller();
    if (expected_death) {
      if (!alive) ++faults_seen;
    } else if (!alive) {
      ++g_total.dead;
    }
    ++round;
  }
  hit("window: windows changed while caller was in callee", changed);
  hit("window: windows left unchanged (restore path)", unchanged);
  hit("window: closed grant then touched", closed);
  check("window: touching a revoked grant faults", faults_seen == closed, faults_seen, closed);
  hit("window: core1 shadow compared after EXIT", compared);
  zero("window: core1 shadow differs from published after EXIT", shadow_bad);
  zero("window: revoke errors", errors);
}

// ---- 貸与窓を開いた呼び先から、貸与窓の無い caller へ戻る (U->U と U->P) -------
//  戻りで region 7 を閉じる書込みを通常の呼出しで踏む。半分の回は走っていない Y の窓表を
//  書き換えて世代を進め、像の書き戻しではなく再計算の経路で戻る。
void return_stage(uint64_t until) {
  stage(11, "return-closes-grant");
  uint32_t errors = 0, dead = 0, round = 0;
  for (uint32_t batch = 0; batch < 2 || BOARD::time_us() < until; ++batch) {
    const uint32_t privileged = batch & 1u;
    if (!prepare(privileged != 0)) { ++g_total.setup; break; }
    errors += grant(OBJECT_C, 2); // caller は貸与窓なし。K は gA のまま
    MAIL.grant_sel = 2;
    if (!start_caller(C_RETURN, privileged)) { ++g_total.setup; break; }
    for (uint32_t i = 0; i < 200 && (i < 20 || BOARD::time_us() < until); ++i) {
      mark(++round);
      step(40 + privileged);
      if (i & 1u) errors += set_bounds(OBJECT_Y, (i & 2u) ? end_x() : end_y());
      const uint64_t from = BOARD::time_us();
      while (BOARD::time_us() - from < 50) {
      }
    }
    if (!finish_caller()) ++dead;
    ++g_total.rounds;
  }
  hit("return: U->U returned from a granted callee to a caller without grant", MAIL.returns[0]);
  hit("return: U->P returned from a granted callee to a caller without grant", MAIL.returns[1]);
  zero("return: caller died", dead);
  zero("return: revoke errors", errors);
}

// ---- 呼び先の入口直後の入れ子呼出し × 貸与窓の取消し ------------------------
//  静的な照合の「疑い 1」: 再開が貸与窓を読んでから世代を読むまでに切替えが入ると、
//  古い窓が今の世代を名乗り、入れ子の記録に保存されて EXIT で書き戻る。
void nest_stage(uint64_t until) {
  stage(5, "grant-vs-nested-call");
  uint32_t issued = 0, errors = 0, early = 0, dead = 0, round = 1;
  while (BOARD::time_us() < until) {
    if (!prepare(false)) { ++g_total.setup; break; }
    if (!start_caller(C_NEST, round)) { ++g_total.setup; break; }
    for (uint32_t i = 0; i < 2000 && BOARD::time_us() < until; ++i, ++round) {
      mark(round);
      MAIL.delay_call = random_below(1200);
      MAIL.leaf_spin = random_below(64);
      MAIL.grant_sel = MAIL.grant_sel & 1u;
      const uint32_t next = MAIL.grant_sel ^ 1u;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.go = round;
      spin(400 + random_below(64));
      const bool before = MAIL.ready != round;
      errors += grant(OBJECT_K, next);
      errors += grant(OBJECT_C, next);
      MAIL.grant_sel = next;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.done = round;
      if (!await(MAIL.finished, round)) {
        ++dead;
        BOARD::diag_printf("[STRESS] FAIL nest: caller stopped at round=%lu delay=%lu leaf=%lu "
                           "sel=%lu (stale grant window?)\n",
                           (unsigned long)round, (unsigned long)MAIL.delay_call,
                           (unsigned long)MAIL.leaf_spin, (unsigned long)next);
        break;
      }
      ++issued;
      if (before) ++early;
      ++g_total.rounds;
    }
    (void)finish_caller();
    ++round;
    if (dead >= 8) break;
  }
  hit("nest: grant revoked against nested calls", issued);
  hit("nest: revoke issued before the nested call reached the leaf", early);
  zero("nest: caller died reading the published grant (stale window restored)", dead);
  zero("nest: revoke errors", errors);
}

// ---- K が取消しの間も返った後も leaf を呼び続ける × 貸与窓と窓表の取消し --------
//  上の段は leaf が取消しの完了まで戻らないので、像の世代が必ず古くなり書き戻しをほぼ通らない。
uint32_t restores_during_revoke() {
#if SHIZUKU_REVOKE_STRESS_MARKS
  return revoke_stress_marks::g[0].restore_during + revoke_stress_marks::g[1].restore_during;
#else
  return 0;
#endif
}
uint32_t stale_restores_during_revoke() {
#if SHIZUKU_REVOKE_STRESS_MARKS
  return revoke_stress_marks::g[0].restore_stale_during +
         revoke_stress_marks::g[1].restore_stale_during;
#else
  return 0;
#endif
}
void persist_stage(uint64_t until) {
  stage(12, "grant-under-leaf-loop");
  uint32_t issued = 0, errors = 0, dead = 0, round = 1;
  [[maybe_unused]] const uint32_t restores_before = restores_during_revoke();
  [[maybe_unused]] const uint32_t stale_before = stale_restores_during_revoke();
  while (BOARD::time_us() < until) {
    if (!prepare(false)) { ++g_total.setup; break; }
    if (!start_caller(C_PERSIST, round)) { ++g_total.setup; break; }
    for (uint32_t i = 0; i < 2000 && BOARD::time_us() < until; ++i, ++round) {
      mark(round);
      MAIL.delay_call = random_below(1200); // K の入口 (貸与窓を読んで世代を読むまで) に取消しを重ねる
      MAIL.leaf_spin = random_below(64);
      const uint32_t next = (MAIL.grant_sel & 1u) ^ 1u;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.go = round;
      spin(400 + random_below(64));
      errors += grant(OBJECT_K, next);
      spin(random_below(4000));
      errors += grant(OBJECT_C, next);
      spin(random_below(4000));
      // 相手・範囲・有無は乱数で選ぶ。回番号のビットで選ぶと貸与窓の向き (毎回反転) と組が固定し、
      // 当たる組み合わせが抜ける。
      if (random_below(4) != 0)
        errors += set_bounds(random_below(2) ? OBJECT_K : OBJECT_C,
                             random_below(2) ? end_z() : end_y());
      MAIL.grant_sel = next;
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      MAIL.done = round; // ここから次の回まで取消しは無い。K はこの後も呼び続ける
      if (!await(MAIL.finished, round)) { ++dead; break; }
      ++issued;
      ++g_total.rounds;
    }
    (void)finish_caller();
    ++round;
    if (dead >= 8) break;
  }
  hit("persist: grant revoked while K kept calling the leaf", issued);
  hit("persist: K called the leaf after the revoke returned", MAIL.after_calls);
#if SHIZUKU_REVOKE_STRESS_MARKS
  hit("persist: EXIT wrote back a saved image while a revoke was in flight",
      restores_during_revoke() - restores_before);
  // 上は古くない窓の書き戻しも数える。これが 0 なら、この段は狙った競合を一度も作っていない。
  hit("persist: EXIT wrote back a stale window before the revoke returned",
      stale_restores_during_revoke() - stale_before);
#endif
  zero("persist: caller died", dead);
  zero("persist: revoke errors", errors);
}

// ---- 項目 5・6・8: 期限切れ -------------------------------------------------
struct expiry_stats {
  uint32_t lends, expired, at[5], revoked_stopped, on_core[2], yielded, errors, dead;
};
expiry_stats g_expiry;

// 借り手を 1 切れ走らせる。戻り = grant_end (0 = EXPIRED)。
uint32_t lend(uint32_t core, uint32_t tid, uint32_t cycles, uint32_t &error) {
  if (core == 0) {
    const auto r = sys(object_api::RUN_FOR, tid, cycles);
    error = r.error;
    return r.value;
  }
  post(A_LEND, tid, cycles);
  if (!agent_idle()) {
    error = ~0u;
    return 1;
  }
  error = g_agent.error;
  return g_agent.result;
}

void revoke_while_stopped(uint32_t phase) {
  MAIL.grant_sel = MAIL.grant_sel & 1u;
  const uint32_t next = MAIL.grant_sel ^ 1u;
  uint32_t errors = 0;
  switch (random_below(3)) {
  case 0: errors += grant(OBJECT_C, next); errors += grant(OBJECT_K, next); MAIL.grant_sel = next;
    // K の記述子も取り消される
    break;
  case 1: errors += grant(OBJECT_K, MAIL.grant_sel); break;
  default:
    errors += replace_callee(g_stopped_privileged);
    break;
  }
  if (random_below(2)) {
    const uint32_t d = MAIL.data_sel ^ 1u;
    errors += set_bounds(OBJECT_C, d ? end_y() : end_x());
    MAIL.data_sel = d;
  }
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
  MAIL.revoked_gen = MAIL.revoked_gen + 1u;
  g_expiry.errors += errors;
  if (phase >= 1 && phase <= 3) ++g_expiry.revoked_stopped;
}

bool start_expiry(uint32_t &tid) {
  MAIL.caller_done = 0;
  MAIL.stop = 0;
  MAIL.phase = 0;
  const auto spawned = sys(object_api::SPAWN, OBJECT_C, 0, C_EXPIRY);
  // SPAWN は affinity に従う: この段では 0 (どちらでも) にして 2 コアから交互に貸す。
  tid = spawned.value;
  return spawned.error == 0;
}

void expiry_stage(uint64_t until, bool privileged_callee) {
  stage(privileged_callee ? 7 : 6, privileged_callee ? "expiry-U->P" : "expiry-U->U");
  uint32_t slice = ARCH::TIMER_MIN_CYCLES, k = 0;
  while (BOARD::time_us() < until) {
    if (!prepare(privileged_callee)) { ++g_total.setup; break; }
    g_stopped_privileged = privileged_callee;
    MAIL.callee_spin = 200;
    MAIL.revoked_gen = 0;
    sys(object_api::SET_OBJECT_AFFINITY, OBJECT_C, 0);
    if (!agent_idle()) { ++g_total.setup; break; }
    uint32_t tid;
    if (!start_expiry(tid)) { ++g_total.setup; break; }
    uint32_t revokes = 0, idle = 0;
    while (!MAIL.caller_done && BOARD::time_us() < until + 1'000'000) {
      mark(++k);
      if (BOARD::time_us() >= until) MAIL.stop = 1;
      slice = slice >= 3200 ? ARCH::TIMER_MIN_CYCLES : slice + 1; // 1 cycle 刻みで走査
      const uint32_t core = (k / 7u) & 1u;
      uint32_t error = 0;
      const uint32_t ended = lend(core, tid, slice, error);
      if (error != 0) {
        if (++idle > 2000) { ++g_expiry.dead; break; } // 走れない借り手 (fault 等)
        continue;
      }
      idle = 0;
      ++g_expiry.lends;
      ++g_expiry.on_core[core];
      if (ended != 0) {
        ++g_expiry.yielded;
        continue;
      }
      ++g_expiry.expired;
      const uint32_t phase = MAIL.phase;
      ++g_expiry.at[phase < 5 ? phase : 0];
      if (revokes >= 8 && random_below(500) == 0) MAIL.stop = 1; // 記述子の容量: C を作り直す
      if (random_below(97) == 0 && !MAIL.reading && revokes < 8 && !MAIL.stop) {
        revoke_while_stopped(phase);
        ++revokes;
      }
    }
    reclaim();
    if (!MAIL.caller_done) break;
    ++g_total.rounds;
  }
}

// 項目 7: 取消しを撃っている最中の借り手を期限切れにする。
uintptr_t revoker(uintptr_t, uintptr_t, uintptr_t, uintptr_t) {
  for (uint32_t i = 0; !MAIL.stop; ++i) {
    MAIL.in_revoke = 1;
    uint32_t error = 0;
    switch (i % 4u) {
    case 0: error = grant(OBJECT_K, 0); break;
    case 1: error = grant(OBJECT_K, 1); break;
    case 2: error = replace_callee(false); break;
    default: {
      const revoking_t revoking;
      error = sys(object_api::EXPORT_METHOD, 1, method_entry<ARCH, &revoker>()).error != 0;
      break;
    }
    }
    MAIL.in_revoke = 0;
    if (error) bump(MAIL.revoke_errors);
    bump(MAIL.revokes);
    spin(200); // kernel object の外に居る時間 (期限はここでだけ効く)
  }
  MAIL.caller_done = 1;
  return 0;
}

void revoker_stage(uint64_t until) {
  stage(8, "expiry-while-revoking");
  uint32_t expired = 0, in_svc = 0, stuck = 0, others = 0, k = 0;
  uint32_t slice = ARCH::TIMER_MIN_CYCLES;
  if (!prepare(false)) { ++g_total.setup; return; }
  create_counted(OBJECT_R, method_entry<ARCH, &revoker>(), OBJECT_PRIVILEGED);
  create_counted(OBJECT_Y, method_entry<ARCH, &callee<0>>(), OBJECT_UNPRIVILEGED);
  MAIL.stop = 0;
  MAIL.caller_done = 0;
  const auto spawned = sys(object_api::SPAWN, OBJECT_R, 0, 0);
  if (spawned.error != 0) { ++g_total.setup; return; }
  while (!MAIL.caller_done && BOARD::time_us() < until + 1'000'000) {
    mark(++k);
    if (BOARD::time_us() >= until) MAIL.stop = 1;
    slice = slice >= 20000 ? ARCH::TIMER_MIN_CYCLES : slice + 7;
    const auto r = sys(object_api::RUN_FOR, spawned.value, slice);
    if (r.error != 0) { ++stuck; break; }
    if (r.value != 0) continue;
    ++expired;
    if (MAIL.in_revoke) ++in_svc;
    // 貸し手は表の錠を取れる (借り手が持ったまま止まっていれば、ここで固まり watchdog が出る)。
    others += grant(OBJECT_Y, k & 1u) == 0;
  }
  hit("revoker: slices expired", expired);
  hit("revoker: revokes completed", MAIL.revokes);
  hit("revoker: lender took the table lock after expiry", others);
  zero("revoker: revoke errors", MAIL.revoke_errors);
  zero("revoker: lender stopped", stuck);
  // svc の直前・直後の数命令でも in_revoke は立つので、回数は情報。
  g_report.revoker_expired = expired;
  g_report.revoker_in_revoke = in_svc;
  g_report.revoker_revokes = MAIL.revokes;
}

// 項目 8: A -> B -> C の入れ子の貸し出し。
uintptr_t middle(uintptr_t tid, uintptr_t, uintptr_t, uintptr_t) {
  while (!MAIL.caller_done) {
    const auto r = sys(object_api::RUN_FOR, tid, FOREVER);
    // A の残りが最小の刻みに満たないと貸せない。次の切れでやり直す (ここで抜けると C が残る)。
    if (r.error == (uintptr_t)object_error::NO_TIME) {
      bump(MAIL.nest_no_time);
      continue;
    }
    if (r.error != 0) {
      if (!MAIL.caller_done)
        unexpected(AT_MIDDLE_LEND, object_api::RUN_FOR, r.error, MAIL.nest_loops);
      break;
    }
    bump(MAIL.nest_loops);
    if (r.value == 0) bump(MAIL.nest_expired);
  }
  MAIL.ready = 1;
  return 0;
}

void nested_stage(uint64_t until) {
  stage(9, "nested-grant");
  uint32_t expired = 0, at_callee = 0, k = 0, errors = 0, orphans = 0;
  uint32_t slice = ARCH::TIMER_MIN_CYCLES;
  while (BOARD::time_us() < until) {
    if (!prepare(false)) { ++g_total.setup; break; }
    MAIL.callee_spin = 200;
    MAIL.revoked_gen = 0;
    MAIL.ready = 0;
    sys(object_api::SET_OBJECT_AFFINITY, OBJECT_C, 0);
    uint32_t tid;
    if (!start_expiry(tid)) { ++g_total.setup; break; }
    create_counted(OBJECT_N, method_entry<ARCH, &middle>(), OBJECT_PRIVILEGED);
    const auto b = sys(object_api::SPAWN, OBJECT_N, 0, tid);
    if (b.error != 0) { ++g_total.setup; break; }
    while (!MAIL.ready && BOARD::time_us() < until + 1'000'000) {
      mark(++k);
      if (BOARD::time_us() >= until) MAIL.stop = 1;
      // B の貸し出しを越えて C の呼出しの中まで届く長さを走査する。
      slice = slice >= 12000 ? ARCH::TIMER_MIN_CYCLES * 2 : slice + 13;
      const auto r = sys(object_api::RUN_FOR, b.value, slice);
      if (r.error != 0) { ++errors; break; }
      if (r.value == 0) {
        ++expired;
        if (MAIL.phase == 2) ++at_callee;
      }
    }
    reclaim();
    reclaim();
    if (!MAIL.ready) break;
    // B が C を終わらせずに抜けたら、次の prepare の前に C を走り切らせる (残すと後で走る)。
    if (!MAIL.caller_done) {
      ++orphans;
      MAIL.stop = 1;
      for (uint32_t i = 0; !MAIL.caller_done && i < 1000; ++i) {
        mark(++k);
        if (sys(object_api::RUN_FOR, tid, 100'000).error != 0) break;
      }
      reclaim();
    }
  }
  g_report.nested_expired = expired;
  g_report.nested_at_callee = at_callee;
  g_report.nested_orphans = orphans;
  hit("nested: A's slice expired with B->C on top", expired);
  hit("nested: expired while C was in callee", at_callee);
  hit("nested: B saw its grant to C expire", MAIL.nest_expired);
  zero("nested: lend errors", errors);
  zero("nested: B gave up with C unfinished", orphans);
}

void report_common() {
  zero("common: descriptor call succeeded after revoke returned / revoked access succeeded",
       MAIL.violation_after);
  zero("common: API4 reached the replaced method after revoke returned", MAIL.violation_tag);
  zero("common: unexpected errors", MAIL.unexpected);
  zero("common: wrong return value", MAIL.bad_value);
  zero("common: r4-r11 / live values corrupted", MAIL.bad_regs);
  zero("common: stack canary corrupted", MAIL.bad_stack);
  zero("common: wrong privilege", MAIL.bad_priv);
  zero("common: wrong window contents", MAIL.bad_window);
  zero("common: caller thread died (fault)", g_total.dead);
  zero("common: setup failed", g_total.setup);
  zero("retry: BAD_OBJECT returned for an existing object", MAIL.bad_object);
  zero("retry: still RETRY after the retry limit", MAIL.retry.exhausted);
  check("retry: callee ran exactly once per successful call (never on a RETRY)",
        MAIL.entered == MAIL.succeeded, MAIL.entered, MAIL.succeeded);
  hit("retry: RETRY returned at least once", MAIL.retry.total);
}

void report_expiry() {
  const auto &e = g_expiry;
  hit("expiry: at CALL entry", e.at[1]);
  hit("expiry: inside callee", e.at[2]);
  hit("expiry: during EXIT", e.at[3]);
  hit("expiry: after return to caller", e.at[4]);
  hit("expiry: resumed on core0", e.on_core[0]);
  hit("expiry: resumed on core1", e.on_core[1]);
  hit("stopped: revoke while borrower stopped inside a call", e.revoked_stopped);
  hit("stopped: desc call after revoke", MAIL.stale_expected);
  check("stopped: desc call after revoke is refused", MAIL.stale_seen == MAIL.stale_expected,
        MAIL.stale_seen, MAIL.stale_expected);
  zero("expiry: lender-side revoke errors", e.errors);
  zero("expiry: borrower stopped being runnable (fault?)", e.dead);
}

struct marks_t {
  uint32_t hit, miss, strict, skipped, shadow, expired, deferred;
  uint32_t restore_during, restore_stale_during, restore_stale_after, recompute_stale_during,
      recompute_stale_after;
  uint32_t call_overlap, call_revoked_during, call_revoked_after, resume_overlap;
  uint32_t bad_core, bad_region, bad_rbar, bad_rlar, want_rbar, want_rlar;
} g_marks;

void report_marks() {
#if SHIZUKU_REVOKE_STRESS_MARKS
  auto &m = g_marks;
  for (uint32_t core = 0; core < 2; ++core) {
    const auto &c = revoke_stress_marks::g[core];
    m.hit += c.restore_hit, m.miss += c.restore_miss, m.strict += c.strict_checks,
        m.skipped += c.skipped, m.shadow += c.shadow_mismatch, m.expired += c.expired,
        m.deferred += c.deferred, m.restore_during += c.restore_during,
        m.restore_stale_during += c.restore_stale_during,
        m.restore_stale_after += c.restore_stale_after,
        m.recompute_stale_during += c.recompute_stale_during,
        m.recompute_stale_after += c.recompute_stale_after,
        m.resume_overlap += c.resume_overlap;
    if (c.shadow_mismatch)
      m.bad_core = core, m.bad_region = c.bad_region, m.bad_rbar = c.bad_rbar,
      m.bad_rlar = c.bad_rlar, m.want_rbar = c.want_rbar, m.want_rlar = c.want_rlar;
  }
  for (const auto &c : revoke_stress_marks::calls)
    m.call_overlap += c.call_overlap, m.call_revoked_during += c.call_revoked_during,
        m.call_revoked_after += c.call_revoked_after;
  hit("marks: EXIT restored the saved image", m.hit);
  hit("marks: EXIT recomputed because the epoch moved", m.miss);
  hit("marks: MPU compared with published values", m.strict);
  hit("marks: expiry deferred inside kernel object", m.deferred);
  zero("marks: MPU registers differ from shadow", m.shadow);
  // 取消しが返る前の「古い窓」は 2 回目の待ちが張り直すので違反ではない (during は件数の報告だけ)。
  zero("marks: EXIT restored a revoked window after the revoke returned", m.restore_stale_after);
  zero("marks: recompute programmed a revoked window after the revoke returned",
       m.recompute_stale_after);
  zero("marks: call entered a callee revoked by a revoke that had returned", m.call_revoked_after);
  // 遅延が狙った競合を一度も作っていなければ、上の判定は何も見ていない。
  hit("marks: delayed call overlapped a revoke of what it had checked", m.call_overlap);
  hit("marks: delayed resume overlapped a window change", m.resume_overlap);
  // 数が戻らないと以後は全部 during になり、上の 2 つが素通しになる。
  zero("marks: revoke in-flight count returned to zero", MAIL.inflight);
#endif
}

#define REPORT(...)                                                                                \
  do {                                                                                             \
    BOARD::diag_printf(__VA_ARGS__);                                                               \
    pace();                                                                                        \
  } while (0)
using ul = unsigned long;

// 終了後に繰り返し出す全部。1 行ずつ吐き出させる。
void print_report() {
  const auto &g = g_report;
  REPORT("[STRESS] summary passed=%lu failed=%lu seed=%lu marks=%d\n", (ul)passed, (ul)failed,
         (ul)SHIZUKU_REVOKE_STRESS_SEED, SHIZUKU_REVOKE_STRESS_MARKS + 0);
  for (uint32_t i = 0; i < g_fail_count && i < FAILS; ++i) {
    const fail_t &f = g_fails[i];
    REPORT("[STRESS] fail %lu/%lu %s: got %lu want %lu stage=%lu round=%lu\n", (ul)(i + 1),
           (ul)g_fail_count, f.name, f.got, f.want, (ul)f.stage, (ul)f.round);
  }
  for (uint32_t i = 0; i < AT_SITES; ++i) {
    const site_t &u = MAIL.site[i];
    if (u.count)
      REPORT("[STRESS] unexpected at=%s api=%lu error=%lu count=%lu stage=%lu kind=%lu round=%lu\n",
             kSiteName[i], (ul)u.api, (ul)u.error, (ul)u.count, (ul)u.stage, (ul)u.kind,
             (ul)u.round);
  }
  for (uint32_t k = 0; k < REV_KINDS; ++k)
    REPORT("[STRESS] revoke %s rounds=%lu raced_ok=%lu raced_stale=%lu\n", kRevName[k],
           (ul)g.per_kind[k], (ul)g.ok[k], (ul)g.stale[k]);
  REPORT("[STRESS] race issue pre=%lu callee=%lu after=%lu center U->U=%lu/%lu/%lu "
         "U->P=%lu/%lu/%lu\n",
         (ul)g.at_pre, (ul)g.at_callee, (ul)g.at_after, (ul)g.center[0][0], (ul)g.center[0][1],
         (ul)g.center[0][2], (ul)g.center[1][0], (ul)g.center[1][1], (ul)g.center[1][2]);
  REPORT("[STRESS] rounds=%lu calls_ok=%lu calls_stale=%lu iterations=%lu returns=%lu/%lu\n",
         (ul)g_total.rounds, (ul)MAIL.calls_ok, (ul)MAIL.calls_stale, (ul)MAIL.iterations,
         (ul)MAIL.returns[0], (ul)MAIL.returns[1]);
  REPORT("[STRESS] retry total=%lu max=%lu exhausted=%lu BAD_OBJECT=%lu\n", (ul)MAIL.retry.total,
         (ul)MAIL.retry.max, (ul)MAIL.retry.exhausted, (ul)MAIL.bad_object);
  REPORT("[STRESS] retry entered=%lu succeeded=%lu persist after_calls=%lu\n", (ul)MAIL.entered,
         (ul)MAIL.succeeded, (ul)MAIL.after_calls);
  const auto &e = g_expiry;
  REPORT("[STRESS] expiry lends=%lu expired=%lu pre=%lu callee=%lu exit=%lu after=%lu\n",
         (ul)e.lends, (ul)e.expired, (ul)e.at[1], (ul)e.at[2], (ul)e.at[3], (ul)e.at[4]);
  REPORT("[STRESS] expiry core0=%lu core1=%lu stopped_revoke=%lu stale=%lu/%lu\n",
         (ul)e.on_core[0], (ul)e.on_core[1], (ul)e.revoked_stopped, (ul)MAIL.stale_seen,
         (ul)MAIL.stale_expected);
  REPORT("[STRESS] revoker expired=%lu in_revoke=%lu revokes=%lu\n", (ul)g.revoker_expired,
         (ul)g.revoker_in_revoke, (ul)g.revoker_revokes);
  REPORT("[STRESS] nested expired=%lu in_callee=%lu b_expired=%lu b_loops=%lu no_time=%lu "
         "orphans=%lu\n",
         (ul)g.nested_expired, (ul)g.nested_at_callee, (ul)MAIL.nest_expired, (ul)MAIL.nest_loops,
         (ul)MAIL.nest_no_time, (ul)g.nested_orphans);
#if SHIZUKU_REVOKE_STRESS_MARKS
  const auto &m = g_marks;
  REPORT("[STRESS] marks restore_hit=%lu restore_miss=%lu checks=%lu skipped=%lu expired=%lu "
         "deferred=%lu\n",
         (ul)m.hit, (ul)m.miss, (ul)m.strict, (ul)m.skipped, (ul)m.expired, (ul)m.deferred);
  REPORT("[STRESS] marks shadow_mismatch=%lu restore_during=%lu inflight=%lu\n", (ul)m.shadow,
         (ul)m.restore_during, (ul)MAIL.inflight);
  REPORT("[STRESS] marks stale restore during=%lu after=%lu recompute during=%lu after=%lu\n",
         (ul)m.restore_stale_during, (ul)m.restore_stale_after, (ul)m.recompute_stale_during,
         (ul)m.recompute_stale_after);
  REPORT("[STRESS] marks delayed call overlap=%lu during=%lu after=%lu resume overlap=%lu\n",
         (ul)m.call_overlap, (ul)m.call_revoked_during, (ul)m.call_revoked_after,
         (ul)m.resume_overlap);
  if (m.shadow)
    REPORT("[STRESS] marks core%lu region%lu hw=%08lx/%08lx shadow=%08lx/%08lx\n", (ul)m.bad_core,
           (ul)m.bad_region, (ul)m.bad_rbar, (ul)m.bad_rlar, (ul)m.want_rbar, (ul)m.want_rlar);
#else
  REPORT("[STRESS] no-marks build: restore/recompute counts are not measured\n");
#endif
  REPORT("[STRESS] DONE passed=%lu failed=%lu seed=%lu\n", (ul)passed, (ul)failed,
         (ul)SHIZUKU_REVOKE_STRESS_SEED);
}
#undef REPORT

// カーネルの調整 SVC の戻り label (shizuku_v2_service_resume) は service_call を使う翻訳単位が定義する。
// この像は kernel_services の試験を繋がないので、ここで 1 つ実体化する (呼ばない)。
void keep_service_gate() { (void)ARCH::service_call(object_api::YIELD, 0, 0); }

} // namespace

void revoke_stress() {
  static void (*volatile keep)() = &keep_service_gate;
  (void)keep;
  // 前回が固まって落ちたなら、どこでかを出して止まる。
  constexpr uint32_t kMagic = 0x52564B53u; // "RVKS"
  if (watchdog_hw->scratch[0] == kMagic && watchdog_caused_reboot()) {
    for (;;) {
      BOARD::diag_printf("[STRESS] FAIL previous run hung: stage=%lu round=%lu step=%lu seed=%lu\n",
                         (unsigned long)watchdog_hw->scratch[1],
                         (unsigned long)watchdog_hw->scratch[2],
                         (unsigned long)watchdog_hw->scratch[3],
                         (unsigned long)SHIZUKU_REVOKE_STRESS_SEED);
      const uint64_t from = BOARD::time_us();
      while (BOARD::time_us() - from < 2'000'000) watchdog_update();
    }
  }
  const uint32_t seconds = SHIZUKU_REVOKE_STRESS_SECONDS;
  BOARD::diag_printf("[STRESS] start seed=%lu seconds=%lu marks=%d\n",
                     (unsigned long)SHIZUKU_REVOKE_STRESS_SEED, (unsigned long)seconds,
                     SHIZUKU_REVOKE_STRESS_MARKS + 0);
#if SHIZUKU_REVOKE_STRESS_MARKS
  revoke_stress_marks::inflight = &MAIL.inflight;
#endif
  watchdog_hw->scratch[0] = kMagic;
  watchdog_enable(4000, true);
  for (uint32_t i = 0; i < WORDS; ++i) {
    g_grant_a[i] = pattern(0) + i;
    g_grant_b[i] = pattern(1) + i;
  }
  check("stress: both cores joined", BOARD::quiesce_joined() == 0b11, BOARD::quiesce_joined(), 3);

  sys(object_api::CREATE_OBJECT, OBJECT_AGENT, method_entry<ARCH, &agent>(), OBJECT_PRIVILEGED);
  bool up = sys(object_api::SET_OBJECT_AFFINITY, OBJECT_AGENT, 1u << 1).error == 0;
  const auto spawned = sys(object_api::SPAWN, OBJECT_AGENT, 0, 0);
  // agent は core1 を占有し続ける (量 0 = 期限なし)。時間切れになると core1 の idle が借り手を
  // 直接拾ってしまう。
  up = up && spawned.error == 0 &&
       sys(object_api::SET_BUDGET, spawned.value, 0).error == 0 && await(g_agent.alive, 1);
  check("stress: agent runs on core1", up, up, 1);
  if (up) {
    const uint64_t start = BOARD::time_us();
    const auto at = [&](uint32_t percent) {
      return start + (uint64_t)seconds * 10'000u * percent;
    };
    race_stage(at(26));
    grace_stage();
    both_stage(at(34));
    window_stage(at(41));
    return_stage(at(45));
    nest_stage(at(51));
    persist_stage(at(65));
    expiry_stage(at(74), false);
    expiry_stage(at(82), true);
    revoker_stage(at(91));
    nested_stage(at(100));
    stage(10, "report");
    report_common();
    report_expiry();
    report_marks();
  }
  watchdog_hw->scratch[0] = 0;
  watchdog_disable();
  // 繋ぐのが遅れても、行が捨てられても読めるように繰り返し出す (戻らない)。
  for (;;) {
    print_report();
    const uint64_t from = BOARD::time_us();
    while (BOARD::time_us() - from < 5'000'000) {
    }
  }
}

} // namespace selftest
} // namespace shizuku
#endif // SHIZUKU_REVOKE_STRESS
