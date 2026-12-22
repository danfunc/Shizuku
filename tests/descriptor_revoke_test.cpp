// 記述子の取消し (状態語・逆リンク・猶予期間) を、実物の kernel object の書き手で確かめる。
// 板は猶予期間だけ 2 コアの doorbell にした host 用 (tests/descriptor_revoke_config)。
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/object_api.hpp"

#include <cassert>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>

#ifdef NDEBUG
#error "descriptor_revoke_test requires assertions"
#endif

#include "chips/esp32_c5/chip.hpp"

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
    o.methods[0] = reinterpret_cast<K::method_t>(uintptr_t{0x42030000u} + id * 16);
    o.generation = 1;
    o.instance_generation = 1;
  }
  static uint32_t create(uint32_t target, object_error &error) {
    error = object_error::OK;
    return static_cast<uint32_t>(ko().create_method_descriptor(target, 0, error));
  }
  static uintptr_t grant(uint32_t target) {
    object_error error{};
    return ko().grant_region(target, 0, 0, error);
  }
  static uintptr_t export_method(uintptr_t entry) {
    object_error error{};
    return ko().export_method(1, entry, error);
  }
  static uintptr_t replace(uint32_t id) {
    object_error error{};
    return ko().create_object(id, 0x42090000u, OBJECT_REPLACE, error);
  }
  static object_error resolve(uint32_t owner, uint32_t index) {
    K::descriptor_snapshot out;
    return ko().resolve_method_descriptor(owner, index, ko().object_generation(owner), out);
  }
  static uint32_t state(uint32_t owner, uint32_t index) { return ko().m_descriptors[owner][index].state; }
  static uint32_t lock_word() { return ko().m_table_lock; }
  static bool consistent() { return ko().descriptors_consistent(); }
  static uintptr_t grant_window(uint32_t target, uintptr_t base, uintptr_t limit) {
    object_error error{};
    return ko().grant_region(target, base, limit, error);
  }
  // 読み手 (戻り側) が見る値と、使っていない面の値。
  static bool lent(uint32_t id, uintptr_t base, uintptr_t limit) {
    const auto window = ko().return_region(id);
    return window.base == base && window.limit == limit;
  }
  static bool back_face(uint32_t id, uintptr_t base, uintptr_t limit) {
    const auto &face = ko().m_grant.slot[id][ko().m_grant.current[id] ^ 1u];
    return face.base == base && face.limit == limit;
  }
  static bool faces_consistent() { return ko().grant_faces_consistent(); }
  static auto &row(uint32_t id) { return ko().m_objects[id]; }
  static uint32_t linked(uint32_t callee) {
    uint32_t n = 0;
    for (uint16_t link = ko().m_objects[callee].links.descriptors; link != K::NO_LINK;
         link = ko().descriptor_at(link - 1u).link.next)
      ++n;
    return n;
  }
};
}  // namespace selftest
}  // namespace shizuku

namespace {
using access = shizuku::selftest::dispatcher_test_access;
// doorbell の模型。requested = 発行した番号、acked = 全コアが応答した番号。
uint32_t requested, acked;
bool answer = true;      // false の間、他コアは応答しない
uint32_t waits;          // 待った回数
uint32_t waited_ticket;  // 最後に待った番号
void (*at_wait)();       // 待ちに入った時点の表を調べる
}  // namespace

namespace shizuku::boards {
uint32_t revoke_host_board::quiesce_request() { return ++requested; }
bool revoke_host_board::quiesce_done(uint32_t ticket) { return static_cast<int32_t>(acked - ticket) >= 0; }
bool revoke_host_board::quiesce_wait(uint32_t ticket) {
  // 表の錠を持ったまま待つと、相手のコアが錠を取る svc から出られず deadlock する。
  assert(access::lock_word() == 0);
  ++waits;
  waited_ticket = ticket;
  if (at_wait) at_wait();
  if (answer) acked = requested;
  return answer;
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
  constexpr uint32_t A = 10, B = 11, OWNER = 12;
  constexpr uint32_t CAPACITY = KERNEL_OBJECT::METHOD_DESCRIPTOR_CAPACITY;
  constexpr auto OK = object_error::OK, BAD = object_error::BAD_DESCRIPTOR,
                 STALE = object_error::STALE_DESCRIPTOR;

  alignas(8) static uint8_t thread_storage[KERNEL::thread_record_bytes() * 2];
  alignas(8) static KERNEL::call_ledger_entry ledger[32];
  kernel_instance.set_thread_storage(thread_storage, sizeof(thread_storage));
  access::init_links();
  access::object(KOBJ, KERNEL_OBJECT::NO_OBJECT);
  access::object(APP, KERNEL_OBJECT::NO_OBJECT);
  access::object(A, APP);
  access::object(B, APP);
  access::object(OWNER, APP);
  kernel_instance.set_object_handler(0x42010000u, KOBJ);
  const auto run_as = [&](uint32_t object) {
    kernel_instance.set_thread_ledger(0, ledger, 32, object, (uint32_t)object_kind::PLAIN, KOBJ,
                                      0x42010000u, access::ko().object_generation(object));
  };

  object_error error{};
  // 未使用の項目は BAD。同じ呼び先への項目は 1 本の逆リンクに並ぶ (持ち主 2 つ)。
  assert(access::resolve(APP, 0) == BAD);
  run_as(APP);
  assert(access::create(A, error) == 0 && error == OK);
  assert(access::create(B, error) == 1 && error == OK);
  assert(access::create(A, error) == 2 && error == OK);
  run_as(B);  // B は APP の子なので A は呼べない。APP (親) への項目を作る
  assert(access::create(APP, error) == 0 && error == OK);
  run_as(A);
  assert(access::create(A, error) == 0 && error == OK);
  assert(access::linked(A) == 3 && access::linked(B) == 1 && access::linked(APP) == 1);
  assert(access::resolve(APP, 0) == OK && access::resolve(APP, 2) == OK && access::resolve(A, 0) == OK);
  assert(access::consistent());

  // 監査: 呼び先の行の欄を取消し無しで書き換えると、どの欄でも食い違いとして見つける。
  {
    const auto tampered = [](auto &field, auto value) {
      const auto saved = field;
      field = value;
      const bool detected = !access::consistent();
      field = saved;
      return detected && access::consistent();
    };
    auto &row = access::row(A);
    assert(tampered(row.methods[0], reinterpret_cast<KERNEL_OBJECT::method_t>(uintptr_t{0x42090010u})));
    assert(tampered(row.parent_handler_entry, uintptr_t{0x42010020u}));
    assert(tampered(row.parent_handler_object, APP));
    assert(tampered(row.region_base, uintptr_t{0x40800000u}));
    assert(tampered(row.region_limit, uintptr_t{0x40801000u}));
    assert(tampered(row.instance_generation, 2u));
    assert(tampered(row.flags, static_cast<uint32_t>(OBJECT_UNPRIVILEGED)));
    assert(tampered(row.native_route, false));
    assert(tampered(row.native_call_flags, KERNEL_OBJECT::ROW_FLAG_NATIVE_CALL_DENIED));
  }

  // 計数器を持たない構成 (ESP32-C5) でも監査の時計は翻訳でき、時間を積まない。
  static_assert(!shizuku::chips::esp32_c5::chip::arch_type::HAS_CYCLE_COUNTER);
  assert(KERNEL_OBJECT::audit_clock<shizuku::chips::esp32_c5::chip::arch_type>() == 0);

  // ---- 貸与窓の 2 面公開 -------------------------------------------------------
  static_assert(KERNEL_OBJECT::GRANT_TWO_FACES);
  {
    static constexpr uintptr_t W1 = 0x40800000u, W2 = 0x40800100u, W3 = 0x40800200u,
                               SIZE = 0x80u;
    run_as(APP);
    assert(access::lent(OWNER, 0, 0) && access::faces_consistent());
    // 返った時点で読み手に新しい組が見える。猶予期間を 2 回通る (面の切替えと、保存済みの像の破棄)。
    waits = 0;
    assert(access::grant_window(OWNER, W1, W1 + SIZE) == 1 && waits == 2);
    assert(access::lent(OWNER, W1, W1 + SIZE) && access::faces_consistent());
    // 猶予期間の中 (応答前): 新しい組が公開済みで、旧面はそのまま。続く書換えは旧面を書く前に
    // この猶予期間を待つ。
    at_wait = [] {
      assert(access::lent(OWNER, W2, W2 + SIZE) && access::back_face(OWNER, W1, W1 + SIZE));
      // 2 つ目の書き手が最初に待ちに入った時点では、旧面はまだ書かれていない。
      at_wait = [] {
        at_wait = nullptr;
        assert(access::lent(OWNER, W2, W2 + SIZE) && access::back_face(OWNER, W1, W1 + SIZE));
      };
      assert(access::grant_window(OWNER, W3, W3 + SIZE) == 1);
    };
    waits = 0;
    assert(access::grant_window(OWNER, W2, W2 + SIZE) == 1);
    // 外側 2 回 + 内側 3 回 (旧面の待ち 1 回と、書き手の 2 回)。
    assert(at_wait == nullptr && waits == 5);
    assert(access::lent(OWNER, W3, W3 + SIZE) && access::faces_consistent());
    // 差し替え (REPLACE) は貸与窓を変えない。面と行は一致したまま。
    assert(access::replace(OWNER) == OWNER);
    assert(access::lent(OWNER, W3, W3 + SIZE) && access::faces_consistent());
    // 取消し。
    waits = 0;
    assert(access::grant_window(OWNER, 0, 0) == 1 && waits == 2);
    assert(access::lent(OWNER, 0, 0) && access::faces_consistent());
    // 監査: 面を通さずに行の窓を書き換えると食い違いになる。
    auto &row = access::row(OWNER);
    row.region_base = W1;
    assert(!access::faces_consistent());
    row.region_base = 0;
    assert(access::faces_consistent());
  }

  // GRANT_REGION: A を指す全項目が待ちに入る前に REVOKED (STALE)。無関係な項目は VALID のまま。
  run_as(APP);
  waits = 0;
  at_wait = [] {
    assert(access::resolve(10, 0) == object_error::STALE_DESCRIPTOR);
    assert(access::resolve(1, 0) == object_error::STALE_DESCRIPTOR);
    assert(access::resolve(1, 2) == object_error::STALE_DESCRIPTOR);
  };
  assert(access::grant(A) == 1);
  at_wait = nullptr;
  assert(waits == 2 && waited_ticket == requested);
  assert(access::resolve(APP, 0) == STALE && access::resolve(APP, 2) == STALE &&
         access::resolve(A, 0) == STALE);
  assert(access::state(APP, 0) == KERNEL_OBJECT::DESCRIPTOR_REVOKED);
  assert(access::resolve(APP, 1) == OK && access::resolve(B, 0) == OK);
  assert(access::linked(A) == 0 && access::consistent());
  // 誰も指していなくても猶予期間は待つ (先に取り消した別の書き手の分が残りうる)。
  waits = 0;
  assert(access::grant(A) == 1 && waits == 2);
  // REVOKED の番号は持ち主の世代の中で再利用しない。
  assert(access::create(A, error) == 3 && error == OK);
  assert(access::resolve(APP, 0) == STALE && access::resolve(APP, 3) == OK);

  // EXPORT_METHOD: 自分を指す項目を取り消す。
  run_as(B);
  waits = 0;
  assert(access::export_method(0x42040000u) == B && waits == 1);
  assert(access::resolve(APP, 1) == STALE && access::resolve(B, 0) == OK && access::consistent());

  // 逆リンクの中間を外す: APP への列を B → OWNER → A の順で作り、中間の持ち主 OWNER を差し替える。
  run_as(APP);
  assert(access::create(A, error) == 4 && error == OK);
  run_as(OWNER);
  assert(access::create(OWNER, error) == 0 && error == OK);
  assert(access::create(APP, error) == 1 && error == OK);
  run_as(A);
  assert(access::create(APP, error) == 1 && error == OK);
  run_as(APP);
  assert(access::create(OWNER, error) == 5 && error == OK);
  assert(access::linked(APP) == 3 && access::linked(OWNER) == 2);
  waits = 0;
  assert(access::replace(OWNER) == OWNER && waits == 1);
  assert(access::state(OWNER, 0) == KERNEL_OBJECT::DESCRIPTOR_DRAINING &&
         access::state(OWNER, 1) == KERNEL_OBJECT::DESCRIPTOR_DRAINING);
  assert(access::resolve(OWNER, 0) == BAD);    // 持ち主の差し替え: BAD (従来どおり)
  assert(access::resolve(APP, 5) == STALE);    // 呼び先の差し替え: STALE (従来どおり)
  assert(access::resolve(B, 0) == OK && access::resolve(A, 1) == OK);
  assert(access::linked(APP) == 2 && access::linked(OWNER) == 0 && access::linked(A) == 2 &&
         access::consistent());

  // 猶予期間の間は DRAINING の番号を使わない (他コアが応答しない)。
  answer = false;
  run_as(APP);
  assert(access::replace(OWNER) == OWNER);      // 新しい番号を持ち主に記録する
  run_as(OWNER);
  uint32_t index = access::create(OWNER, error);
  assert(error == OK && index == 2);            // 番号 0, 1 は DRAINING のまま飛ばす
  assert(access::state(OWNER, 0) == KERNEL_OBJECT::DESCRIPTOR_DRAINING);
  answer = true;
  waits = 0;
  index = access::create(OWNER, error);
  assert(error == OK && index == 0 && waits == 1);  // 応答が揃えば先頭から使える
  assert(access::resolve(OWNER, 0) == OK && access::consistent());

  // 上限: 1 持ち主の全項目を同じ呼び先につなぎ、まとめて取り消す。
  run_as(OWNER);
  for (uint32_t i = 2; i < CAPACITY; ++i) {
    access::create(OWNER, error);
    assert(error == OK);
  }
  access::create(OWNER, error);
  assert(error == object_error::NO_DESCRIPTOR);
  assert(access::linked(OWNER) == CAPACITY && access::consistent());
  run_as(APP);
  assert(access::grant(OWNER) == 1);
  for (uint32_t i = 0; i < CAPACITY; ++i) assert(access::resolve(OWNER, i) == STALE);
  assert(access::linked(OWNER) == 0 && access::consistent());

  // handler の付替え: 新 handler 宛ての項目は、新しい入口を公開する前に取り消して待つ。
  assert(access::create(B, error) == 6 && error == OK);
  waits = 0;
  at_wait = [] { assert(access::resolve(1, 6) == object_error::STALE_DESCRIPTOR &&
                        kernel_instance.svc_handler_object() == KERNEL_OBJECT::KERNEL_OBJECT_ID); };
  kernel_instance.set_object_handler(0x42050000u, B);
  at_wait = nullptr;
  assert(waits == 1 && kernel_instance.svc_handler_object() == B);
  assert(access::resolve(APP, 6) == STALE && access::consistent());

  // 付替えの猶予期間中 (錠の外) に状態が変わる。取り直した後で確かめ直し、拒否の旗と
  // handler の ID が食い違わないこと。
  const auto denied = [](uint32_t id) {
    return (access::row(id).native_call_flags & KERNEL_OBJECT::ROW_FLAG_NATIVE_CALL_DENIED) != 0;
  };
  // (1) 別の付替えが割り込んで先に終わる。
  at_wait = [] { at_wait = nullptr; kernel_instance.set_object_handler(0x42050000u, OWNER); };
  kernel_instance.set_object_handler(0x42050000u, A);
  assert(at_wait == nullptr && kernel_instance.svc_handler_object() == A);
  assert(denied(A) && !denied(OWNER) && !denied(B) && access::consistent());
  // (2) 新しい handler の行が差し替えられ、その新しい行への記述子まで作られる。
  static uint32_t raced;
  at_wait = [] {
    at_wait = nullptr;
    object_error error{};
    assert(access::replace(B) == B);
    raced = access::create(B, error);
    assert(error == object_error::OK);
  };
  waits = 0;
  kernel_instance.set_object_handler(0x42050000u, B);
  assert(at_wait == nullptr && kernel_instance.svc_handler_object() == B);
  assert(denied(B) && !denied(A));
  assert(access::resolve(APP, raced) == STALE && access::consistent());

  // 全部の枠が猶予期間中の DRAINING なら、満杯 (NO_DESCRIPTOR) ではなく RETRY。
  // 何も作らず、応答が揃えば同じ引数で成功する。
  constexpr uint32_t C = 13;
  access::object(C, APP);
  run_as(C);
  for (uint32_t i = 0; i < CAPACITY; ++i) {
    access::create(C, error);
    assert(error == OK);
  }
  access::create(C, error);
  assert(error == object_error::NO_DESCRIPTOR);  // 本当に満杯
  answer = false;
  run_as(APP);
  assert(access::replace(C) == C);
  run_as(C);
  access::create(C, error);
  assert(error == object_error::RETRY);
  for (uint32_t i = 0; i < CAPACITY; ++i)
    assert(access::state(C, i) == KERNEL_OBJECT::DESCRIPTOR_DRAINING);
  assert(access::linked(C) == 0 && access::lock_word() == 0 && access::consistent());
  answer = true;
  assert(access::create(C, error) == 0 && error == OK);
  assert(access::resolve(C, 0) == OK && access::consistent());

  std::puts("descriptor_revoke_test: PASS");
}
