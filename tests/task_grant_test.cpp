// 実行権の貸し借り (GRANT / RUN_FOR) の host 試験。
//   実物の dispatch.cpp / thread.cpp / handler.cpp を動かし、SysTick と PendSV の起票だけを偽物にする。
//   時間は run() が進める。期限が来たら実機と同じ順 (timer_expired → pendsv_dispatch) で呼ぶ。
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/object_api.hpp"

#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef NDEBUG
#error "task_grant_test requires assertions"
#endif

namespace shizuku {
KERNEL kernel_instance;
extern KERNEL_OBJECT kernel_object_instance;
}  // namespace shizuku

namespace {
// 偽の SysTick (ダウンカウンタ) と PendSV の起票。
uint32_t g_left = 0;    // 装填した刻みの残り
uint32_t g_armed = 0;   // 装填した値 (0 = 停止中)
uint32_t g_pended = 0;  // pend_context_switch の回数
uint64_t g_now = 1000;  // 板の時刻
uint64_t g_alarm = 0;   // 載っているアラーム (0 = 無し)
bool g_has_alarm = true;
uint32_t g_alarm_writes = 0;  // アラームへ時刻を書いた回数
uint32_t g_kicked = 0;        // 別コアへ知らせた先の bit
void (*g_remaining_hook)() = nullptr;  // 残りを読んだ直後 (カーネルが使う前) に割り込みを入れる
void (*g_oneshot_hook)() = nullptr;    // 装填する直前 (前の刻みがまだ動いている) に割り込みを入れる

// 乱択試験の機械 (下の「割り込みの模型」)。nullptr なら上の単純な偽物を使う。
struct machine;
machine *g_machine = nullptr;
void machine_point();
void machine_oneshot(uint32_t cycles);
void machine_cancel();
uint32_t machine_remaining(bool &wrapped);
void machine_pend();
void machine_alarm(uint64_t deadline_us);
uint64_t machine_time_us();
}  // namespace
uint32_t shizuku_test_core = 0;
void (*shizuku_test_migrate)() = nullptr;
bool shizuku_test_masked = false;
void (*shizuku_test_unmasked)() = nullptr;
namespace {
uint32_t g_irq_enabled = 0;  // 偽の NVIC
uint32_t g_irq_pending = 0;
}  // namespace
bool task_test_irq_attach(uint32_t irq) { return irq != 7; }  // 7 は持ち主がある
void task_test_irq(uint32_t irq, int op) {
  if (op <= 1) g_irq_enabled &= ~(1u << irq);
  if (op == 2) g_irq_enabled |= 1u << irq;
  if (op == 3) g_irq_pending &= ~(1u << irq);
}

extern "C" void shizuku_rv32_return_stub() {}
bool task_test_has_alarm() { return g_has_alarm; }
void task_test_kick(uint32_t core) { g_kicked |= 1u << core; }
void task_test_alarm(uint64_t deadline_us) {
  if (g_machine) return machine_alarm(deadline_us);
  g_alarm = deadline_us;
  ++g_alarm_writes;
}

namespace shizuku::boards {
void esp32_c6::panic(const char *msg) {
  std::fprintf(stderr, "BOARD::panic: %s\n", msg);
  std::abort();
}
void esp32_c6::diag_printf(const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  std::vprintf(fmt, args);
  va_end(args);
}
uintptr_t esp32_c6::unprivileged_floor() { return UINTPTR_MAX; }
bool esp32_c6::try_time_us(uint64_t &out) {
  out = g_now;
  return true;
}
int esp32_c6::dma_claim() { std::abort(); }
void esp32_c6::dma_copy(int, const void *, void *, uint32_t) { std::abort(); }
bool esp32_c6::dma_busy(int) { std::abort(); }
void esp32_c6::dma_release(int) { std::abort(); }
uint64_t esp32_c6::time_us() { return g_machine ? machine_time_us() : g_now; }
uint32_t esp32_c6::cycles_per_us() { return 1; }
}  // namespace shizuku::boards

namespace shizuku::archs {
using host_rv32 = rv32<16, 4, shizuku::chips::esp32_c6::plic_vector_mode>;
template <>
host_rv32::syscall_result host_rv32::syscall(uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t) {
  std::abort();
}
template <>
host_rv32::syscall_result host_rv32::syscall(uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t, uintptr_t,
                                             uintptr_t, uintptr_t) {
  std::abort();
}
}  // namespace shizuku::archs

namespace shizuku::chips::esp32_c6 {
uint32_t plic_vector_mode::cycle_counter_read() { return 0; }
void plic_vector_mode::debug_step(bool) {}
uint32_t plic_vector_mode::debug_reason_take() { return 0; }
uint32_t plic_vector_mode::fault_status() { return 0; }
void plic_vector_mode::fault_status_clear() {}
uintptr_t plic_vector_mode::fault_address() { return 0; }
void plic_vector_mode::timer_oneshot(unsigned int cycles) {
  if (g_machine) return machine_oneshot(cycles);
  if (g_oneshot_hook) g_oneshot_hook();
  g_armed = g_left = cycles;
}
uint32_t plic_vector_mode::timer_remaining(bool &wrapped) {
  if (g_machine) return machine_remaining(wrapped);
  const uint32_t left = g_left;
  if (g_remaining_hook) g_remaining_hook();
  return left;
}
void plic_vector_mode::timer_cancel() {
  if (g_machine) return machine_cancel();
  g_armed = g_left = 0;
}
void plic_vector_mode::pend_context_switch() {
  if (g_machine) return machine_pend();
  ++g_pended;
}
template <>
bool plic_vector_mode::faulted_in_thread_mode<shizuku::ARCH::context_t>(
    const shizuku::ARCH::context_t &) {
  return true;
}
#if defined(SHIZUKU_C6_UMODE)
uintptr_t plic_vector_mode::kstack_top() { return 0x40812000u; }
void plic_vector_mode::switch_object_pmp(uint32_t) {}
bool plic_vector_mode::is_kstack_address(uintptr_t) { return false; }
uintptr_t plic_vector_mode::kstack_limit() { return 0; }
bool plic_vector_mode::thread_stack_bounds(uintptr_t &base, uintptr_t &limit) {
  base = limit = 0;
  return false;
}
bool plic_vector_mode::user_stack_bounds(uint32_t, uintptr_t &base, uintptr_t &limit) {
  base = limit = 0;
  return false;
}
template <class Context, class Frame>
void plic_vector_mode::enter_u_object(Context &, Frame &, uint32_t) {}
template void plic_vector_mode::enter_u_object<shizuku::ARCH::context_t, shizuku::ARCH::exception_frame_t>(
    shizuku::ARCH::context_t &, shizuku::ARCH::exception_frame_t &, uint32_t);
#endif
}  // namespace shizuku::chips::esp32_c6

using namespace shizuku;

// task 時計と貸し出しの記録を直接読み書きする口 (kernel.hpp の friend)。
struct shizuku::selftest::task_test_access {
  static KERNEL::task_state &task() { return kernel_instance.current_task(0); }
  // bootstrap を通らないので、起点のスレッドを走行中にする。
  static void boot_thread0() { kernel_instance.m_threads[0].thread.set_state(KERNEL::THREAD::state_t::RUNNING); }
  static KERNEL::task_state &task(uint32_t priority) { return kernel_instance.m_tasks[0][priority]; }
  static KERNEL::lend_record &record(uint32_t thread) { return kernel_instance.m_lend[thread]; }
  static uint32_t &current_of(uint32_t core) { return kernel_instance.m_current[core]; }
  static bool table_held(uint32_t core) { return kernel_instance.m_table_held[core]; }
  // arena を試験の記憶に張り、オブジェクト APP にメソッド 0 を 1 つ持たせる。
  static void kobj_arenas(void *stack, uintptr_t stack_bytes, void *book, uintptr_t book_bytes) {
    auto &k = kernel_object_instance;
    for (auto &held : k.m_thread_stack) held = 0;  // 前の場面の arena は使わない
    for (auto &held : k.m_thread_ledger) held = 0;
    k.arena_init(k.m_objects_arena, (uintptr_t)stack, stack_bytes);
    k.arena_init(k.m_bookkeeping, (uintptr_t)book, book_bytes);
    k.m_objects[KERNEL_OBJECT::ROOT_OBJECT].created = true;
    k.m_objects[KERNEL_OBJECT::ROOT_OBJECT].methods[0] = (KERNEL_OBJECT::method_t)0x42050000u;
  }
  // thread にスタックを持たせる (spawn_method が持たせるのと同じ形)。
  static bool give_stack(uint32_t thread, uintptr_t bytes) {
    auto &k = kernel_object_instance;
    k.m_thread_stack[thread] = k.arena_allocate(k.m_objects_arena, bytes, KERNEL_OBJECT::ROOT_OBJECT);
    return k.m_thread_stack[thread] != 0;
  }
  static void fill_stack_arena() {
    auto &k = kernel_object_instance;
    while (k.arena_allocate(k.m_objects_arena, STACK_BYTES, KERNEL_OBJECT::ROOT_OBJECT) != 0) {
    }
  }
  // 2 つの arena に、あと何個ずつ取れるか (数えたら返す)。
  static uint32_t free_blocks(bool stack) {
    auto &k = kernel_object_instance;
    auto &arena = stack ? k.m_objects_arena : k.m_bookkeeping;
    const uintptr_t bytes = stack ? STACK_BYTES : 256;
    uintptr_t taken[128];
    uint32_t n = 0;
    while (n < 128 && (taken[n] = k.arena_allocate(arena, bytes, KERNEL_OBJECT::ROOT_OBJECT)) != 0)
      ++n;
    for (uint32_t i = n; i != 0; --i) assert(k.arena_release(arena, taken[i - 1]));
    return n;
  }
  static uintptr_t stack_of(uint32_t thread) { return kernel_object_instance.m_thread_stack[thread]; }
  static uintptr_t spawn(object_error &error) {
    return kernel_object_instance.spawn_method(KERNEL_OBJECT::ROOT_OBJECT, 0, 0, error);
  }
  static constexpr uintptr_t STACK_BYTES = KERNEL_OBJECT::THREAD_STACK_BYTES;
  static void irq_reset() { shizuku_test_unmasked = nullptr; }
  // request は呼び手の stack (give_stack した領域) に置いて渡す。
  static uintptr_t register_irq(uintptr_t request, object_error &error) {
    return kernel_object_instance.register_irq(request, error);
  }
  static uintptr_t create_task_call(uintptr_t request, object_error &error) {
    return kernel_object_instance.create_task(request, error);
  }
  static bool create_receiver_capped(uint32_t priority, uint32_t cap, uint32_t period,
                                     object_error &error) {
    return kernel_object_instance.create_receiver(priority, cap, period, error);
  }
  static uint32_t donations() { return kernel_instance.m_donations[0]; }
  static uint32_t donor() { return kernel_instance.m_donor[0]; }
  static uint32_t armed() { return kernel_instance.m_armed[0]; }
  static bool requested() { return kernel_instance.m_task_requests[0] != 0; }
  static KERNEL::irq_source &source(uint32_t id) { return kernel_instance.m_sources[0][id]; }
  static KERNEL::task_queue &queue(uint32_t priority) { return kernel_instance.m_queue[0][priority]; }
  static bool create_receiver(uint32_t priority, object_error &error) {
    return kernel_object_instance.create_receiver(priority, 0, 0, error);
  }
};
using task_access = shizuku::selftest::task_test_access;

namespace {
using state_t = KERNEL::THREAD::state_t;

constexpr uint32_t THREADS = 32;
constexpr uint32_t APP = KERNEL_OBJECT::ROOT_OBJECT;
constexpr uint32_t KOBJ = KERNEL_OBJECT::KERNEL_OBJECT_ID;
constexpr uintptr_t HANDLER_ENTRY = 0x42010000u;
constexpr uint32_t YIELDED = (uint32_t)grant_end::YIELDED;
constexpr uint32_t EXPIRED = (uint32_t)grant_end::EXPIRED;

alignas(8) uint8_t thread_storage[KERNEL::thread_record_bytes() * THREADS];
alignas(8) KERNEL::call_ledger_entry ledgers[THREADS][8];
alignas(16) uint8_t stacks[THREADS][1024];
KERNEL::FRAME frame0;

// 走るスレッド 0 と、READY のスレッド 1..31 (どれも非 kernel object の特権スレッド) を作り直す。
// 前の場面が貸し出しを残していると次の場面が汚れるので、空であることを先に確かめる。
void reset() {
  assert(!kernel_instance.grant_active());
  // 前の試験は優先度 0 の起点のスレッドに戻して終わる。
  assert(kernel_instance.task_priority() == 0 && kernel_instance.current_thread_id() == 0);
  kernel_instance.set_thread_storage(thread_storage, sizeof(thread_storage));
  kernel_instance.set_object_handler(HANDLER_ENTRY, KOBJ);
  kernel_instance.set_thread_ledger(0, ledgers[0], 8, APP, (uint32_t)object_kind::PLAIN, KOBJ,
                                    HANDLER_ENTRY);
  kernel_instance.thread_context(0)->sp = &frame0;
  kernel_instance.thread_context(0)->privileged = true;
  shizuku::selftest::task_test_access::boot_thread0();
  for (uint32_t i = 1; i < THREADS; ++i) {
    KERNEL::spawn_request request{};
    request.entry_pc = 0x42050000u;
    request.stack_base = (uintptr_t)stacks[i];
    request.stack_bytes = sizeof(stacks[i]);
    request.object_id = APP;
    request.parent_handler_object = KOBJ;
    request.parent_handler_entry = HANDLER_ENTRY;
    request.ledger = ledgers[i];
    request.ledger_capacity = 8;
    const auto spawned = kernel_instance.spawn(request);
    assert(spawned.error == kernel_error::OK && spawned.thread == i);
  }
  g_left = g_armed = g_pended = 0;
  g_now = 1000;
  g_alarm = 0;
  g_has_alarm = true;
  g_alarm_writes = 0;
  g_kicked = 0;
  g_irq_enabled = g_irq_pending = 0;
  shizuku_test_unmasked = nullptr;
}

uint32_t current() { return kernel_instance.current_thread_id(); }
KERNEL::CONTEXT *context(uint32_t id) { return kernel_instance.thread_context(id); }
KERNEL::FRAME &frame(uint32_t id) { return *context(id)->sp; }
state_t state(uint32_t id) { return kernel_instance.thread_state(id); }

struct reply {
  uint32_t error, value;
};
reply reply_of(uint32_t id) { return {(uint32_t)frame(id).a0, (uint32_t)frame(id).a1}; }

// 走っているスレッドが trap を撃つ。
void trap(uintptr_t a0, uintptr_t a1 = 0, uintptr_t a2 = 0) {
  auto *ctx = context(current());
  ctx->sp->a0 = a0;
  ctx->sp->a1 = a1;
  ctx->sp->a2 = a2;
  kernel_instance.svc_dispatch(ctx);
}

reply run_for(uint32_t target, uint32_t cycles) {
  const uint32_t self = current();
  trap((uintptr_t)object_api::RUN_FOR, target, cycles);
  return reply_of(self);
}

void yield() { trap((uintptr_t)object_api::YIELD); }

// kernel object の primitive を撃つ (撃つ間だけ走っているスレッドに kernel object を名乗らせる)。
reply primitive_from_current(primitive number, uint32_t target, uint32_t cycles = 0) {
  const uint32_t self = current();
  kernel_instance.set_thread_ledger(self, ledgers[self], 8, KOBJ,
                                    (uint32_t)object_kind::KERNEL_OBJECT, KOBJ, HANDLER_ENTRY);
  trap((uintptr_t)number, target, cycles);
  const reply result = reply_of(self);
  kernel_instance.set_thread_ledger(self, ledgers[self], 8, APP, (uint32_t)object_kind::PLAIN, KOBJ,
                                    HANDLER_ENTRY);
  return result;
}
// 期限なしの貸し出し。
reply switch_to(uint32_t target) { return primitive_from_current(primitive::SWITCH, target); }

void pendsv() { kernel_instance.pendsv_dispatch(context(current())); }

// 走っているスレッドが cycles だけ走る。刻みを撃ち切るたびに SysTick が入り、起票されれば PendSV が走る。
void run(uint32_t cycles) {
  while (cycles != 0) {
    if (g_armed == 0) return;  // タイマ停止中は時計も進まない
    const uint32_t step = cycles < g_left ? cycles : g_left;
    g_left -= step;
    cycles -= step;
    if (g_left == 0) {
      const uint32_t before = g_pended;
      kernel_instance.timer_expired();
      if (g_pended != before) {
        pendsv();
        return;
      }
    }
  }
}

// 0 → 1 → … → depth と貸す。level i (i → i+1) の量は cycles(i)。
template <class Cycles> void lend_chain(uint32_t depth, Cycles cycles) {
  for (uint32_t i = 0; i < depth; ++i) {
    assert(current() == i);
    run_for(i + 1, cycles(i));
    assert(current() == i + 1);
    assert(state(i) == state_t::WAIT_GRANT && state(i + 1) == state_t::RUNNING);
  }
}

// chain が 0 まで戻っていて、借り手がみな READY に戻っている。
void assert_all_returned(uint32_t depth) {
  assert(current() == 0 && !kernel_instance.grant_active());
  assert(state(0) == state_t::RUNNING);
  for (uint32_t i = 1; i <= depth; ++i) assert(state(i) == state_t::READY);
  assert(g_armed == 0);
}

// 段数 depth の貸し借りと期限切れ。内側ほど 1000 ずつ短いので、期限は 1 段ずつ順に来る。
void nested_expiry(uint32_t depth) {
  reset();
  lend_chain(depth, [](uint32_t i) { return 100000u - 1000u * i; });
  for (uint32_t level = depth; level > 0; --level) {
    assert(current() == level && kernel_instance.grant_lender() == level - 1);
    // 一番内側の残りは 100000 - 1000*(level-1) から、ここまでに使った分を引いた値。
    run(level == depth ? 100000u - 1000u * (depth - 1) - 1 : 999);
    assert(current() == level);  // 期限の 1 クロック前はまだ借り手
    run(1);
    assert(current() == level - 1);
    assert(reply_of(level - 1).error == (uint32_t)object_error::OK &&
           reply_of(level - 1).value == EXPIRED);
    assert(state(level) == state_t::READY && state(level - 1) == state_t::RUNNING);
  }
  assert_all_returned(depth);
  std::printf("  nested expiry depth %u: PASS\n", depth);
}

// 段数 depth を YIELD で順に返す。
void nested_yield(uint32_t depth) {
  reset();
  lend_chain(depth, [](uint32_t) { return 100000u; });
  for (uint32_t level = depth; level > 0; --level) {
    assert(current() == level);
    yield();
    assert(current() == level - 1);
    assert(reply_of(level - 1).value == YIELDED);
    assert(state(level) == state_t::READY);
  }
  assert_all_returned(depth);
  std::printf("  nested yield depth %u: PASS\n", depth);
}

// 内側の貸し出しは外側の残りを超えない (又貸しで延長できない)。無制限の内側も外側の期限で戻る。
void inner_never_exceeds_outer() {
  reset();
  run_for(1, 5000);
  assert(g_armed == 5000);
  run(1000);
  run_for(2, 1000000);
  assert(current() == 2 && g_armed == 4000);  // 外側の残り
  switch_to(3);
  assert(current() == 3 && g_armed == 4000);  // 無制限で貸しても外側の期限を継ぐ
  run(3999);
  assert(current() == 3);
  run(1);
  assert_all_returned(3);
  for (uint32_t lender : {0u, 1u, 2u})
    assert(reply_of(lender).value == EXPIRED);
  std::printf("  inner never exceeds outer: PASS\n");
}

// 同じ期限の段が depth 段重なっても、1 回の期限切れで全部戻る。
void same_deadline(uint32_t depth) {
  reset();
  lend_chain(depth, [](uint32_t i) { return i == 0 ? 5000u : 1000000u; });
  run(5000);
  assert(g_pended == 1);  // 期限切れは 1 回だけ
  assert_all_returned(depth);
  for (uint32_t lender = 0; lender < depth; ++lender) assert(reply_of(lender).value == EXPIRED);
  std::printf("  same deadline depth %u unwinds at once: PASS\n", depth);
}

// task 時計が 2^32 をまたいでも、期限の前後は変わらない。
void clock_wraps() {
  reset();
  task_access::task().used = 0xFFFFF000u;  // あと 4096 で折り返す
  run_for(1, 20000);
  yield();                             // 時計は折り返し前、期限は折り返した先
  assert_all_returned(1);
  assert(reply_of(0).value == YIELDED);
  run_for(1, 19000);
  run_for(2, 100);
  yield();
  assert(current() == 1);              // 外側は切れていない
  yield();
  task_access::task().used = 0xFFFFF000u;
  run_for(1, 20000);
  run(1000);
  run_for(2, 10000);
  assert(task_access::record(1).deadline < 0x80000000u);  // 期限は折り返した先
  run(9999);
  assert(current() == 2);
  run(1);
  assert(current() == 1 && reply_of(1).value == EXPIRED);
  assert(task_access::task().used < 0x80000000u);  // 時計も折り返した
  run(8999);
  assert(current() == 1);
  run(1);
  assert_all_returned(2);
  assert(reply_of(0).value == EXPIRED);
  std::printf("  task clock wraps past 2^32: PASS\n");
}

// 2^31-1 を超える量は 2^31-1 に丸める (符号付きの差で比べるため)。
void huge_amount_is_clamped() {
  for (uint32_t asked : {0x7FFFFFFFu, 0x80000000u, 0xFFFFFFFFu}) {
    reset();
    assert(run_for(1, asked).error == (uint32_t)object_error::OK);
    assert(current() == 1 && g_armed == 0x7FFFFFFFu);
    run(0x7FFFFFFEu);
    assert(current() == 1);
    run(1);
    assert_all_returned(1);
  }
  std::printf("  amounts above 2^31-1 are clamped: PASS\n");
}

// 祖先へ貸す = そこまで返す。渡した量は使わず、新しい段は積まない。
void lend_to_ancestor() {
  reset();
  lend_chain(3, [](uint32_t) { return 100000u; });
  const reply done = switch_to(1);
  assert(done.error == (uint32_t)kernel_error::OK);
  assert(current() == 1 && state(1) == state_t::RUNNING);
  assert(kernel_instance.grant_active() && kernel_instance.grant_lender() == 0);
  assert(state(0) == state_t::WAIT_GRANT && state(2) == state_t::READY && state(3) == state_t::READY);
  assert(reply_of(1).value == YIELDED && reply_of(2).value == YIELDED);
  yield();
  assert_all_returned(3);

  // 量が下限未満でも祖先へは返る (借り直しではないので量の検査をしない)。
  reset();
  lend_chain(2, [](uint32_t) { return 100000u; });
  assert(primitive_from_current(primitive::GRANT, 0, 1).error == (uint32_t)kernel_error::OK);
  assert_all_returned(2);
  std::printf("  lend to ancestor returns up to it: PASS\n");
}

// 祖先まで返した時点でその祖先の持ち時間が切れていれば、もう 1 段外へ戻る。
// そこに時間が残っているなら、そこで止まる (起点まで抜けない)。
void lend_to_expired_ancestor() {
  reset();
  switch_to(1);      // 0 → 1 は期限なし
  run_for(2, 5000);  // 1 → 2 に 5000
  switch_to(3);      // 2 → 3 は同じ期限を継ぐ
  g_left = 0;        // 刻みは撃ち切ったが PendSV はまだ
  switch_to(2);      // 3 → 祖先 2
  assert(current() == 1 && state(1) == state_t::RUNNING);
  assert(kernel_instance.grant_active() && kernel_instance.grant_lender() == 0);
  assert(state(0) == state_t::WAIT_GRANT && state(2) == state_t::READY && state(3) == state_t::READY);
  assert(reply_of(2).value == YIELDED);  // 祖先 2 までは「返した」
  assert(reply_of(1).value == EXPIRED);  // その先は期限切れ
  yield();
  assert_all_returned(3);
  std::printf("  lend to an expired ancestor stops at the first level with time left: PASS\n");
}

// デバッガの resume は、鎖の中のスレッドを READY にしない (READY は誰でも claim できる)。
void resume_in_chain() {
  // 待っている貸し手を止めて再開する。
  reset();
  lend_chain(2, [](uint32_t) { return 100000u; });
  kernel_instance.suspend(1);
  assert(state(1) == state_t::SUSPENDED);
  kernel_instance.resume(1);
  assert(state(1) == state_t::WAIT_GRANT);
  assert(!kernel_instance.terminate_if_idle(1));  // READY からの CAS (claim と同じ入口) が通らない
  yield();
  yield();
  assert_all_returned(2);

  // 走っている借り手を止めて再開する (止まるのは選ばれないことだけで、CPU は持ったまま)。
  reset();
  lend_chain(2, [](uint32_t) { return 100000u; });
  kernel_instance.suspend(2);
  kernel_instance.resume(2);
  assert(state(2) == state_t::RUNNING);
  yield();
  assert(state(2) == state_t::READY);
  yield();
  assert_all_returned(2);

  // 止められた貸し手へ戻ると、その場で走る (D54)。その後の resume も READY にしない。
  reset();
  lend_chain(2, [](uint32_t) { return 100000u; });
  kernel_instance.suspend(1);
  yield();
  assert(current() == 1 && state(1) == state_t::SUSPENDED);
  kernel_instance.resume(1);
  assert(state(1) == state_t::RUNNING);
  yield();
  assert_all_returned(2);

  // 鎖の外で止めたスレッドは、今までどおり READY に戻る。
  reset();
  kernel_instance.suspend(3);
  kernel_instance.resume(3);
  assert(state(3) == state_t::READY);
  // 鎖から抜けた借り手も同じ。
  run_for(3, 100000);
  yield();
  kernel_instance.suspend(3);
  kernel_instance.resume(3);
  assert(state(3) == state_t::READY);
  std::printf("  resume never makes a thread in a lend chain claimable: PASS\n");
}


// 走っているスレッドに kind を名乗らせる。
void set_kind(uint32_t self, object_kind kind) {
  kernel_instance.set_thread_ledger(self, ledgers[self], 8, APP, (uint32_t)kind, KOBJ, HANDLER_ENTRY);
}

// 共有表の錠を持つ間は期限が来ても乗り換えず、外した後の見回りで乗り換える。
// 錠は実物の KERNEL_OBJECT::table_lock を取る。
void table_lock_defers_preemption() {
  reset();
  run_for(1, 5000);
  kernel_object_instance.table_lock();
  run(5000);
  assert(g_pended == 1 && current() == 1 && kernel_instance.grant_active());
  run(100000);  // 持っている間は何度来ても見送る
  assert(current() == 1 && state(1) == state_t::RUNNING && state(0) == state_t::WAIT_GRANT);
  kernel_object_instance.table_unlock();
  run(8192);
  assert_all_returned(1);
  assert(reply_of(0).value == EXPIRED);
  std::printf("  held table lock defers, then switches after unlock: PASS\n");
}

// kernel object の実行中でも錠の外なら期限で取り上げる。取り上げたスレッドはどのコアにも固定しない。
void kernel_object_is_preemptible_and_not_pinned() {
  reset();
  run_for(1, 5000);
  set_kind(1, object_kind::KERNEL_OBJECT);
  run(5000);
  assert_all_returned(1);
  assert(task_access::record(1).flags == 0 && task_access::record(1).owner == 0);  // 固定の印は無い
  assert(run_for(1, 5000).error == (uint32_t)object_error::OK && current() == 1);
  yield();
  assert_all_returned(1);
  std::printf("  kernel object thread is preempted and not pinned: PASS\n");
}

// HANDLER の実行中は見送る。内側だけに短い猶予が付き、外側が同じ期限なら外すときに続けて切れる。
void handler_defers_then_cascades() {
  reset();
  run_for(1, 5000);
  run_for(2, 1000000);  // 外側と同じ期限
  set_kind(2, object_kind::HANDLER);
  run(5000);
  assert(current() == 2 && g_armed == 8192);
  run(8192);
  assert(current() == 2 && g_armed == 8192);
  set_kind(2, object_kind::PLAIN);
  run(8192);
  assert_all_returned(2);
  assert(reply_of(0).value == EXPIRED && reply_of(1).value == EXPIRED);
  std::printf("  handler defers, then all expired levels unwind: PASS\n");
}

// ---- 段 2: 複数の task と横取り ----------------------------------------------
uint32_t priority() { return kernel_instance.task_priority(); }

// thread を根にする task を作る (まだ走らない)。
void create_task(uint32_t prio, uint32_t thread) {
  assert(kernel_instance.task_create(prio, thread) == kernel_error::OK);
  assert(state(thread) == state_t::PREEMPTED);
}
// 起こして、起票された PendSV を走らせる。
void ready_task(uint32_t prio) {
  const uint32_t before = g_pended;
  assert(kernel_instance.task_ready(prio) == kernel_error::OK && g_pended == before + 1);
  pendsv();
}
// 高い task の根が待ちに入る。
void wait_task() {
  const uint32_t before = g_pended;
  yield();
  assert(g_pended == before + 1);
  pendsv();
}

// 横取りは下の task の鎖をそのまま止める: 残り時間は減らず、再開後に同じだけ走れる。
void preemption_freezes_the_lower_task() {
  reset();
  create_task(5, 10);
  run_for(1, 20000);
  run_for(2, 10000);
  run(3000);
  ready_task(5);
  assert(priority() == 5 && current() == 10 && state(10) == state_t::RUNNING);
  assert(state(2) == state_t::PREEMPTED && state(1) == state_t::WAIT_GRANT && state(0) == state_t::WAIT_GRANT);
  assert(!kernel_instance.grant_active() && g_armed == 0);
  // 高い task の中の貸し借りと期限切れは、下の task の時計を動かさない。
  run_for(11, 40000);
  run(40000);
  assert(current() == 10 && reply_of(10).value == EXPIRED && state(11) == state_t::READY);
  wait_task();
  assert(priority() == 0 && current() == 2 && state(2) == state_t::RUNNING);
  assert(state(10) == state_t::PREEMPTED);
  assert(kernel_instance.grant_lender() == 1 && g_armed == 7000);
  run(6999);
  assert(current() == 2);
  run(1);
  assert(current() == 1 && reply_of(1).value == EXPIRED && g_armed == 10000);
  run(10000);
  assert_all_returned(2);
  std::printf("  preemption freezes the lower task's chain and clock: PASS\n");
}

// 別の task のスレッド (降りている、貸して待っている) は取れない。resume も READY にしない。
void other_task_threads_cannot_be_taken() {
  reset();
  create_task(5, 10);
  run_for(1, 100000);
  run_for(2, 100000);
  ready_task(5);
  for (uint32_t target : {0u, 1u, 2u}) {
    assert(run_for(target, 5000).error != (uint32_t)object_error::OK && current() == 10);
    assert(switch_to(target).error != (uint32_t)kernel_error::OK && current() == 10);
  }
  kernel_instance.suspend(2);
  kernel_instance.resume(2);
  assert(state(2) == state_t::PREEMPTED);
  assert(!kernel_instance.terminate_if_idle(2));
  kernel_instance.suspend(1);
  kernel_instance.resume(1);
  assert(state(1) == state_t::WAIT_GRANT);
  wait_task();
  // 下の task の番では、高い task の降りている根を取れない。
  assert(run_for(10, 5000).error != (uint32_t)object_error::OK && current() == 2);
  kernel_instance.suspend(10);
  kernel_instance.resume(10);
  assert(state(10) == state_t::PREEMPTED);
  yield();
  yield();
  assert_all_returned(2);
  std::printf("  threads of another task cannot be claimed or lent to: PASS\n");
}

// 選ぶのは走れる中で一番高い task。待ちの前に起こされた分は失われない。
void highest_ready_task_runs() {
  reset();
  create_task(1, 10);
  create_task(4, 11);
  create_task(7, 12);
  ready_task(4);
  assert(priority() == 4 && current() == 11);
  ready_task(1);
  assert(priority() == 4 && current() == 11);
  ready_task(7);
  assert(priority() == 7 && current() == 12 && state(11) == state_t::PREEMPTED);
  ready_task(7);  // 走っている間に起こされた
  wait_task();    // 1 回目の待ちはそれで打ち消される
  assert(priority() == 7 && current() == 12);
  wait_task();
  assert(priority() == 4 && current() == 11);
  wait_task();
  assert(priority() == 1 && current() == 10);
  wait_task();
  assert(priority() == 0 && current() == 0 && state(0) == state_t::RUNNING);
  assert(state(10) == state_t::PREEMPTED && state(11) == state_t::PREEMPTED && state(12) == state_t::PREEMPTED);
  std::printf("  the highest ready task runs, no wakeup is lost: PASS\n");
}

// 錠を持つ間は横取りせず、放した所で起票し直す。起票が落ちても 8192 クロックの見直しが拾う。
void table_lock_defers_task_switch() {
  reset();
  create_task(3, 10);
  kernel_object_instance.table_lock();
  ready_task(3);
  assert(priority() == 0 && current() == 0 && g_armed == 8192);
  uint32_t before = g_pended;
  run(8192);  // 保険の見直し。まだ持っているので載せない
  assert(g_pended == before + 1 && priority() == 0 && g_armed == 8192);
  before = g_pended;
  kernel_object_instance.table_unlock();
  assert(g_pended == before + 1);  // 放した所で起票する
  pendsv();
  assert(priority() == 3 && current() == 10 && g_armed == 0);
  before = g_pended;
  kernel_object_instance.table_lock();
  kernel_object_instance.table_unlock();
  assert(g_pended == before);  // 見送りが無ければ起票しない
  wait_task();
  assert(priority() == 0 && current() == 0);
  std::printf("  held table lock defers a task switch until unlock: PASS\n");
}

// HANDLER の中も横取りしない。出た後の見直しで載る。
void handler_defers_task_switch() {
  reset();
  create_task(3, 10);
  set_kind(0, object_kind::HANDLER);
  ready_task(3);
  assert(priority() == 0 && g_armed == 8192);
  set_kind(0, object_kind::PLAIN);
  run(8192);
  assert(priority() == 3 && current() == 10);
  wait_task();
  assert(priority() == 0 && current() == 0 && g_armed == 0);
  std::printf("  handler defers a task switch: PASS\n");
}

// デバッガが高い task の走行中スレッドを止めたら task ごと止まり、resume で戻る。
void debugger_stop_holds_the_task() {
  reset();
  create_task(3, 10);
  ready_task(3);
  kernel_instance.debug_dispatch(context(current()));
  assert(priority() == 0 && current() == 0 && state(10) == state_t::SUSPENDED);
  kernel_instance.task_ready(3);  // 起こしても、止まっている間は resume でない限り載せない
  kernel_instance.resume(10);
  assert(state(10) == state_t::PREEMPTED);
  pendsv();
  assert(priority() == 3 && current() == 10 && state(10) == state_t::RUNNING);

  // 降りている間に止められた task は載せない。
  wait_task();
  kernel_instance.suspend(10);
  ready_task(3);
  assert(priority() == 0 && current() == 0 && state(10) == state_t::SUSPENDED);
  kernel_instance.resume(10);
  pendsv();
  assert(priority() == 3 && current() == 10);

  // 止められた貸し手へ返るときも task ごと止まり、下の task が走る。
  run_for(11, 100000);
  kernel_instance.suspend(10);
  yield();
  assert(current() == 10 && state(10) == state_t::SUSPENDED);
  pendsv();
  assert(priority() == 0 && current() == 0);
  kernel_instance.resume(10);
  pendsv();
  assert(priority() == 3 && current() == 10 && state(10) == state_t::RUNNING);
  wait_task();
  assert(priority() == 0 && current() == 0);
  std::printf("  a stopped thread holds its task until resume: PASS\n");
}

// 高い task の根が終わる / fault すると task は廃止され、下の task が続きから走る。
void task_root_exit_and_fault() {
  reset();
  create_task(3, 10);
  create_task(4, 11);
  ready_task(3);
  kernel_instance.fault_dispatch(context(current()));
  assert(priority() == 0 && current() == 0 && state(10) == state_t::TERMINATED);
  assert(kernel_instance.task_ready(3) == kernel_error::BAD_REQUEST);
  ready_task(4);
  kernel_instance.terminate(11);
  pendsv();
  assert(priority() == 0 && current() == 0);
  assert(kernel_instance.task_ready(4) == kernel_error::BAD_REQUEST);
  std::printf("  a task whose root ends is retired: PASS\n");
}
// ---- 段 3: 上限と補充、眠り、アラーム -----------------------------------------
auto &task_of(uint32_t prio) { return shizuku::selftest::task_test_access::task(prio); }
void alarm_at(uint64_t now) {  // 時刻を進めてアラームを撃つ
  assert(g_alarm != 0);
  g_now = now;
  const uint32_t before = g_pended;
  kernel_instance.task_alarm_fired();
  assert(g_pended == before + 1);
  pendsv();
}
void create_capped_task(uint32_t prio, uint32_t thread, uint32_t cap, uint32_t period) {
  create_task(prio, thread);
  assert(kernel_instance.task_set_limit(prio, cap, period) == kernel_error::OK);
  ready_task(prio);
}

// 上限 Q を使い切った task は止まり、下の task が残り (T − Q) を使う。周期の頭で全量戻る。
void cap_stops_the_task_until_the_next_period() {
  reset();
  g_now = 1000;
  create_capped_task(3, 10, 30000, 1000);
  assert(priority() == 3 && current() == 10 && g_armed == 30000 && g_alarm == 2000);
  run(29999);
  assert(priority() == 3);
  run(1);
  assert(priority() == 0 && current() == 0 && state(10) == state_t::PREEMPTED);
  assert(task_of(3).left == 0 && g_armed == 0 && g_alarm == 2000);
  alarm_at(1999);
  assert(priority() == 0 && task_of(3).left == 0);
  alarm_at(2000);
  assert(priority() == 3 && current() == 10 && task_of(3).left == 30000 && g_armed == 30000);
  // 何周期も遅れても全量 1 回分で、次の頭は周期の格子の上。
  run(30000);
  alarm_at(7500);
  assert(task_of(3).left == 30000 && task_of(3).replenish_us == 8000);
  wait_task();
  assert(priority() == 0);
  std::printf("  a capped task stops at Q and is refilled at the period: PASS\n");
}

// 上限は実際に走った分を引く。見送り中の巻き戻し (LEND_GRACE) は left を戻さず、超過は持ち越す。
void deferred_time_is_charged_to_the_cap() {
  reset();
  g_now = 1000;
  create_capped_task(3, 10, 30000, 1000);
  run_for(11, 10000);
  kernel_object_instance.table_lock();
  run(10000);  // 期限切れを見送る: used は巻き戻すが left は戻らない
  assert(current() == 11 && task_of(3).left == 20000);
  run(8192);
  run(8192);
  assert(task_of(3).left == 20000 - 16384);
  run(3616);  // 使い切った
  assert(priority() == 3 && task_of(3).left == 0 && g_armed == 8192);
  run(8192);  // 錠の間は走り続け、超過は負で残る
  assert(priority() == 3 && task_of(3).left == -8192);
  kernel_object_instance.table_unlock();
  pendsv();
  assert(priority() == 0 && current() == 0);
  alarm_at(2000);
  assert(priority() == 3 && task_of(3).left == 30000 - 8192);
  if (current() == 11) yield();  // 期限切れの前なら借り手が走っている
  assert(current() == 10);
  wait_task();
  assert(priority() == 0);
  std::printf("  time run while deferred is charged to the cap and carried: PASS\n");
}

// 貸した先で使った分も task の上限から引く。止まった task の鎖は補充まで凍る。
void cap_covers_the_whole_chain() {
  reset();
  g_now = 1000;
  create_capped_task(3, 10, 30000, 1000);
  run_for(11, 100000);
  assert(g_armed == 30000);
  run(30000);
  assert(priority() == 0 && state(11) == state_t::PREEMPTED && state(10) == state_t::WAIT_GRANT);
  alarm_at(2000);
  assert(priority() == 3 && current() == 11 && kernel_instance.grant_lender() == 10);
  assert(g_armed == 30000);
  yield();
  assert(current() == 10);
  wait_task();
  assert(priority() == 0);
  std::printf("  the cap covers borrowed time and freezes the chain: PASS\n");
}

// task の根の眠りは回らない。締切のアラームで起き、早い起こしでも起きる。
void sleeping_root_wakes_on_the_alarm() {
  reset();
  g_now = 1000;
  create_task(3, 10);
  create_task(5, 11);
  ready_task(3);
  uint32_t before = g_pended;
  assert(kernel_instance.task_sleep(5000) && g_pended == before + 1);
  pendsv();
  assert(priority() == 0 && current() == 0 && g_alarm == 5000);
  ready_task(5);
  assert(kernel_instance.task_sleep(4000));
  pendsv();
  assert(priority() == 0 && g_alarm == 4000);  // 一番早い締切を載せる
  alarm_at(4000);
  assert(priority() == 5 && current() == 11);
  wait_task();  // YIELD で待ちに入ると前の締切は引き継がない
  assert(priority() == 0 && g_alarm == 5000 && task_of(5).wake_us == 0);
  alarm_at(4999);
  assert(priority() == 0);
  alarm_at(5000);
  assert(priority() == 3 && current() == 10 && g_alarm == 0);
  assert(kernel_instance.task_sleep(9000));
  pendsv();
  ready_task(3);
  assert(priority() == 3 && g_alarm == 0 && task_of(3).wake_us == 0);
  wait_task();
  assert(priority() == 0 && current() == 0);
  std::printf("  a sleeping task root wakes on the alarm: PASS\n");
}

// 板にアラームが無ければ上限も眠りも断り、今までの動きのまま。優先度 0 は眠らせない。
void boards_without_an_alarm_keep_the_old_behaviour() {
  reset();
  g_has_alarm = false;
  create_task(3, 10);
  assert(kernel_instance.task_set_limit(3, 1000, 1000) == kernel_error::BAD_REQUEST);
  assert(kernel_instance.task_set_limit(3, 0, 0) == kernel_error::OK);
  ready_task(3);
  const uint32_t before = g_pended;
  assert(!kernel_instance.task_sleep(5000) && g_pended == before);
  wait_task();
  g_has_alarm = true;
  assert(!kernel_instance.task_sleep(5000));
  assert(kernel_instance.task_set_limit(0, 1000, 1000) == kernel_error::BAD_REQUEST);
  std::printf("  without a board alarm nothing changes: PASS\n");
}
// スレッド側の口はアラームへ時刻を書かない (PendSV の載せた時刻を古い値で上書きしない)。
void thread_side_never_writes_the_alarm() {
  reset();
  create_task(3, 10);
  assert(kernel_instance.task_set_limit(3, 30000, 1000) == kernel_error::OK && g_alarm_writes == 0);
  ready_task(3);
  g_alarm_writes = 0;
  assert(kernel_instance.task_sleep(5000) && g_alarm_writes == 0);
  pendsv();
  assert(priority() == 0 && g_alarm == 5000);
  alarm_at(5000);
  wait_task();
  assert(priority() == 0);
  std::printf("  thread-side calls never write the alarm: PASS\n");
}

// 走っている間に止められた高い task の根が眠りの口を回しても、下の task へ譲る。
void suspended_root_yields_the_core() {
  reset();
  create_task(3, 10);
  ready_task(3);
  kernel_instance.suspend(10);  // 別コアからの停止は状態語を書くだけ
  assert(kernel_instance.task_sleep(500));  // 締切は過ぎている
  pendsv();
  assert(priority() == 0 && current() == 0 && state(10) == state_t::SUSPENDED);
  kernel_instance.resume(10);
  pendsv();
  assert(priority() == 3 && current() == 10 && state(10) == state_t::RUNNING);
  wait_task();
  assert(priority() == 0);
  std::printf("  a suspended task root does not keep the core: PASS\n");
}

// デバッガが高い task を止める経路でも、そこまで走った分を上限から引く。
void debug_stop_charges_the_cap() {
  reset();
  create_capped_task(3, 10, 30000, 1000);
  run(10000);
  kernel_instance.debug_dispatch(context(current()));
  assert(priority() == 0 && task_of(3).left == 20000);
  kernel_instance.resume(10);
  pendsv();
  assert(priority() == 3 && g_armed == 20000);
  wait_task();
  assert(priority() == 0);
  std::printf("  a debug stop charges the capped task: PASS\n");
}

#if defined(SHIZUKU_TASK_SMP)
}  // namespace
namespace shizuku::boards {
void esp32_c6::launch_core(void (*)()) { std::abort(); }
}
// 2 コア目は起こさない (handler.cpp が参照するだけ)。
namespace shizuku {
template <>
void KERNEL::bootstrap_secondary(uint32_t, void (*)(), uintptr_t, uintptr_t, KERNEL::THREAD::stack_call_record *,
                                 uint32_t) {
  std::abort();
}
}
namespace {
// 別コアからの resume は依頼の旗を書いて持ち主のコアへ知らせる。
void remote_resume_wakes_a_held_task() {
  reset();
  create_task(3, 10);
  ready_task(3);
  kernel_instance.debug_dispatch(context(current()));
  assert(priority() == 0 && state(10) == state_t::SUSPENDED);
  const uint32_t pended = g_pended;
  shizuku_test_core = 1;
  kernel_instance.resume(10);
  shizuku_test_core = 0;
  assert(g_kicked == 1u << 0 && g_pended == pended && state(10) == state_t::PREEMPTED);
  pendsv();  // 知らせを受けたコアの PendSV
  assert(priority() == 3 && current() == 10 && state(10) == state_t::RUNNING);
  wait_task();
  assert(priority() == 0);
  std::printf("  a resume from another core wakes the held task: PASS\n");
}
#endif
// 終わった借り手から期限で戻っても、貸し手には YIELDED (EXPIRED にすると次の RUN_FOR を誤る)。
void terminated_borrower_is_not_expired() {
  reset();
  run_for(1, 5000);
  kernel_instance.terminate(1);
  run(5000);
  assert(current() == 0 && !kernel_instance.grant_active());
  assert(reply_of(0).value == YIELDED && state(1) == state_t::TERMINATED);
  std::printf("  an exiting borrower returns YIELDED on expiry: PASS\n");
}

// 廃止した task の根は鎖の持ち主を残さない (残ると記憶が回収できない)。
void retired_task_root_has_no_owner() {
  reset();
  create_task(3, 10);
  ready_task(3);
  kernel_instance.terminate(10);
  pendsv();
  assert(priority() == 0 && task_access::record(10).owner == 0);
  std::printf("  a retired task root has no owner: PASS\n");
}

// 終わったスレッドの記憶は SPAWN が足りないときに回収する。走っている間のものは返さない。
void spawn_reclaims_dead_threads() {
  reset();
  // 残りを埋めて、回収しないと次のスタックが取れない状態にする。台帳は余る。
  alignas(16) static uint8_t stack_arena[task_access::STACK_BYTES * 8];
  alignas(16) static uint8_t book_arena[16384];
  task_access::kobj_arenas(stack_arena, sizeof(stack_arena), book_arena, sizeof(book_arena));
  assert(task_access::give_stack(10, task_access::STACK_BYTES * 4));
  task_access::fill_stack_arena();
  object_error error = object_error::OK;
  // 生きている間と、終わっても CPU を持っている間は返さない。
  run_for(10, 100000);
  kernel_instance.terminate(10);
  task_access::spawn(error);
  assert(error == object_error::NO_MEMORY && task_access::stack_of(10) != 0);
  yield();
  error = object_error::OK;
  const uintptr_t spawned = task_access::spawn(error);
  assert(error == object_error::OK && spawned == 10);  // 回収した枠を使い直す
  assert(state(10) == state_t::READY);
  std::printf("  spawn reclaims the stacks of dead threads only when off cpu: PASS\n");
}

// 「貸し手へ返す」は撃った時点の貸し手へ返る (前の貸し手の番号を持ち越さない)。
void yield_primitive_returns_to_the_current_lender() {
  reset();
  run_for(1, 5000);
  run(5000);  // 取り上げられて、別の貸し手 (2) から借り直す
  switch_to(2);
  run_for(1, 5000);
  assert(current() == 1 && kernel_instance.grant_lender() == 2);
  const reply result = primitive_from_current(primitive::YIELD, 0);
  assert(current() == 2 && state(1) == state_t::READY);
  assert(reply_of(1).error == (uint32_t)kernel_error::OK && result.value == 1);
  yield();
  assert(primitive_from_current(primitive::YIELD, 0).value == 0 && current() == 0);
  std::printf("  yield returns to whoever lends now: PASS\n");
}

// ---- 段 4: 割り込みと NOTIFY の源 ----
constexpr uint32_t NONE = KERNEL::SOURCE_NONE;

// デバイスが IRQ を上げる: 許可されていれば NVIC が保留を下ろして入口を呼ぶ。
void assert_irq(uint32_t irq) {
  g_irq_pending |= 1u << irq;
  if ((g_irq_enabled & (1u << irq)) == 0) return;
  g_irq_pending &= ~(1u << irq);
  kernel_instance.irq_fired(irq);
}
void raise(uint32_t irq) {
  assert_irq(irq);
  pendsv();
}
// 受付 (今走っているスレッド) の WAIT_IRQ。戻り値は、その場で返った源か NONE (降りた)。
uint32_t wait_irq() {
  const uint32_t self = current();
  (void)primitive_from_current(primitive::WAIT_IRQ, 0);
  return reply_of(self).value;
}
int add_source(uint32_t irq, uint32_t priority, bool edge = false) {
  return kernel_instance.irq_register(irq, APP, priority, edge);
}
// 優先度 2 の受付 (スレッド 10) を作り、待ちに入れる。
void sleeping_receiver(uint32_t prio = 2, uint32_t thread = 10) {
  create_task(prio, thread);
  ready_task(prio);
  assert(current() == thread);
  assert(wait_irq() == NONE);
}
// 試験の後始末: 受付を廃止して、起点のスレッドに戻る。
void retire(uint32_t thread = 10) {
  assert(current() == thread);
  kernel_instance.terminate(thread);
  pendsv();
  assert(priority() == 0 && current() == 0);
}

void sources_arrive_in_order_and_coalesce() {
  reset();
  sleeping_receiver();
  assert(current() == 0);
  const int a = add_source(1, 2), b = add_source(2, 2), c = add_source(KERNEL::IRQ_NONE, 2);
  assert(a == 0 && b == 1 && c == 2);
  assert(add_source(1, 2) < 0 && add_source(7, 2) < 0);  // 使用中の IRQ、持ち主のある IRQ
  assert(add_source(3, 4) < 0);                           // task の無い優先度
  raise(2);
  assert(current() == 10 && reply_of(10).value == (uint32_t)b);
  assert((g_irq_enabled & 4u) == 0);  // 処理中は塞いだまま
  raise(1);
  assert(kernel_instance.irq_notify(c, APP) == kernel_error::OK);
  assert(kernel_instance.irq_notify(c, APP) == kernel_error::OK);  // 並んでいる間は 1 件
  assert(kernel_instance.irq_notify(c, APP + 3) != kernel_error::OK);  // 登録者でない
  pendsv();
  assert(wait_irq() == (uint32_t)a);
  assert((g_irq_enabled & 4u) != 0 && (g_irq_enabled & 2u) == 0);
  assert(wait_irq() == (uint32_t)c);
  assert(kernel_instance.irq_notify(c, APP) == kernel_error::OK);  // 処理中の分は並び直す
  assert(wait_irq() == (uint32_t)c);
  assert(wait_irq() == NONE && current() == 0);
  assert(kernel_instance.irq_notify(c, APP) == kernel_error::OK);
  pendsv();
  assert(current() == 10 && reply_of(10).value == (uint32_t)c);
  retire();
  std::printf("  sources are delivered in arrival order and coalesced: PASS\n");
}

// WAIT の中のどこで割り込みを許した直後に IRQ が来ても、取りこぼさない。
uint32_t g_fire_after = 0;
void fire_late() {
  // WAIT_IRQ が前の源を外し終えてからの区間だけを数える。
  if (task_access::queue(2).current == NONE && (g_irq_enabled & 2u) != 0 && g_fire_after != 0 &&
      --g_fire_after == 0)
    assert_irq(1);
}
void no_wakeup_is_lost() {
  for (uint32_t step = 1; step <= 2; ++step) {
    reset();
    sleeping_receiver();
    const int a = add_source(1, 2);
    raise(1);
    assert(current() == 10);
    g_irq_pending = 0;
    shizuku_test_unmasked = fire_late;
    g_fire_after = step;  // 前の源を外した後 / 並びが空だと見た後
    const uint32_t got = wait_irq();
    pendsv();
    shizuku_test_unmasked = nullptr;
    assert(g_fire_after == 0);
    assert(current() == 10 && (got == (uint32_t)a || reply_of(10).value == (uint32_t)a));
    retire();
  }
  std::printf("  an irq between any step of WAIT_IRQ still wakes the receiver: PASS\n");
}

void level_drops_the_leftover_and_edge_keeps_it() {
  for (bool edge : {false, true}) {
    reset();
    sleeping_receiver();
    add_source(1, 2, edge);
    raise(1);
    assert_irq(1);  // 塞いでいる間の 1 回
    const uint32_t got = wait_irq();
    assert(got == NONE && current() == 0);
    assert((g_irq_enabled & 2u) != 0);
    assert(((g_irq_pending & 2u) != 0) == edge);
    if (edge) {
      assert_irq(1);  // 許した瞬間に NVIC が入れる
      pendsv();
      assert(current() == 10 && reply_of(10).value == 0);
    } else {
      raise(1);
    }
    retire();
  }
  std::printf("  level clears pending before unmask, edge keeps it: PASS\n");
}

void unregistered_sources_are_not_delivered() {
  reset();
  sleeping_receiver();
  const int a = add_source(1, 2), b = add_source(2, 2), c = add_source(3, 2);
  raise(1);  // a は処理中、b は並んでいる、c は何もしていない
  raise(2);
  assert(kernel_instance.irq_unregister(c) == kernel_error::OK && task_access::source(c).flags == 0);
  assert(kernel_instance.irq_unregister(b) == kernel_error::OK && task_access::source(b).flags != 0);
  assert(kernel_instance.irq_unregister(a) == kernel_error::OK && task_access::source(a).flags != 0);
  assert(kernel_instance.irq_unregister(a) != kernel_error::OK);
  assert(add_source(4, 2) == c);  // 並んでいる番号はまだ使わない
  assert(wait_irq() == NONE && current() == 0);
  assert((g_irq_enabled & 0xEu) == 0);  // 取り消した IRQ は塞いだまま
  assert(task_access::source(a).flags == 0 && task_access::source(b).flags == 0);
  raise(4);
  assert(current() == 10 && reply_of(10).value == (uint32_t)c);
  retire();
  std::printf("  unregistered sources are skipped and their slots freed: PASS\n");
}

void faulted_source_alone_stays_masked() {
  reset();
  create_task(2, 10);
  assert(kernel_instance.task_receiver(2, 0x42070000u, (uintptr_t)stacks[10], sizeof(stacks[10])) ==
         kernel_error::OK);
  ready_task(2);
  assert(wait_irq() == NONE);
  const int a = add_source(1, 2), b = add_source(2, 2);
  raise(1);
  raise(2);
  assert(current() == 10 && reply_of(10).value == (uint32_t)a);
  kernel_instance.fault_dispatch(context(10));
  assert(current() == 0 && state(10) == state_t::PREEMPTED);
  assert(context(10)->sp->mepc == 0x42070000u);  // 同じスレッドを入口から作り直す
  pendsv();
  assert(current() == 10 && priority() == 2 && state(10) == state_t::RUNNING);
  assert(wait_irq() == (uint32_t)b);  // 他の源は進む
  assert(wait_irq() == NONE);
  assert((g_irq_enabled & 2u) == 0 && (g_irq_enabled & 4u) != 0);
  // 塞いだ源は NOTIFY で届いても、処理し終えた後に塞ぎを外さない。
  assert(kernel_instance.irq_notify(a, APP) == kernel_error::OK);
  pendsv();
  assert(current() == 10 && reply_of(10).value == (uint32_t)a);
  assert(wait_irq() == NONE);
  assert((g_irq_enabled & 2u) == 0);
  raise(2);
  retire();
  std::printf("  a faulting method masks only its source and the receiver restarts: PASS\n");
}

// 貸し出し中に横取りされて running に借り手が残っていても、受付自身の fault は作り直しになる。
// 借り手の fault は貸し手へ返るだけで、受付は作り直さない。
void a_receiver_is_recognised_after_lending() {
  reset();
  create_task(2, 10);
  assert(kernel_instance.task_receiver(2, 0x42070000u, (uintptr_t)stacks[10], sizeof(stacks[10])) ==
         kernel_error::OK);
  ready_task(2);
  assert(wait_irq() == NONE);
  const int a = add_source(1, 2);
  create_task(5, 11);
  raise(1);
  assert(current() == 10 && reply_of(10).value == (uint32_t)a);
  (void)run_for(12, 100000);
  ready_task(5);
  assert(current() == 11 && wait_irq() == NONE && current() == 12);
  const uintptr_t pc = context(10)->sp->mepc;
  kernel_instance.fault_dispatch(context(12));  // 借り手の fault
  assert(current() == 10 && context(10)->sp->mepc == pc);
  assert(task_access::queue(2).current == a && task_access::task(2).flags != 0);
  kernel_instance.fault_dispatch(context(10));  // 受付自身の fault
  assert(context(10)->sp->mepc == 0x42070000u && task_access::queue(2).current == NONE);
  assert(task_access::task(2).flags != 0);
  pendsv();
  assert(current() == 10 && priority() == 2);
  retire();
  kernel_instance.terminate(11);
  std::printf("  a receiver that lent and was preempted is still restarted: PASS\n");
}

void higher_receiver_preempts_and_the_cap_holds_it() {
  reset();
  sleeping_receiver(2, 10);
  create_capped_task(5, 11, 1000, 10000);
  assert(current() == 11 && wait_irq() == NONE);
  const int low = add_source(1, 2), high = add_source(2, 5);
  raise(1);
  assert(current() == 10 && reply_of(10).value == (uint32_t)low);
  raise(2);
  assert(current() == 11 && reply_of(11).value == (uint32_t)high);
  run(1000);
  assert(current() == 10);  // 使い切った受付は止まり、下が進む
  assert_irq(2);            // 塞いだままなので入らない
  pendsv();
  assert(current() == 10);
  alarm_at(g_alarm);
  assert(current() == 11 && priority() == 5);
  kernel_instance.terminate(11);
  pendsv();
  retire();
  std::printf("  a higher receiver preempts and its cap bounds it: PASS\n");
}

void donation_runs_the_owner_until_it_yields() {
  reset();
  create_task(1, 11);
  ready_task(1);
  create_capped_task(5, 12, 100000, 1000000);
  assert(current() == 12);
  assert(primitive_from_current(primitive::DONATE, 3).error != 0);  // task に属さないスレッド
  assert(current() == 12);
  const int32_t low_left = task_access::task(1).left;
  (void)primitive_from_current(primitive::DONATE, 11);
  assert(current() == 11 && priority() == 1);
  run_for(13, 700);  // 持ち主が自分で貸した分も頼んだ側の上限から引く
  run(700);
  assert(task_access::task(5).left == 100000 - 700 && task_access::task(1).left == low_left);
  assert(current() == 11);
  yield();  // 解放の合図
  assert(current() == 12 && priority() == 5);
  // 持ち主が眠ったら頼んだ側へ戻る。
  (void)primitive_from_current(primitive::DONATE, 11);
  assert(current() == 11);
  assert(wait_irq() == NONE);  // 持ち主 (受付) が眠る
  assert(current() == 12 && task_access::queue(5).donate == 0);
  assert(task_access::donations() == 0);  // 解いた代理の印も残らない
  const int wake = add_source(KERNEL::IRQ_NONE, 1);
  kernel_instance.terminate(12);
  pendsv();
  assert(current() == 0);
  assert(kernel_instance.irq_notify(wake, APP) == kernel_error::OK);
  pendsv();
  retire(11);
  std::printf("  a donated turn runs the owner and returns on yield: PASS\n");
}

// 代理が何も終わらせない YIELD は、番号の引数を壊さずに kobj へ回る。
void a_yield_that_ends_no_donation_keeps_its_number() {
  reset();
  create_task(1, 11);
  ready_task(1);
  create_capped_task(5, 12, 1000, 1000000);
  (void)primitive_from_current(primitive::DONATE, 11);
  assert(current() == 11);
  run(1000);  // 頼んだ側が上限を使い切る (donate は残ったまま)
  assert(current() == 11 && priority() == 1 && task_access::queue(5).donate == 2);
  assert(wait_irq() == NONE && current() == 0);  // 持ち主も眠る
  assert(task_access::donations() == 1);
  yield();
  assert(frame(0).a0 == (uintptr_t)object_api::YIELD);
  assert(kernel_instance.thread_context(0) != nullptr && current() == 0);
  kernel_instance.terminate(11);
  kernel_instance.terminate(12);
  std::printf("  a yield that ends no donation reaches the handler intact: PASS\n");
}

// 代理実行中のスレッドが終わる: exit_thread と同じ順 (terminate → primitive YIELD)。
// 根なら task の廃止、借り手なら貸し手へ返す。終わったスレッドは二度と載らない。
void a_proxy_that_exits_is_not_resumed(bool lent) {
  reset();
  create_task(1, 11);
  ready_task(1);
  uint32_t dying = 11;
  if (lent) {
    (void)run_for(12, 100000);
    dying = 12;
  }
  create_task(5, 13);
  ready_task(5);
  (void)primitive_from_current(primitive::DONATE, dying);
  assert(current() == dying);
  kernel_instance.terminate(dying);
  (void)primitive_from_current(primitive::YIELD, 0);
  pendsv();  // 起票された切替え
  assert(current() == 13 && task_access::donations() == 0);
  assert(wait_irq() == NONE);
  assert(current() == (lent ? 11u : 0u));  // 終わったスレッドではなく貸し手 / 下の task
  assert(state(dying) == state_t::TERMINATED && task_access::record(dying).owner == 0);
  assert(lent || task_access::task(1).flags == 0);
  // exit_thread は値 1 なら戻り、0 なら task_priority() を見る。根は 0 で、続きは走らない。
  assert(frame(dying).a1 == (lent ? 1u : 0u));
  kernel_instance.terminate(13);
  if (lent) {
    kernel_instance.terminate(11);
    pendsv();
  }
  std::printf("  a proxy that exits %s is never resumed: PASS\n", lent ? "while borrowing" : "as a root");
}

// 終わる途中 (terminate の後、YIELD の前) で上の task に降ろされた借り手も、載せ直さず貸し手へ返す。
void a_preempted_exiting_borrower_returns_to_its_lender() {
  reset();
  create_task(1, 11);
  ready_task(1);
  (void)run_for(12, 100000);
  create_task(5, 13);
  kernel_instance.terminate(12);
  ready_task(5);
  assert(current() == 13);
  assert(wait_irq() == NONE);
  assert(current() == 11 && reply_of(11).value == YIELDED && state(12) == state_t::TERMINATED);
  kernel_instance.terminate(11);
  pendsv();
  kernel_instance.terminate(13);
  std::printf("  a preempted exiting borrower returns to its lender: PASS\n");
}

// 代理で走っている借り手が fault しても代理は終わり、頼んだ側へ戻る (貸し手は代理を継がない)。
void a_fault_ends_the_donation() {
  reset();
  create_task(1, 11);
  ready_task(1);
  (void)run_for(12, 100000);
  create_task(5, 13);
  ready_task(5);
  (void)primitive_from_current(primitive::DONATE, 12);
  assert(current() == 12);
  kernel_instance.fault_dispatch(context(12));
  pendsv();
  assert(current() == 13 && task_access::donations() == 0 && task_access::queue(5).donate == 0);
  assert(wait_irq() == NONE);
  assert(current() == 11);
  kernel_instance.terminate(11);
  pendsv();
  kernel_instance.terminate(13);
  std::printf("  a fault in the proxy ends the donation: PASS\n");
}

void receivers_are_spawned_parked() {
  reset();
  alignas(16) static uint8_t stack_arena[task_access::STACK_BYTES * 4];
  alignas(16) static uint8_t book_arena[16384];
  task_access::kobj_arenas(stack_arena, sizeof(stack_arena), book_arena, sizeof(book_arena));
  object_error error = object_error::OK;
  assert(kernel_instance.terminate_if_idle(31));  // 枠を 1 つ空ける
  kernel_instance.release(31);
  assert(task_access::create_receiver(3, error) && error == object_error::OK);
  assert(kernel_instance.task_kind(3) == 2 && kernel_instance.task_kind(4) == 0);
  const uint32_t thread = task_access::task(3).running;
  assert(state(thread) == state_t::PREEMPTED && task_access::record(thread).owner == 4);
  ready_task(3);
  assert(current() == thread);
  retire(thread);
  assert(kernel_instance.terminate_if_idle(30));
  kernel_instance.release(30);
  // parked で置いたスレッドは、task の根にするまで走り出せる状態にならない。
  KERNEL::spawn_request request{};
  request.entry_pc = 0x42050000u;
  request.stack_base = (uintptr_t)stacks[31];
  request.stack_bytes = sizeof(stacks[31]);
  request.object_id = APP;
  request.parent_handler_object = KOBJ;
  request.parent_handler_entry = HANDLER_ENTRY;
  request.ledger = ledgers[31];
  request.ledger_capacity = 8;
  request.parked = true;
  const auto parked = kernel_instance.spawn(request);
  assert(parked.error == kernel_error::OK && state(parked.thread) == state_t::PREEMPTED);
  std::printf("  the receiver is created parked and runs as the task root: PASS\n");
}

// 作成に失敗したら、スレッドの枠・stack・台帳・task の印は元の数に戻る。
uint32_t free_threads() {
  uint32_t n = 0;
  for (uint32_t i = 1; i < THREADS; ++i)
    n += state(i) == state_t::UNINITIALIZED;
  return n;
}
void a_failed_creation_leaves_nothing() {
  reset();
  alignas(16) static uint8_t stack_arena[task_access::STACK_BYTES * 6];
  alignas(16) static uint8_t book_arena[16384];
  task_access::kobj_arenas(stack_arena, sizeof(stack_arena), book_arena, sizeof(book_arena));
  assert(task_access::give_stack(0, task_access::STACK_BYTES));  // 呼び手の stack
  assert(kernel_instance.terminate_if_idle(31));
  kernel_instance.release(31);
  const uint32_t threads = free_threads();
  const uint32_t stacks_free = task_access::free_blocks(true), books_free = task_access::free_blocks(false);
  const auto unchanged = [&] {
    return free_threads() == threads && task_access::free_blocks(true) == stacks_free &&
           task_access::free_blocks(false) == books_free;
  };
  assert(stacks_free != 0 && stacks_free < 128 && books_free < 128);
  object_error error = object_error::OK;
  for (int i = 0; i < 4; ++i) {
    error = object_error::OK;
    assert(!task_access::create_receiver_capped(3, 100, 0, error));
    assert(error == object_error::NOT_RUNNABLE);
    assert(kernel_instance.task_kind(3) == 0 && unchanged());
  }
  // 同じ優先度に task がある: スレッドを作った後で失敗する道。
  create_task(3, 10);
  for (int i = 0; i < 4; ++i) {
    error = object_error::OK;
    assert(!task_access::create_receiver_capped(3, 0, 0, error));
    assert(error == object_error::NOT_RUNNABLE);
    assert(unchanged() && task_access::task(3).running == 10);
  }
  // create_task: 上限の指定がおかしいと task は作られない。
  auto &create = *reinterpret_cast<task_create_request *>(task_access::stack_of(0));
  create = task_create_request{};
  create.priority = 4;
  create.thread = 11;
  create.cap_cycles = 100;
  create.period_us = 0;
  error = object_error::OK;
  task_access::create_task_call((uintptr_t)&create, error);
  assert(error == object_error::NOT_RUNNABLE);
  assert(kernel_instance.task_kind(4) == 0 && state(11) == state_t::READY &&
         task_access::record(11).owner == 0);
  // register_irq: 源を足せなければ、作った受付も残らない。
  auto &irq = *reinterpret_cast<irq_request *>(task_access::stack_of(0));
  irq = irq_request{};
  irq.object = KERNEL_OBJECT::ROOT_OBJECT;
  irq.method = 0;
  irq.irq = 7;  // board_irq_attach が断る番号
  irq.priority = 2;
  for (int i = 0; i < 4; ++i) {
    error = object_error::OK;
    task_access::register_irq((uintptr_t)&irq, error);
    assert(error == object_error::NOT_RUNNABLE);
    assert(kernel_instance.task_kind(2) == 0 && unchanged());
  }
  irq.irq = 1;
  error = object_error::OK;
  task_access::register_irq((uintptr_t)&irq, error);
  assert(error == object_error::OK && kernel_instance.task_kind(2) == 2);
  assert(free_threads() == threads - 1 && task_access::free_blocks(true) < stacks_free);
  std::printf("  a failed task creation leaves nothing behind: PASS\n");
}

// ---- 割り込みの重なり -----------------------------------------------------------
// 上限を使い切った task の代理でも、今の task がそのまま最高なら、時計を引く側を移して止まる。
// 移さないと、次の補充まで下限の刻み (100) で SysTick と PendSV が回り続ける。
void an_exhausted_donor_hands_over_the_clock(uint32_t low) {
  reset();
  const uint32_t holder = 11;
  if (low != 0) {
    create_task(low, holder);
    ready_task(low);
  } else {
    switch_to(holder);  // 優先度 0 の task の借り手
  }
  create_capped_task(5, 12, 1000, 1000000);
  (void)primitive_from_current(primitive::DONATE, holder);
  assert(current() == holder && task_access::donor() == 5);
  run(1000);
  assert(current() == holder && task_of(5).left == 0);
  assert(task_access::donor() == low);
  assert(g_armed == 0);  // 引く相手が居ないので刻まない
  // 補充されたら、また頼んだ側の上限で走る。
  alarm_at(g_alarm);
  assert(current() == holder && task_access::donor() == 5 && g_armed == 1000);
  yield();
  assert(current() == 12 && task_access::donations() == 0);
  kernel_instance.terminate(12);
  pendsv();
  assert(current() == holder);
  if (low != 0) {
    kernel_instance.terminate(holder);
    pendsv();
  } else {
    yield();
  }
  std::printf("  an exhausted donor does not keep ticking (owner priority %u): PASS\n", low);
}

// 刻みを撃ち切る SysTick。割り込みを塞いでいる間は入らない。
uint32_t g_hook_fired = 0;
void expire_now() {
  if (shizuku_test_masked || g_armed == 0) return;
  g_remaining_hook = g_oneshot_hook = nullptr;
  ++g_hook_fired;
  g_left = 0;
  kernel_instance.timer_expired();
}
// PendSV が残りを読んでから引くまでに SysTick が入っても、走った分だけをちょうど 1 度引く。
void a_tick_inside_the_charge_is_charged_once() {
  reset();
  create_capped_task(3, 10, 30000, 1000);
  g_left = 200;  // 29800 走った
  g_hook_fired = 0;
  g_remaining_hook = expire_now;
  pendsv();
  g_remaining_hook = nullptr;
  // SysTick が入ったなら 30000 走り切っている。引いた分を戻していないこと。
  assert(task_of(3).left == (g_hook_fired != 0 ? 0 : 200));
  if (g_hook_fired == 0) run(200);
  assert(current() == 0 && task_of(3).left == 0);
  std::printf("  a tick inside the charge is charged once: PASS\n");
}
// 装填の途中 (大きさを書いた後、タイマを動かす前) に前の刻みが切れても、新しい刻みを丸ごと引かない。
void a_tick_inside_the_arming_does_not_charge_the_new_chunk() {
  reset();
  create_capped_task(3, 10, 30000, 1000);
  g_left = 20;
  g_now = 2000;  // 周期の頭: 補充して 30000 を張り直す所
  g_oneshot_hook = expire_now;
  pendsv();
  g_oneshot_hook = nullptr;
  assert(current() == 10 && task_of(3).left == 30000);
  assert(g_armed == 30000);
  run(30000);
  assert(current() == 0 && task_of(3).left == 0);
  std::printf("  a tick inside the arming does not charge the new chunk: PASS\n");
}

// 切替えを見送って見直しの刻みを張った直後に、溜まっていた前の刻みの SysTick が入る。走っていない分は引かない。
void a_late_tick_does_not_charge_the_time_not_run() {
  reset();
  create_capped_task(3, 10, 30000, 1000);
  set_kind(10, object_kind::HANDLER);
  run(30000);  // 使い切り。HANDLER の中なので見送る
  assert(current() == 10 && task_of(3).left == 0 && g_armed != 0);
  g_left -= 5;
  kernel_instance.timer_expired();
  pendsv();
  assert(current() == 10 && task_of(3).left == -5);
  set_kind(10, object_kind::PLAIN);
  pendsv();
  assert(current() == 0);
  std::printf("  a late tick does not charge the time not run: PASS\n");
}

// ---- 割り込みの模型 (乱択) -------------------------------------------------------
// RP2350 の優先度の順 (スレッド < PendSV < アラーム < SysTick < SVC) と時間を模し、カーネルが時計・タイマ・
// アラーム・割り込み禁止に触るたびに時間を進めて、上の例外を割り込ませる。貸し借りの SVC は実機と同じく
// PendSV の中で行う (だから SysTick が割り込める)。
struct machine {
  static constexpr uint32_t CYCLES_PER_US = 150;
  enum level_t { THREAD, PENDSV, ALARM, SYSTICK, SVC };
  uint64_t seed, rng, t = 1000 * CYCLES_PER_US;
  uint32_t step = 0;
  int level = THREAD;
  bool tick_on = false, tick_flag = false, tick_pended = false;
  uint32_t reload = 0;
  uint64_t wrap_at = 0;
  bool alarm_on = false, alarm_pended = false, pendsv_pended = false;
  uint64_t alarm_us = 0;  // TIMER1 の時刻
  uint32_t phase = 0;     // TIMER0 と TIMER1 の刻みのずれ [クロック]
  void (*replay)() = nullptr;
  uint32_t entries = 0, points = 0;  // スレッドへ戻らずに入った例外 / 1 つの例外の中の通過点
  uint64_t handlers = 0;

  explicit machine(uint64_t s) : seed(s), rng(s * 0x9E3779B97F4A7C15ull + 1) { phase = below(CYCLES_PER_US); }
  uint32_t below(uint32_t n) {
    rng ^= rng << 13, rng ^= rng >> 7, rng ^= rng << 17;
    return (uint32_t)((rng >> 16) % n);
  }
  [[noreturn]] void fail(const char *what) {
    std::printf("FAIL seed=%llu step=%u: %s\n  prio=%u donor=%u current=%u armed=%u entries=%u\n",
                (unsigned long long)seed, step, what, priority(), task_access::donor(), current(),
                task_access::armed(), entries);
    for (uint32_t p = 1; p < 8; ++p)
      std::printf("  task %u: flags=%u cap=%u left=%d donate=%u\n", p, task_of(p).flags, task_of(p).cap,
                  task_of(p).left, task_access::queue(p).donate);
    std::fflush(stdout);
    std::abort();
  }
  void need(bool ok, const char *what) {
    if (!ok) fail(what);
  }
  uint64_t timer1() const { return (t + phase) / CYCLES_PER_US; }
  void advance(uint64_t cycles) {
    t += cycles;
    while (tick_on && t >= wrap_at) {
      tick_flag = tick_pended = true;
      wrap_at += reload + 1ull;
    }
    if (alarm_on && timer1() >= alarm_us) {
      alarm_on = false;
      alarm_pended = true;
    }
  }
  bool deliverable(int l) const {
    return !shizuku_test_masked &&
           ((tick_pended && l < SYSTICK) || (alarm_pended && l < ALARM) || (pendsv_pended && l < PENDSV));
  }
  void take() {
    while (deliverable(level)) {
      const int was = level;
      const uint32_t outer = points;
      points = 0;
      ++handlers;
      if (was == THREAD) need(++entries < 40, "exceptions never return to the thread");
      if (tick_pended && was < SYSTICK) {
        level = SYSTICK, tick_pended = false;
        advance(20 + below(60));
        kernel_instance.timer_expired();
      } else if (alarm_pended && was < ALARM) {
        level = ALARM, alarm_pended = false;
        advance(20 + below(60));
        kernel_instance.task_alarm_fired();
      } else {
        level = PENDSV, pendsv_pended = false;
        advance(40 + below(80));
        point();
        if (auto *const f = replay) {
          replay = nullptr;
          f();
        }
        pendsv();
        point();
      }
      level = was, points = outer;
    }
  }
  void point() {
    need(++points < 5000, "a handler does not finish");
    advance(1 + below(below(8) == 0 ? 120 : 12));
    take();
  }
  // スレッドが cycles だけ走る。取り上げられたら戻る。
  void compute(uint32_t cycles) {
    const uint32_t self = current(), prio = priority();
    const uint64_t end = t + cycles;
    while (t < end && current() == self && priority() == prio) {
      uint64_t next = end;
      if (tick_on && wrap_at < next) next = wrap_at;
      if (alarm_on && alarm_us * CYCLES_PER_US - phase < next) next = alarm_us * CYCLES_PER_US - phase;
      advance(next > t ? next - t : 1);
      settle();
    }
  }
  void settle() {
    entries = 0;
    take();
  }
};
void machine_point() {
  if (g_machine->level != machine::THREAD) g_machine->point();
}
void machine_oneshot(uint32_t cycles) {
  auto &m = *g_machine;
  machine_point();
  m.tick_on = true, m.tick_flag = false, m.reload = cycles, m.wrap_at = m.t + cycles + 1;
  machine_point();
}
void machine_cancel() {
  machine_point();
  g_machine->tick_on = false;
  machine_point();
}
uint32_t machine_remaining(bool &wrapped) {
  auto &m = *g_machine;
  machine_point();
  const bool on = m.tick_on;
  wrapped = on && m.tick_flag;
  m.tick_flag = false;  // CSR を読むと落ちる
  machine_point();
  const uint32_t left = on ? (uint32_t)(m.wrap_at - m.t) % (m.reload + 1u) : 0;
  machine_point();
  return left;
}
void machine_pend() {
  g_machine->pendsv_pended = true;
  machine_point();
}
void machine_alarm(uint64_t deadline_us) {
  auto &m = *g_machine;
  machine_point();
  if (deadline_us == 0) {
    m.alarm_on = false;
    return;
  }
  const uint64_t now = m.t / machine::CYCLES_PER_US;
  m.alarm_us = m.timer1() + (deadline_us > now ? deadline_us - now : 0);
  m.alarm_on = true;  // 書く間に通り過ぎた分は advance がその場で立てる
  machine_point();
}
uint64_t machine_time_us() {
  machine_point();
  return g_machine->t / machine::CYCLES_PER_US;
}

// 乱択の動き。SVC の引数は大域で渡す。
uint32_t g_svc_number, g_svc_a1, g_svc_a2;
bool g_svc_primitive;
void replay_svc() {
  if (g_svc_primitive)
    (void)primitive_from_current((primitive)g_svc_number, g_svc_a1, g_svc_a2);
  else
    trap(g_svc_number, g_svc_a1, g_svc_a2);
}
void model_svc(bool is_primitive, uint32_t number, uint32_t a1 = 0, uint32_t a2 = 0) {
  auto &m = *g_machine;
  g_svc_primitive = is_primitive, g_svc_number = number, g_svc_a1 = a1, g_svc_a2 = a2;
  m.replay = replay_svc;
  m.pendsv_pended = true;
  m.settle();
}
void respawn(uint32_t index) {
  kernel_instance.release(index);
  KERNEL::spawn_request request{};
  request.entry_pc = 0x42050000u;
  request.stack_base = (uintptr_t)stacks[index];
  request.stack_bytes = sizeof(stacks[index]);
  request.object_id = APP;
  request.parent_handler_object = KOBJ;
  request.parent_handler_entry = HANDLER_ENTRY;
  request.ledger = ledgers[index];
  request.ledger_capacity = 8;
  assert(kernel_instance.spawn(request).thread == index);
}

constexpr uint32_t ROOTS = 7;  // task p の根はスレッド p。8 以降は借り手
int64_t effective_left(const machine &m, uint32_t prio) {  // まだ引いていない分も引いた残り
  int64_t left = task_of(prio).left;
  if (task_access::donor() == prio && task_access::armed() != 0) {
    const int64_t rest = m.tick_on && !m.tick_flag ? (int64_t)(m.wrap_at - m.t) : 0;
    const int64_t ran = (int64_t)task_access::armed() - rest;
    left -= ran > 0 ? ran : 0;
  }
  return left;
}
void check_settled(machine &m) {
  m.need(!m.deliverable(machine::THREAD), "an exception is left pending");
  const auto runnable = [](uint32_t p) {
    const auto &task = task_of(p);
    const uint8_t want = KERNEL::TASK_CREATED | KERNEL::TASK_READY;
    return (task.flags & (want | KERNEL::TASK_HELD)) == want && !KERNEL::task_throttled(task);
  };
  // 選んだ後の締めで使い切ることがある。下限の刻み 1 つで必ず取り上げる (それより長く続けば下で落ちる)。
  if (KERNEL::task_throttled(task_of(task_access::donor()))) {
    m.need(m.tick_on && task_access::armed() <= shizuku::ARCH::TIMER_MIN_CYCLES,
           "an exhausted payer keeps the core");
    m.compute(shizuku::ARCH::TIMER_MIN_CYCLES + 1);
  }
  uint32_t best = 7;
  while (best != 0 && !runnable(best)) --best;
  uint32_t donee = best;
  for (uint32_t i = 0; i < 8 && task_access::queue(donee).donate != 0; ++i)
    donee = task_access::queue(donee).donate - 1u;
  m.need(priority() == donee, "the highest runnable task is not on the core");
  m.need(task_access::donor() == best, "the wrong task pays for the time");
  m.need(state(current()) == state_t::RUNNING, "the current thread is not running");
  if (task_of(best).cap != 0) m.need(m.tick_on, "a capped payer runs without a timer");
}

uint64_t random_interrupts(uint64_t seed, uint32_t steps) {
  reset();
  machine m(seed);
  g_machine = &m;
  shizuku_test_unmasked = machine_point;
  for (m.step = 0; m.step < steps; ++m.step) {
    // 終わった根は作り直す。
    for (uint32_t p = 1; p <= ROOTS; ++p)
      if ((task_of(p).flags & KERNEL::TASK_CREATED) == 0 && m.below(4) == 0) {
        if (state(p) == state_t::TERMINATED) {
          m.need(kernel_instance.thread_off_cpu(p), "a finished root is still owned");
          respawn(p);
        }
        m.need(kernel_instance.task_create(p, p) == kernel_error::OK, "task_create");
        if (m.below(2) == 0)
          m.need(kernel_instance.task_set_limit(p, 200 + m.below(60000), 50 + m.below(1000)) ==
                     kernel_error::OK, "task_set_limit");
        kernel_instance.task_ready(p);
        m.settle();
        check_settled(m);
      }
    int64_t before[8];
    uint64_t refill[8];
    uint32_t cap[8];
    for (uint32_t p = 1; p < 8; ++p)
      before[p] = effective_left(m, p), refill[p] = task_of(p).replenish_us, cap[p] = task_of(p).cap;
    const uint64_t t0 = m.t;

    const uint32_t self = current(), prio = priority();
    const bool lent = kernel_instance.grant_active();
    switch (m.below(12)) {
    case 0: case 1:
      if (prio != 0 && !lent) {
        kernel_instance.task_sleep(m.t / machine::CYCLES_PER_US + m.below(400));
        m.settle();
      }
      break;
    case 2: {  // どれかを起こす (NOTIFY や別の task からの起こし)
      kernel_instance.task_ready(1 + m.below(ROOTS));
      m.settle();
      break;
    }
    case 3: case 4:
      model_svc(false, (uint32_t)object_api::RUN_FOR, 8 + m.below(24), 100 + m.below(40000));
      break;
    case 5:
      model_svc(true, (uint32_t)primitive::SWITCH, 8 + m.below(24));
      break;
    case 6: case 7:
      if (lent || prio != 0) model_svc(false, (uint32_t)object_api::YIELD);
      break;
    case 8:
      model_svc(true, (uint32_t)primitive::DONATE, m.below(32));
      break;
    case 9:  // 共有表の錠
      kernel_object_instance.table_lock();
      m.compute(m.below(20000));
      m.need(current() == self && priority() == prio, "switched while the table lock is held");
      kernel_object_instance.table_unlock();
      m.settle();
      break;
    case 10:  // HANDLER の中
      set_kind(self, object_kind::HANDLER);
      m.compute(m.below(20000));
      m.need(current() == self && priority() == prio, "switched inside a handler");
      set_kind(self, object_kind::PLAIN);
      m.compute(20000);  // 見直しは 8192 クロックごと
      break;
    case 11:
      if (prio != 0 && !lent && m.below(4) == 0) {  // 根が終わる (exit_thread と同じ順)
        kernel_instance.terminate(self);
        m.settle();
        if (current() == self) model_svc(true, (uint32_t)primitive::YIELD);
        if (current() == self && priority() == prio) {
          m.pendsv_pended = true;
          m.settle();
        }
        m.need(current() != self && state(self) == state_t::TERMINATED, "a finished root is still running");
      }
      break;
    }
    if (m.below(3) != 0) m.compute(m.below(m.below(4) == 0 ? 90000 : 3000));
    check_settled(m);
    // 引いた量は、経った時間を超えない (周期をまたいだら、またぐ前の超過だけを持ち越す)。
    const int64_t spent = (int64_t)(m.t - t0) + 4;
    for (uint32_t p = 1; p < 8; ++p) {
      if (cap[p] == 0 || task_of(p).cap != cap[p]) continue;
      const int64_t floor = task_of(p).replenish_us == refill[p]
                                ? before[p] - spent
                                : (int64_t)cap[p] + (before[p] - spent < 0 ? before[p] - spent : 0) - spent;
      m.need(effective_left(m, p) >= floor, "a cap was charged for more than the time that passed");
    }
  }
  g_machine = nullptr;
  shizuku_test_unmasked = nullptr;
  // 次の試験のために優先度 0 の起点へ戻す。
  g_left = g_armed = 0;
  for (uint32_t p = 1; p <= ROOTS; ++p) {
    task_of(p).flags = 0;
    task_access::queue(p).donate = 0;
  }
  task_access::queue(0).donate = 0;
  while (priority() != 0) {
    kernel_instance.task_alarm_fired();
    pendsv();
  }
  while (kernel_instance.grant_active()) yield();
  return m.handlers;
}
void random_interrupt_schedules() {
  uint64_t handlers = 0;
  const char *const one = std::getenv("TASK_SEED");
  const uint64_t first = one ? std::strtoull(one, nullptr, 10) : 1, last = one ? first : 1500;
  for (uint64_t seed = first; seed <= last; ++seed) handlers += random_interrupts(seed, 1000);
  assert(handlers > 100000 || one);  // 割り込みが実際に入っている
  std::printf("  random interrupt schedules (seeds %llu..%llu, %llu exceptions): PASS\n",
              (unsigned long long)first, (unsigned long long)last, (unsigned long long)handlers);
}

#if defined(SHIZUKU_TASK_SMP)
// 受付は task の根になるまで READY にならない (別のコアが走らせない)。
bool g_receiver_was_ready = false;
void watch_receiver() {
  for (uint32_t i = 1; i < THREADS; ++i)
    if (task_access::stack_of(i) != 0 && state(i) == state_t::READY)
      g_receiver_was_ready = true;
}
void a_receiver_is_never_ready_before_it_is_a_root() {
  reset();
  alignas(16) static uint8_t stack_arena[task_access::STACK_BYTES * 3];
  alignas(16) static uint8_t book_arena[16384];
  task_access::kobj_arenas(stack_arena, sizeof(stack_arena), book_arena, sizeof(book_arena));
  assert(kernel_instance.terminate_if_idle(31));
  kernel_instance.release(31);
  object_error error = object_error::OK;
  shizuku_test_unmasked = watch_receiver;
  assert(task_access::create_receiver(3, error));
  shizuku_test_unmasked = nullptr;
  assert(!g_receiver_was_ready);
  const uint32_t thread = task_access::task(3).running;
  ready_task(3);
  retire(thread);
  std::printf("  a receiver is never ready before it is the task root: PASS\n");
}

void migrate_to_core1() {
  const uint32_t self = task_access::current_of(0);
  task_access::current_of(1) = self;
  task_access::current_of(0) = 7;  // 元のコアは別のスレッドを走らせている
  shizuku_test_core = 1;
}
// 源はコアごと。別のコアからの NOTIFY は断り、並びに何も足さない。
void notify_from_the_other_core_is_refused() {
  reset();
  sleeping_receiver();
  const int a = add_source(KERNEL::IRQ_NONE, 2);
  shizuku_test_core = 1;
  assert(kernel_instance.irq_notify(a, APP) == kernel_error::BAD_AFFINITY);
  shizuku_test_core = 0;
  assert(task_access::queue(2).head == KERNEL::SOURCE_NONE);
  assert(kernel_instance.irq_notify(a, APP) == kernel_error::OK);
  pendsv();
  assert(current() == 10 && reply_of(10).value == (uint32_t)a);
  retire();
  std::printf("  notify from the other core is refused: PASS\n");
}

// コア番号を読んでから番号で引くまでに別コアへ移っても、自分を指す。
void per_core_reads_survive_migration() {
  reset();
  run_for(1, 100000);
  shizuku_test_migrate = migrate_to_core1;
  assert(kernel_instance.current_thread_id() == 1);
  if (shizuku_test_migrate == nullptr) {  // 移った場合は戻す
    shizuku_test_core = 0;
    task_access::current_of(0) = 1;
  }
  shizuku_test_migrate = migrate_to_core1;
  kernel_instance.set_table_held(true);
  assert(task_access::table_held(shizuku_test_core));
  kernel_instance.set_table_held(false);
  shizuku_test_migrate = nullptr;
  shizuku_test_core = 0;
  task_access::current_of(0) = 1;
  task_access::current_of(1) = 0;
  yield();
  assert_all_returned(1);
  std::printf("  per-core lookups are not torn by migration: PASS\n");
}
#endif
}  // namespace

int main() {
  std::printf("[TEST] task grant host tests\n");
  preemption_freezes_the_lower_task();
  other_task_threads_cannot_be_taken();
  highest_ready_task_runs();
  table_lock_defers_task_switch();
  handler_defers_task_switch();
  debugger_stop_holds_the_task();
  task_root_exit_and_fault();
  cap_stops_the_task_until_the_next_period();
  deferred_time_is_charged_to_the_cap();
  cap_covers_the_whole_chain();
  sleeping_root_wakes_on_the_alarm();
  boards_without_an_alarm_keep_the_old_behaviour();
  thread_side_never_writes_the_alarm();
  suspended_root_yields_the_core();
  debug_stop_charges_the_cap();
  terminated_borrower_is_not_expired();
  retired_task_root_has_no_owner();
  yield_primitive_returns_to_the_current_lender();
  spawn_reclaims_dead_threads();
  sources_arrive_in_order_and_coalesce();
  no_wakeup_is_lost();
  level_drops_the_leftover_and_edge_keeps_it();
  unregistered_sources_are_not_delivered();
  faulted_source_alone_stays_masked();
  a_receiver_is_recognised_after_lending();
  higher_receiver_preempts_and_the_cap_holds_it();
  donation_runs_the_owner_until_it_yields();
  receivers_are_spawned_parked();
  a_failed_creation_leaves_nothing();
#if defined(SHIZUKU_TASK_SMP)
  a_receiver_is_never_ready_before_it_is_a_root();
#endif
  a_yield_that_ends_no_donation_keeps_its_number();
  a_proxy_that_exits_is_not_resumed(false);
  a_proxy_that_exits_is_not_resumed(true);
  a_preempted_exiting_borrower_returns_to_its_lender();
  a_fault_ends_the_donation();
  an_exhausted_donor_hands_over_the_clock(0);
  an_exhausted_donor_hands_over_the_clock(1);
  a_tick_inside_the_charge_is_charged_once();
  a_tick_inside_the_arming_does_not_charge_the_new_chunk();
  a_late_tick_does_not_charge_the_time_not_run();
  random_interrupt_schedules();
#if defined(SHIZUKU_TASK_SMP)
  notify_from_the_other_core_is_refused();
  per_core_reads_survive_migration();
#endif
#if defined(SHIZUKU_TASK_SMP)
  remote_resume_wakes_a_held_task();
#endif
  resume_in_chain();
  lend_to_ancestor();
  lend_to_expired_ancestor();
  for (uint32_t depth : {1u, 8u, 31u}) {
    nested_expiry(depth);
    nested_yield(depth);
  }
  inner_never_exceeds_outer();
  same_deadline(31);
  table_lock_defers_preemption();
  kernel_object_is_preemptible_and_not_pinned();
  handler_defers_then_cascades();
  clock_wraps();
  huge_amount_is_clamped();
  std::printf("[TEST] PASS\n");
  return 0;
}
