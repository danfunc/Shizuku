// 貸与窓の取消しと、呼出しの記録に保存した再開の像の競合。
// 書き手 (grant_region)、貸与窓の 2 面、窓の世代、quiescence の domain は実物。走っているコアの MPU の
// 影と、再開・CALL・EXIT の順序は模型 (本物は arch/armv8m/armv8m.hpp の asm で host では動かない)。
//   再開   : 貸与窓を読む → 後で世代を読んで影に張る (program_unprivileged_resume の順)
//   CALL   : 影を像へ写す (save_resume_image) → 呼び先の窓を張る
//   EXIT   : 像の世代が今と同じなら像を書き戻し、違えば引き直す (restore_unprivileged_resume)
//   doorbell: 走っている object の窓を引き直す (armv8m_refresh_running_grant)。値が変われば世代は 0
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/object_api.hpp"

#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef NDEBUG
#error "grant_revoke_epoch_test requires assertions"
#endif

namespace shizuku {
KERNEL kernel_instance;
extern KERNEL_OBJECT kernel_object_instance;

namespace selftest {
struct dispatcher_test_access {
  using K = KERNEL_OBJECT;
  static K &ko() { return kernel_object_instance; }
  static void init_links() {
    ko().reset_descriptor_links();
    for (auto &owner : ko().m_descriptors)
      for (auto &d : owner) d.callee = K::DESCRIPTOR_NONE;
  }
  static void object(uint32_t id, uint32_t creator) {
    auto &o = ko().m_objects[id];
    o.created = true;
    o.creator_object = creator;
    o.kind = object_kind::PLAIN;
    o.parent_handler_object = K::KERNEL_OBJECT_ID;
    o.parent_handler_entry = 0x42010000u;
    o.native_route = true;
    o.generation = 1;
    o.instance_generation = 1;
  }
  static uintptr_t grant_window(uint32_t target, uintptr_t base, uintptr_t limit) {
    object_error error{};
    return ko().grant_region(target, base, limit, error);
  }
  static auto return_region(uint32_t id) { return ko().return_region(id); }
  static uint32_t lock_word() { return ko().m_table_lock; }
};
}  // namespace selftest
}  // namespace shizuku

namespace {
using access = shizuku::selftest::dispatcher_test_access;

constexpr uint32_t CORES = 2, REMOTE = 1;
constexpr uint32_t X = 12, Y = 11;  // X: 貸与窓を持つ object。Y: 窓の無い呼び先
constexpr uintptr_t BASE = 0x40800000u, LIMIT = BASE + 0x80u;

uint32_t epoch_now() { return shizuku::ARCH::bounds_table::window_epoch(); }

struct shadow {
  uintptr_t base = 0, limit = 0;
  uint32_t epoch = 0;
};
struct core_model {
  uint32_t object = shizuku::KERNEL_OBJECT::ROOT_OBJECT;
  shadow mpu;
} cores[CORES];

// 再開の後半: 先に読んだ貸与窓を、今読んだ世代と一緒に張る。
template <class Window> void program(uint32_t core, const Window &seen) {
  cores[core].mpu = {seen.base, seen.limit, epoch_now()};
}
void resume(uint32_t core) { program(core, access::return_region(cores[core].object)); }
shadow call(uint32_t core, uint32_t callee) {
  const shadow image = cores[core].mpu;
  cores[core].object = callee;
  resume(core);
  return image;
}
bool exit_to(uint32_t core, uint32_t caller, const shadow &image) {
  cores[core].object = caller;
  if (image.epoch != epoch_now()) {
    resume(core);
    return false;
  }
  cores[core].mpu = image;
  return true;
}

struct doorbell_shadow {
  static void invalidate(uint32_t core) {
    const auto window = access::return_region(cores[core].object);
    shadow &mpu = cores[core].mpu;
    if (mpu.base != window.base || mpu.limit != window.limit) mpu = {window.base, window.limit, 0};
  }
};

void (*script)();  // 次の ring 1 回ぶんの、相手のコアの動き
void take_doorbells();

struct port {
  static void enable(uint32_t) {}
  static void ring() {
    if (auto *const run = script) {
      script = nullptr;
      run();
    } else {
      take_doorbells();
    }
  }
  static void clear() {}
  static bool can_wait() { return true; }
  static uint64_t now_us() { return 0; }
  static void relax() { std::abort(); }  // ring の中で全コアが応答する
  static void fail(const char *) { std::abort(); }
};

shizuku::quiescence::domain<shizuku::quiescence::mode::DOORBELL, CORES, port, doorbell_shadow> bell;

void take_doorbells() {
  for (uint32_t core = 0; core < CORES; ++core) bell.on_doorbell(core);
}

bool any_core_holds_old_window() {
  for (const auto &core : cores)
    if (core.mpu.limit == LIMIT) return true;
  return false;
}
}  // namespace

namespace shizuku::boards {
uint32_t revoke_host_board::quiesce_request() { return bell.request(); }
bool revoke_host_board::quiesce_done(uint32_t ticket) { return bell.done(ticket); }
bool revoke_host_board::quiesce_wait(uint32_t ticket) {
  assert(access::lock_word() == 0);  // 錠を持ったまま待たない
  return bell.wait(ticket);
}
bool revoke_host_board::quiesce() { return quiesce_wait(quiesce_request()); }
}  // namespace shizuku::boards

extern "C" void shizuku_rv32_return_stub() {}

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
  out = 1000;
  return true;
}
int esp32_c6::dma_claim() { std::abort(); }
void esp32_c6::dma_copy(int, const void *, void *, uint32_t) { std::abort(); }
bool esp32_c6::dma_busy(int) { std::abort(); }
void esp32_c6::dma_release(int) { std::abort(); }
uint64_t esp32_c6::time_us() { return 1000; }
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
void plic_vector_mode::timer_oneshot(unsigned int) {}
uint32_t plic_vector_mode::timer_remaining(bool &) { return 0; }
void plic_vector_mode::timer_cancel() {}
void plic_vector_mode::pend_context_switch() {}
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
  base = 0;
  limit = 0;
  return false;
}
bool plic_vector_mode::user_stack_bounds(uint32_t, uintptr_t &base, uintptr_t &limit) {
  base = 0;
  limit = 0;
  return false;
}
template <class Context, class Frame>
void plic_vector_mode::enter_u_object(Context &, Frame &, uint32_t) {}
template void plic_vector_mode::enter_u_object<shizuku::ARCH::context_t, shizuku::ARCH::exception_frame_t>(
    shizuku::ARCH::context_t &, shizuku::ARCH::exception_frame_t &, uint32_t);
#endif
}  // namespace shizuku::chips::esp32_c6

using namespace shizuku;

int main() {
  constexpr uint32_t KOBJ = KERNEL_OBJECT::KERNEL_OBJECT_ID;
  constexpr uint32_t APP = KERNEL_OBJECT::ROOT_OBJECT;
  static shadow image;           // 相手のコアが CALL で記録へ写した像
  static uintptr_t seen_base, seen_limit;  // 再開が面の切替え前に読んだ貸与窓

  alignas(8) static uint8_t thread_storage[KERNEL::thread_record_bytes() * 2];
  alignas(8) static KERNEL::call_ledger_entry ledger[32];
  kernel_instance.set_thread_storage(thread_storage, sizeof(thread_storage));
  access::init_links();
  access::object(KOBJ, KERNEL_OBJECT::NO_OBJECT);
  access::object(APP, KERNEL_OBJECT::NO_OBJECT);
  access::object(Y, APP);
  access::object(X, APP);
  for (uint32_t core = 0; core < CORES; ++core) bell.join(core);
  kernel_instance.set_object_handler(0x42010000u, KOBJ);
  kernel_instance.set_thread_ledger(0, ledger, 32, APP, (uint32_t)object_kind::PLAIN, KOBJ,
                                    0x42010000u, access::ko().object_generation(APP));

  // 相手のコアは SVC の中で、再開が貸与窓を読んだところ (doorbell は保留中)。
  const auto lend_and_read = [] {
    assert(access::grant_window(X, BASE, LIMIT) == 1);
    cores[REMOTE].object = X;
    const auto window = access::return_region(X);
    seen_base = window.base;
    seen_limit = window.limit;
    assert(seen_limit == LIMIT);
  };
  // 面が切り替わった後で世代を読み、CALL が像を写して Y へ移り、Y で doorbell を受ける。
  static const auto race_then_call = [] {
    assert(access::return_region(X).limit == 0);
    program(REMOTE, shadow{seen_base, seen_limit, 0});
    image = call(REMOTE, Y);
    // 穴の再現: 取り消した窓を持つ像が、今の世代を名乗っている。
    assert(image.limit == LIMIT && image.epoch == epoch_now());
    take_doorbells();
  };

  // 順序 1: EXIT は取消しが返った後。
  lend_and_read();
  script = [] { race_then_call(); };
  assert(access::grant_window(X, 0, 0) == 1);
  assert(script == nullptr);
  assert(!any_core_holds_old_window());
  assert(image.epoch != epoch_now());
  assert(!exit_to(REMOTE, X, image));
  assert(!any_core_holds_old_window());

  // 順序 2: X で保存し、1 回目の doorbell に応答した Y で、世代がもう一度進む前に EXIT する。
  lend_and_read();
  script = [] {
    race_then_call();
    const bool restored = exit_to(REMOTE, X, image);
    assert(restored && cores[REMOTE].mpu.limit == LIMIT);  // 保留中の doorbell はもう無い
  };
  assert(access::grant_window(X, 0, 0) == 1);
  assert(script == nullptr);
  assert(!any_core_holds_old_window());
  assert(image.epoch != epoch_now());
  std::puts("grant_revoke_epoch_test: PASS");
}
