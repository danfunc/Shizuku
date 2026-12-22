#include <cassert>
#include <cstdint>
#include <type_traits>
#include "shizuku/templates/kernel_object.hpp"

struct mock_arch {
  static uint32_t load_acquire32(volatile uint32_t *p) {
    return __atomic_load_n(p, __ATOMIC_ACQUIRE);
  }
};
struct mock_kernel {
  using ARCH = mock_arch;
  struct BOARD {
    static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::NONE;
  };
  struct call_ledger_entry {};
  static constexpr unsigned CORE_COUNT = 2;
};
using objects = shizuku::templates::kernel_object<mock_kernel, 4, 2, 2, 1>;
static uintptr_t method(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }

namespace shizuku::selftest {
struct dispatcher_test_access {
  static void initialize(objects &o) {
    auto &caller = o.m_objects[1];
    auto &target = o.m_objects[2];
    caller.created = target.created = true;
    caller.creator_object = 0;
    caller.methods[0] = method;
    target.creator_object = 1;
    target.kind = shizuku::object_kind::PLAIN;
    target.parent_handler_object = 3;
    target.parent_handler_entry = 0x12345678;
    target.flags = 0;
    target.methods[0] = method;
    target.region_base = 0x1000;
    target.region_limit = 0x2000;
    target.instance_generation = 7;
  }
  // GRANT_REGION が行へ書く 2 欄と同じものを書く (handler.cpp は host で link できない)。
  static void set_grant(objects &o, unsigned id, uintptr_t base, uintptr_t limit) {
    o.m_objects[id].region_base = base;
    o.m_objects[id].region_limit = limit;
  }
  static bool publish(objects &o, unsigned callee) {
    return o.publish_descriptor(o.m_descriptors[1][0], callee, 0x1000, 0);
  }
  static bool snapshot(objects &o, objects::descriptor_snapshot &out) {
    return o.snapshot_descriptor(1, 0, out);
  }
  static void set_kernel_role(objects &o, unsigned id, bool role) {
    o.m_objects[id].kernel_role = role;
  }
  static void set_created(objects &o, unsigned id, bool created, uint32_t creator) {
    o.m_objects[id].created = created;
    o.m_objects[id].creator_object = creator;
  }
  static void sequence(objects &o, unsigned id, uint32_t value) {
    __atomic_store_n(&o.m_objects[id].seq, value, __ATOMIC_SEQ_CST);
  }
  static void flags(objects &o, unsigned id, uintptr_t value) {
    o.m_objects[id].flags = value;
  }
  static void set_grant_limit(objects &o, unsigned id, uint32_t limit) {
    o.m_objects[id].region_limit = limit;
  }
  static bool begin(objects &o, unsigned id) { return objects::row_write_begin(o.m_objects[id]); }
  static void end(objects &o, unsigned id) { objects::row_write_end(o.m_objects[id]); }
};
}

int main() {
  objects o{};
  using access = shizuku::selftest::dispatcher_test_access;
  access::initialize(o);
  shizuku::object_error error{};
  objects::method_t entry = nullptr;
  auto result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(result.found && error == shizuku::object_error::OK && entry == method);
  assert(result.view.region_base == 0x1000 && result.view.region_limit == 0x2000);
  assert(result.view.instance_generation == 7);
  assert(result.view.id == 2 && result.view.kind == shizuku::object_kind::PLAIN);
  assert(result.view.parent_handler_object == 3);
  assert(result.view.parent_handler_entry == 0x12345678);
  assert(result.view.privileged);
  assert(result.view.region_base == 0x1000 && result.view.region_limit == 0x2000);
  // 貸与窓の番地は uintptr_t のまま運ぶ: 64bit host の 4GiB 超が行・戻りの窓・記述子で切れない。
  static_assert(std::is_same_v<decltype(result.view.region_base), uintptr_t>);
  static_assert(std::is_same_v<decltype(result.view.region_limit), uintptr_t>);
  const uintptr_t high = sizeof(uintptr_t) == 8 ? static_cast<uintptr_t>(0x123456789000ull)
                                                : static_cast<uintptr_t>(0x20010000u);
  access::set_grant(o, 2, high, high + 0x100);
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(result.found && result.view.region_base == high && result.view.region_limit == high + 0x100);
  const auto lent = o.return_region(2);
  assert(lent.base == high && lent.limit == high + 0x100);
  assert(access::publish(o, 2));
  objects::descriptor_snapshot described{};
  assert(access::snapshot(o, described));
  assert(described.view.region_base == high && described.view.region_limit == high + 0x100);
  access::set_grant(o, 2, 0x1000, 0x2000);
  // Privilege is derived from flags in the same validated target-row snapshot.
  access::flags(o, 2, shizuku::OBJECT_UNPRIVILEGED);
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(result.found && !result.view.privileged);
  access::flags(o, 2, 0);
  // return_region は created と窓の 3 欄だけを seq の組で守る (3A)。
  auto live = o.return_region(2);
  assert(live.base == 0x1000 && live.limit == 0x2000);
  assert(o.return_region(0).base == 0 && o.return_region(0).limit == 0); // created していない行
  assert(o.return_region(4).base == 0 && o.return_region(4).limit == 0); // 範囲外
  assert(access::begin(o, 2)); // 書き手が行を差し替え中 (seq 奇数)
  live = o.return_region(2);
  assert(live.base == 0 && live.limit == 0);
  access::end(o, 2);
  live = o.return_region(2);
  assert(live.base == 0x1000 && live.limit == 0x2000);
  assert(!o.return_region_is_closed(2));
  assert(access::begin(o, 2));
  access::set_grant_limit(o, 2, 0);
  assert(!o.return_region_is_closed(2)); // zero from an uncommitted row
  const auto unstable = o.return_region<true>(2);
  assert(unstable.base == 0 && unstable.limit == 0);
  access::end(o, 2);
  assert(o.return_region_is_closed(2)); // stable zero, even with the old base
  const auto closed = o.return_region<true>(2);
  assert(closed.base == 0 && closed.limit == 0);
  assert(access::begin(o, 2));
  access::set_grant_limit(o, 2, 0x2000);
  access::end(o, 2);
  assert(!o.return_region_is_closed(2));
  const auto open = o.return_region<true>(2);
  assert(open.base == 0x1000 && open.limit == 0x2000);
  access::sequence(o, 2, 1);
  assert(!access::begin(o, 2));
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);
  const auto denied = o.return_region(2);
  assert(denied.base == 0 && denied.limit == 0);
  access::sequence(o, 2, 2);
  access::sequence(o, 1, 1);
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);
  access::sequence(o, 1, 2);
  result = o.resolve_method_view(2, 2, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_METHOD);
  result = o.resolve_method_view(2, 1, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::UNDECLARED_METHOD);
  result = o.resolve_method_view(2, 0, 3, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  assert(access::begin(o, 2));
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);
  access::end(o, 2);
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(result.found && error == shizuku::object_error::OK);
  access::sequence(o, 2, UINT32_MAX - 1u);
  assert(!access::begin(o, 2));
  result = o.resolve_method_view(2, 0, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);

  // Restore target seq and verify Candidate 4/5/7 invariants.
  access::sequence(o, 2, 2);
  // Child -> parent succeeds (parent-child bidirectional).
  result = o.resolve_method_view(1, 0, 2, error, entry);
  assert(result.found && error == shizuku::object_error::OK && entry == method);
  // Candidate 4: self-call refused with NOT_PRIVILEGED in both resolve_method_view and can_call_method.
  result = o.resolve_method_view(2, 0, 2, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  assert(!o.can_call_method(2, 2));
  assert(o.can_create_method_descriptor(2, 2));
  // Candidate 4: kernel_role does not bypass API 4, while API 32 descriptor creation keeps kernel_role.
  access::set_created(o, 3, true, 0);
  access::set_kernel_role(o, 3, true);
  result = o.resolve_method_view(2, 0, 3, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  assert(!o.can_call_method(3, 2));
  assert(o.can_create_method_descriptor(3, 2));
  // ROOT-like object (id=1, kernel_role=true) cannot call grandchild/unrelated object 3 via API 4.
  access::set_kernel_role(o, 1, true);
  result = o.resolve_method_view(3, 0, 1, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  access::set_kernel_role(o, 1, false);
  access::set_kernel_role(o, 3, false);
  // Candidate 7: NOT_PRIVILEGED precedes BAD_METHOD and UNDECLARED_METHOD.
  result = o.resolve_method_view(2, 2, 3, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  result = o.resolve_method_view(2, 1, 3, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  // Candidate 5: !tcreated precedes out-of-range caller (BAD_OBJECT before NOT_PRIVILEGED),
  // and out-of-range caller on a created target yields NOT_PRIVILEGED.
  result = o.resolve_method_view(2, 0, 99, error, entry);
  assert(!result.found && error == shizuku::object_error::NOT_PRIVILEGED);
  result = o.resolve_method_view(0, 0, 99, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);
  // Concurrent target update (odd seq) precedes NOT_PRIVILEGED and BAD_METHOD.
  assert(access::begin(o, 2));
  result = o.resolve_method_view(2, 2, 3, error, entry);
  assert(!result.found && error == shizuku::object_error::BAD_OBJECT);
  access::end(o, 2);
}
