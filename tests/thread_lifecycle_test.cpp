// スレッドの終了・回収と、返された記憶の消去の不変条件をホストで確かめる。
//  ① 終了の公開 (TERMINATED) は実行権を渡した後。渡す前は RUNNING のまま回収されない
//  ② 終わると決めたスレッドは再開しない。停止要求は世代つきで、次の住人に当たらない
//  ③ 返された記憶は RETIRED → ERASING → FREE。消し終えるまで誰にも貸さない
// 例外入口・PendSV・保護違反 (fault_dispatch) は実機の機構なのでここでは動かさない。
// カーネルの機構 (thread.cpp) と方針 (handler.cpp / memory.cpp) を直接呼んで確かめる。
#include "shizuku/config.hpp"
#include "tests/arm_inplace/core_num_test_access.hpp"

#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace shizuku {
KERNEL kernel_instance;
extern KERNEL_OBJECT kernel_object_instance; // handler.cpp が持つ
}  // namespace shizuku

// dispatch.cpp は in-place の ARM の命令を含むのでホストでは組めない。kobj が使う 2 つだけ
// 同じ中身で置く (source/kernel/dispatch.cpp の current_object / caller_object)。
namespace shizuku {
template <> uintptr_t KERNEL::current_object(uint32_t thread_id) const {
  if (thread_id >= m_thread_count)
    return (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
  return m_threads[thread_id].thread.identity_object();
}
template <> uintptr_t KERNEL::caller_object(uint32_t thread_id) const {
  if (thread_id >= m_thread_count)
    return (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
  const THREAD &thread = m_threads[thread_id].thread;
  return thread.call_stack.call_count != 0 ? thread.call_caller_object()
                                           : (uintptr_t)KERNEL_OBJECT::NO_OBJECT;
}
}  // namespace shizuku

extern "C" void shizuku_armv8m_call_entry() {}
extern "C" void shizuku_armv8m_return_stub() {}

using namespace shizuku;
using state_t = KERNEL::THREAD::state_t;
using block = KERNEL_OBJECT::block;

static int g_failures = 0;
#define CHECK(cond)                                                        \
  do {                                                                     \
    if (!(cond)) {                                                         \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, \
                   #cond);                                                 \
      ++g_failures;                                                        \
    }                                                                      \
  } while (0)

namespace shizuku::selftest {
struct lifecycle_test_access {
  static KERNEL &k() { return kernel_instance; }
  static KERNEL_OBJECT &o() { return kernel_object_instance; }

  static void set_state(uint32_t thread, state_t state) {
    k().m_threads[thread].thread.state = (uint32_t)state;
  }
  static void make_current(uint32_t core, uint32_t thread) {
    lifecycle_host::core = core;
    k().set_current(core, thread);
    set_state(thread, state_t::RUNNING);
  }
  static uint32_t grant_depth(uint32_t core) { return k().m_grants[core].depth; }
  static kernel_error do_exit(uint32_t target) { return k().do_exit(target); }
  static kernel_error do_grant(uint32_t target, uint64_t cycles) {
    return k().do_grant(target, cycles);
  }
  // スレッドの文脈に、結果を書き込める例外フレームを持たせる (貸し手の戻り値の置き場)。
  static void give_frame(uint32_t thread, KERNEL::FRAME *frame) {
    std::memset(frame, 0, sizeof(*frame));
    k().m_threads[thread].context.sp = frame;
  }
  static KERNEL::FRAME *frame_of(uint32_t thread) {
    return k().m_threads[thread].context.sp;
  }

  // オブジェクト用 arena から本物のスタックを借りて READY のスレッドを作る。
  static uint32_t spawn_ready(bool publish = true) {
    const uintptr_t stack = o().arena_allocate(
        o().m_objects_arena, KERNEL_OBJECT::THREAD_STACK_BYTES, KERNEL_OBJECT::ROOT_OBJECT);
    if (stack == 0) {
      std::fprintf(stderr, "no arena for a test thread\n");
      std::abort();
    }
    const uintptr_t ledger = o().arena_allocate(
        o().m_bookkeeping,
        KERNEL_OBJECT::LEDGER_CAPACITY * sizeof(KERNEL::call_ledger_entry),
        KERNEL_OBJECT::ROOT_OBJECT);
    if (ledger == 0) {
      std::fprintf(stderr, "no ledger for a test thread\n");
      std::abort();
    }
    KERNEL::spawn_request request{};
    request.ledger = (KERNEL::call_ledger_entry *)ledger;
    request.ledger_capacity = KERNEL_OBJECT::LEDGER_CAPACITY;
    request.object_id = (uint32_t)KERNEL_OBJECT::ROOT_OBJECT;
    request.entry_pc = 0x10001000u;
    request.protection = PROTECTION_PRIVILEGED;
    request.affinity = 0;
    request.stack_base = (stack + 7) & ~(uintptr_t)7;
    request.stack_bytes = KERNEL_OBJECT::THREAD_STACK_BYTES - 8;
    request.publish = publish;
    const auto spawned = k().spawn(request);
    if (spawned.error != kernel_error::OK) {
      std::fprintf(stderr, "spawn failed: %lu\n", (unsigned long)spawned.error);
      std::abort();
    }
    o().m_thread_stack[spawned.thread] = stack;
    o().m_thread_ledger[spawned.thread] = ledger;
    return spawned.thread;
  }
  static uintptr_t thread_stack(uint32_t thread) { return o().m_thread_stack[thread]; }
  static bool schedule(uint32_t self, bool exiting = false) {
    return o().schedule(self, exiting);
  }
  static void exit_thread() { o().exit_thread(); }
  static void set_kill(uint32_t thread, uint32_t generation) {
    o().m_kill_pending[thread] = 1;
    o().m_kill_generation[thread] = generation;
  }
  static bool kill_pending(uint32_t thread) { return o().m_kill_pending[thread] != 0; }

  static KERNEL_OBJECT::arena &objects() { return o().m_objects_arena; }
  static uint16_t block_state(uintptr_t handle) {
    return ((block *)(handle - sizeof(block)))->used;
  }
  static uintptr_t payload_bytes(uintptr_t handle) {
    return ((block *)(handle - sizeof(block)))->bytes - sizeof(block);
  }
  static uintptr_t allocate(uintptr_t bytes, uintptr_t owner = KERNEL_OBJECT::ROOT_OBJECT) {
    return o().arena_allocate(o().m_objects_arena, bytes, owner);
  }
  static bool release(uintptr_t handle) {
    return o().arena_release(o().m_objects_arena, handle);
  }
  static bool retire(uintptr_t handle) { return o().arena_retire(o().m_objects_arena, handle); }
  // 実際の呼び出し元 (memory_allocate 等) と同じく錠を持って呼ぶ。
  static uintptr_t objects_allocate(uintptr_t bytes, object_error &error) {
    o().table_lock();
    const uintptr_t handle =
        o().objects_allocate(bytes, KERNEL_OBJECT::ROOT_OBJECT, error);
    o().table_unlock();
    return handle;
  }
  static void pump() { o().pump_retired(); }
  static uintptr_t owner_of(uintptr_t handle, object_error &error) {
    return o().owner_of(handle, error);
  }
  static bool dma_disabled() { return o().m_dma_erase_disabled; }
  static int32_t dma_channel() { return o().m_erase_job.channel; }
  static bool table_locked() { return o().m_table_lock != 0; }
};
}  // namespace shizuku::selftest

using T = selftest::lifecycle_test_access;

// ---- EXIT の差し込み口: 終わるスレッドは EXIT の入口まで RUNNING のまま -------------
static std::jmp_buf g_switched_away;
static int g_exit_calls = 0;
static int g_terminated_seen_at_exit = 0;
static armv8m_abi::result exit_hook(uintptr_t number, uintptr_t a1, uintptr_t) {
  if (number != (uintptr_t)primitive::EXIT) {
    std::fprintf(stderr, "unexpected syscall %lu\n", (unsigned long)number);
    std::abort();
  }
  ++g_exit_calls;
  if (T::table_locked()) {
    std::fprintf(stderr, "EXIT issued while holding the table lock\n");
    std::abort();
  }
  const uint32_t self = kernel_instance.current_thread_id();
  if (kernel_instance.thread_state(self) == state_t::TERMINATED)
    ++g_terminated_seen_at_exit;
  const kernel_error error = T::do_exit((uint32_t)a1);
  if (error == kernel_error::OK)
    std::longjmp(g_switched_away, 1); // 実行権を渡した = このスタックへは戻らない
  return {(uintptr_t)error, 0};
}

// ---- 時刻の読み出しを使って「誰も走れない間」に相手を起こす ---------------------
static int g_time_reads_until_wake = -1;
static uint32_t g_wake_thread = 0;

static void wipe_with(uintptr_t handle, uint8_t value) {
  std::memset((void *)handle, value, T::payload_bytes(handle));
}
static bool all_zero(uintptr_t handle) {
  const uint8_t *bytes = (const uint8_t *)handle;
  for (uintptr_t i = 0; i < T::payload_bytes(handle); ++i)
    if (bytes[i] != 0) return false;
  return true;
}
static void drain_retired() {
  for (int i = 0; i < 64 && (T::objects().retired_count || T::objects().erasing_count); ++i)
    T::pump();
}

// =============================================================================
static void test_exit_publishes_after_switch() {
  const uint32_t a = T::spawn_ready();
  const uint32_t b = T::spawn_ready();
  T::make_current(0, a);
  // 自分へは渡せない。何も変えない。
  CHECK(T::do_exit(a) == kernel_error::BAD_REQUEST);
  CHECK(kernel_instance.thread_state(a) == state_t::RUNNING);
  // 渡せない相手 (READY でない) なら何も変えない。終了も公開しない。
  T::set_state(b, state_t::SUSPENDED);
  CHECK(T::do_exit(b) != kernel_error::OK);
  CHECK(kernel_instance.current_thread_id() == a);
  CHECK(kernel_instance.thread_state(a) == state_t::RUNNING);
  T::set_state(b, state_t::READY);
  // 渡せたら current が移った後で TERMINATED。
  CHECK(T::do_exit(b) == kernel_error::OK);
  CHECK(kernel_instance.current_thread_id() == b);
  CHECK(kernel_instance.thread_state(b) == state_t::RUNNING);
  CHECK(kernel_instance.thread_state(a) == state_t::TERMINATED);
  // 片付け: b を終えて、a / b を回収させる。
  T::set_state(b, state_t::TERMINATED);
  T::make_current(0, 0);
  T::schedule(0);
  CHECK(kernel_instance.thread_state(a) == state_t::UNINITIALIZED);
  CHECK(kernel_instance.thread_state(b) == state_t::UNINITIALIZED);
  drain_retired();
}

static void test_borrower_exit_returns_to_lender() {
  alignas(8) static KERNEL::FRAME lender_frame;
  const uint32_t lender = T::spawn_ready();
  const uint32_t borrower = T::spawn_ready();
  T::make_current(0, lender);
  T::give_frame(lender, &lender_frame);
  CHECK(T::do_grant(borrower, 100000) == kernel_error::OK);
  CHECK(kernel_instance.current_thread_id() == borrower);
  CHECK(kernel_instance.thread_state(lender) == state_t::WAIT_GRANT);
  CHECK(T::grant_depth(0) == 1);
  // 借り手が終わる。行き先は (引数に関係なく) 貸し手。借り手は READY に戻らない。
  CHECK(T::do_exit(0) == kernel_error::OK);
  CHECK(kernel_instance.current_thread_id() == lender);
  CHECK(kernel_instance.thread_state(lender) == state_t::RUNNING);
  CHECK(kernel_instance.thread_state(borrower) == state_t::TERMINATED);
  CHECK(T::grant_depth(0) == 0);
  // 貸し手の GRANT は (OK, YIELDED) で戻る。
  CHECK(T::frame_of(lender)->r0 == (uintptr_t)kernel_error::OK);
  CHECK(T::frame_of(lender)->r1 == (uintptr_t)grant_end::YIELDED);
  T::set_state(lender, state_t::TERMINATED);
  T::make_current(0, 0);
  T::schedule(0);
  drain_retired();
}

static void test_terminated_thread_cannot_lend() {
  const uint32_t a = T::spawn_ready();
  const uint32_t b = T::spawn_ready();
  T::make_current(0, a);
  T::set_state(a, state_t::TERMINATED); // 終わると決まった (公開済み) 状態で貸そうとする
  CHECK(T::do_grant(b, 100000) == kernel_error::NOT_READY);
  CHECK(kernel_instance.current_thread_id() == a);
  CHECK(kernel_instance.thread_state(b) == state_t::READY);
  CHECK(T::grant_depth(0) == 0);
  T::set_state(b, state_t::TERMINATED);
  T::make_current(0, 0);
  T::schedule(0);
  drain_retired();
}

static void test_spawn_waits_for_publish() {
  const uint32_t t = T::spawn_ready(false);
  CHECK(kernel_instance.thread_state(t) == state_t::RESERVED);
  // RESERVED は選ばれず、回収もされない。
  T::make_current(0, 0);
  T::schedule(0);
  CHECK(kernel_instance.thread_state(t) == state_t::RESERVED);
  CHECK(T::thread_stack(t) != 0);
  CHECK(kernel_instance.publish_spawned(t));
  CHECK(kernel_instance.thread_state(t) == state_t::READY);
  CHECK(!kernel_instance.publish_spawned(t)); // 2 度目は無い
  CHECK(!kernel_instance.publish_spawned(0)); // スレッド 0 は公開し直さない
  T::set_state(t, state_t::TERMINATED);
  T::schedule(0);
  drain_retired();
}

// exit_thread: TERMINATED を EXIT より前に書かず、走れる相手が居ない間は戻らない。
static void test_exit_thread_never_returns() {
  const uint32_t self = T::spawn_ready();
  const uint32_t later = T::spawn_ready(false); // まだ走れない
  T::make_current(0, self);
  const uintptr_t self_stack = T::thread_stack(self);
  g_exit_calls = 0;
  g_terminated_seen_at_exit = 0;
  g_wake_thread = later;
  g_time_reads_until_wake = 5; // schedule を 5 周ほど空振りさせてから相手を出す
  lifecycle_host::syscall_hook = exit_hook;
  if (setjmp(g_switched_away) == 0) {
    T::exit_thread();
    CHECK(!"exit_thread returned");
  }
  lifecycle_host::syscall_hook = nullptr;
  g_time_reads_until_wake = -1;
  CHECK(g_exit_calls == 1);
  CHECK(g_terminated_seen_at_exit == 0);
  CHECK(kernel_instance.current_thread_id() == later);
  CHECK(kernel_instance.thread_state(self) == state_t::TERMINATED);
  // 渡した後で初めて回収される (スタックは消去待ちへ)。
  CHECK(T::thread_stack(self) == self_stack);
  T::make_current(0, 0);
  T::set_state(later, state_t::TERMINATED);
  T::schedule(0);
  CHECK(T::thread_stack(self) == 0);
  CHECK(T::block_state(self_stack) == KERNEL_OBJECT::BLOCK_RETIRED);
  drain_retired();
  CHECK(T::block_state(self_stack) == KERNEL_OBJECT::BLOCK_FREE);
}

// 借り手の exit_thread は貸し手へ EXIT する。
static void test_exit_thread_as_borrower() {
  alignas(8) static KERNEL::FRAME lender_frame;
  const uint32_t lender = T::spawn_ready();
  const uint32_t borrower = T::spawn_ready();
  T::make_current(0, lender);
  T::give_frame(lender, &lender_frame);
  CHECK(T::do_grant(borrower, 100000) == kernel_error::OK);
  g_exit_calls = 0;
  g_terminated_seen_at_exit = 0;
  lifecycle_host::syscall_hook = exit_hook;
  if (setjmp(g_switched_away) == 0) {
    T::exit_thread();
    CHECK(!"exit_thread returned");
  }
  lifecycle_host::syscall_hook = nullptr;
  CHECK(g_exit_calls == 1);
  CHECK(g_terminated_seen_at_exit == 0);
  CHECK(kernel_instance.current_thread_id() == lender);
  CHECK(kernel_instance.thread_state(borrower) == state_t::TERMINATED);
  T::set_state(lender, state_t::TERMINATED);
  T::make_current(0, 0);
  T::schedule(0);
  drain_retired();
}

// 前の住人宛ての停止要求は、同じ枠の次の住人を止めない。
static void test_stale_kill_does_not_hit_new_occupant() {
  T::make_current(0, 0);
  const uint32_t old_one = T::spawn_ready();
  const uint32_t old_generation = kernel_instance.thread_generation(old_one);
  // 旧住人が自分で終わり、回収される。
  T::set_state(old_one, state_t::TERMINATED);
  T::schedule(0);
  CHECK(kernel_instance.thread_state(old_one) == state_t::UNINITIALIZED);
  CHECK(kernel_instance.thread_generation(old_one) != old_generation);
  // 同じ枠に次の住人。旗だけが前の世代で残っている (錠の外で読まれた要求の模擬)。
  uint32_t fresh = 0;
  for (int i = 0; i < 32; ++i) {
    fresh = T::spawn_ready();
    if (fresh == old_one) break;
    T::set_state(fresh, state_t::TERMINATED);
    T::schedule(0);
  }
  CHECK(fresh == old_one);
  T::set_kill(fresh, old_generation);
  T::schedule(0);
  CHECK(!T::kill_pending(fresh));
  CHECK(kernel_instance.thread_state(fresh) == state_t::READY);
  CHECK(T::thread_stack(fresh) != 0);
  // 今の世代の要求なら止めて回収し、スタックは消去待ちへ。
  const uintptr_t stack = T::thread_stack(fresh);
  T::set_kill(fresh, kernel_instance.thread_generation(fresh));
  T::schedule(0);
  CHECK(kernel_instance.thread_state(fresh) == state_t::UNINITIALIZED);
  CHECK(T::block_state(stack) == KERNEL_OBJECT::BLOCK_RETIRED);
  CHECK(!T::kill_pending(fresh));
  drain_retired();
}

// ③ 返された記憶は消し終えるまで誰のものでもなく、誰にも貸さない。
static void test_retired_block_not_reused_until_erased() {
  lifecycle_host::dma_available = false;
  const uintptr_t handle = T::allocate(512);
  CHECK(handle != 0);
  wipe_with(handle, 0xA5);
  CHECK(T::retire(handle));
  CHECK(T::block_state(handle) == KERNEL_OBJECT::BLOCK_RETIRED);
  object_error error = object_error::OK;
  CHECK(T::owner_of(handle, error) == KERNEL_OBJECT::NO_OBJECT);
  CHECK(error == object_error::BAD_MEMORY);
  CHECK(!T::retire(handle));  // 二重に返せない
  CHECK(!T::release(handle)); // 消去を飛ばして空きに戻せない
  // 同じ大きさをいくつ借りても、消去待ちの範囲は選ばれない。
  uintptr_t taken[64];
  int count = 0;
  for (; count < 64; ++count) {
    taken[count] = T::allocate(512);
    if (taken[count] == 0) break;
    CHECK(taken[count] != handle);
  }
  for (int i = 0; i < count; ++i) CHECK(T::release(taken[i]));
  // 消去 (CPU) の後は空き。中身は 0。
  T::pump();
  CHECK(T::block_state(handle) == KERNEL_OBJECT::BLOCK_FREE);
  CHECK(T::objects().retired_count == 0);
  CHECK(T::objects().erasing_count == 0);
  const uintptr_t again = T::allocate(T::payload_bytes(handle));
  CHECK(again == handle);
  CHECK(all_zero(again));
  CHECK(T::release(again));
}

// 空きが尽きたら、確保の側で消去待ちを消してから貸す。消去中のものしか無ければ BUSY。
static void test_exhaustion_paths() {
  lifecycle_host::dma_available = false;
  // ヘッダ込みで 2 KiB ちょうどの単位で arena を埋め尽くす。
  // ★2 冪ちょうどにするのは、要求は ceil・空きは floor の階級で引く割り当て器が、
  //   返された同じ大きさのブロックを同じ要求に使えるのは 2 冪のときだけだから
  //   (この試験が見たいのは消去待ちの扱いで、階級の丸めではない)。
  constexpr uintptr_t UNIT = 2048 - sizeof(block);
  static uintptr_t filled[128];
  int count = 0;
  for (; count < 128; ++count) {
    filled[count] = T::allocate(UNIT);
    if (filled[count] == 0) break;
    wipe_with(filled[count], 0x5A);
  }
  CHECK(count > 4 && count < 128);
  object_error error = object_error::OK;
  CHECK(T::objects_allocate(UNIT, error) == 0);
  CHECK(error == object_error::NO_MEMORY); // 待っても空かない
  // 1 つ返す (消去待ち)。確保がその場で消して貸す。中身は 0。
  CHECK(T::retire(filled[0]));
  error = object_error::OK;
  const uintptr_t reused = T::objects_allocate(UNIT, error);
  CHECK(reused == filled[0]);
  if (reused == 0) return;
  CHECK(all_zero(reused));
  filled[0] = reused;
  // DMA で消している最中の 1 つしか無いなら、待たずに MEMORY_BUSY。
  lifecycle_host::dma_available = true;
  lifecycle_host::dma_outcome = 0; // 進行中のまま
  lifecycle_host::dma_target = nullptr;
  CHECK(T::retire(filled[1]));
  T::pump(); // DMA へ渡す
  CHECK(T::dma_channel() >= 0);
  CHECK(T::block_state(filled[1]) == KERNEL_OBJECT::BLOCK_ERASING);
  error = object_error::OK;
  CHECK(T::objects_allocate(UNIT, error) == 0);
  CHECK(error == object_error::MEMORY_BUSY);
  T::pump(); // まだ進行中: 待たずに戻る
  CHECK(T::block_state(filled[1]) == KERNEL_OBJECT::BLOCK_ERASING);
  lifecycle_host::dma_outcome = 1; // 完了
  T::pump();
  CHECK(T::block_state(filled[1]) == KERNEL_OBJECT::BLOCK_FREE);
  CHECK(T::dma_channel() < 0);
  error = object_error::OK;
  const uintptr_t after_dma = T::objects_allocate(UNIT, error);
  CHECK(after_dma == filled[1]);
  if (after_dma == 0) return;
  CHECK(all_zero(after_dma));
  filled[1] = after_dma;
  // 中身を書いた範囲なので、試験の後始末も消去を経て返す。
  lifecycle_host::dma_available = false;
  for (int i = 0; i < count; ++i) CHECK(T::retire(filled[i]));
  drain_retired();
  CHECK(T::objects().retired_count == 0);
  lifecycle_host::dma_target = nullptr;
}

// DMA の異常: 範囲は公開しないまま (RETIRED)、以後は CPU で消す。小さい範囲は DMA に回さない。
static void test_dma_failure_keeps_range_unpublished() {
  lifecycle_host::dma_available = true;
  lifecycle_host::dma_started = 0;
  // 小さい範囲は CPU。
  const uintptr_t small = T::allocate(64);
  wipe_with(small, 0x11);
  CHECK(T::retire(small));
  T::pump();
  CHECK(lifecycle_host::dma_started == 0);
  CHECK(T::block_state(small) == KERNEL_OBJECT::BLOCK_FREE);
  // 大きい範囲は DMA。異常で返る。
  const uintptr_t big = T::allocate(2048);
  wipe_with(big, 0x22);
  CHECK(T::retire(big));
  lifecycle_host::dma_outcome = 2;
  lifecycle_host::dma_target = nullptr;
  const int released_before = lifecycle_host::dma_released;
  T::pump();
  CHECK(lifecycle_host::dma_started == 1);
  CHECK(T::block_state(big) == KERNEL_OBJECT::BLOCK_ERASING);
  T::pump(); // 異常を受け取る
  CHECK(T::block_state(big) == KERNEL_OBJECT::BLOCK_RETIRED);
  CHECK(T::dma_disabled());
  CHECK(T::dma_channel() < 0);
  CHECK(lifecycle_host::dma_released == released_before + 1);
  // 異常の間に誰も借りられない。
  for (int i = 0; i < 8; ++i) {
    const uintptr_t other = T::allocate(2048);
    CHECK(other != big);
    if (other) CHECK(T::release(other));
  }
  // 次は CPU で消す (DMA は使わない)。
  lifecycle_host::dma_outcome = 1;
  T::pump();
  CHECK(lifecycle_host::dma_started == 1);
  CHECK(T::block_state(big) == KERNEL_OBJECT::BLOCK_FREE);
  const uintptr_t again = T::allocate(T::payload_bytes(big));
  CHECK(again == big);
  CHECK(all_zero(again));
  CHECK(T::release(again));
  lifecycle_host::dma_available = false;
}

// 時刻の読み出しの模擬 (exit_thread の空振り回数を数えるのに使う)。
namespace shizuku::lifecycle_host {
void on_time_read() {
  if (g_time_reads_until_wake < 0) return;
  if (g_time_reads_until_wake-- == 0)
    (void)kernel_instance.publish_spawned(g_wake_thread);
}
}  // namespace shizuku::lifecycle_host

int main() {
  (void)core_num_test_access<ARCH::core_num>::make(0);
  kernel_object_instance.init();
  test_exit_publishes_after_switch();
  test_borrower_exit_returns_to_lender();
  test_terminated_thread_cannot_lend();
  test_spawn_waits_for_publish();
  test_exit_thread_never_returns();
  test_exit_thread_as_borrower();
  test_stale_kill_does_not_hit_new_occupant();
  test_retired_block_not_reused_until_erased();
  test_exhaustion_paths();
  test_dma_failure_keeps_range_unpublished();
  if (g_failures != 0) {
    std::fprintf(stderr, "%d check(s) failed\n", g_failures);
    return 1;
  }
  std::puts("thread_lifecycle_test: all checks passed");
  return 0;
}
