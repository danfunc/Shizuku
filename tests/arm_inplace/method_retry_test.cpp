// 再試行できるエラー (object_error::RETRY) を、実物の kernel object の表と呼出し経路で確かめる。
// 2 コア・猶予期間なし (seq で読む構成)。「読んでいる途中の書換え」は sequence_snapshot::load の
// 試験用の口から、決まった欄を読む直前に差し込む。
void retry_test_load_hook(const volatile void *word);
#define SHIZUKU_SEQUENCE_SNAPSHOT_TEST_HOOK(word) retry_test_load_hook(word)

#include "shizuku/armv8m_resume.hpp"
#include "shizuku/native_call.hpp"
#include "tests/arm_inplace/arm_inplace_fixture.hpp"
#include "shizuku/templates/kernel_object.hpp"

namespace shizuku {
KERNEL kernel_instance;
}  // namespace shizuku

namespace {
struct table_arch {
  static uint32_t load_acquire32(volatile uint32_t *p) { return __atomic_load_n(p, __ATOMIC_ACQUIRE); }
};
struct table_kernel {
  using ARCH = table_arch;
  struct BOARD {
    static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::NONE;
  };
  struct call_ledger_entry {};
  static constexpr unsigned CORE_COUNT = 2;
};
using objects = shizuku::templates::kernel_object<table_kernel, 4, 2, 2, 1>;
uintptr_t method(uintptr_t, uintptr_t, uintptr_t, uintptr_t) { return 0; }

// 呼び手 1 が呼び先 2 (親子) を呼ぶ。
constexpr uint32_t CALLER = 1, TARGET = 2;

const volatile void *hook_at = nullptr;
void (*hook_action)() = nullptr;
}  // namespace

void retry_test_load_hook(const volatile void *word) {
  if (word != hook_at) return;
  hook_at = nullptr;  // 1 回だけ (action の中の load で入り直さない)
  hook_action();
}

namespace shizuku::selftest {
struct dispatcher_test_access {
  static objects table;
  static void initialize() {
    auto &caller = table.m_objects[CALLER];
    auto &target = table.m_objects[TARGET];
    caller.created = target.created = true;
    caller.creator_object = 0;
    target.creator_object = CALLER;
    target.kind = object_kind::PLAIN;
    target.methods[0] = method;
    target.instance_generation = 1;
    target.generation = 1;
    caller.generation = 1;
    assert(table.publish_descriptor(table.m_descriptors[CALLER][0], TARGET,
                                    reinterpret_cast<uintptr_t>(&method), 1));
  }
  static uint32_t &row_seq(uint32_t id) { return table.m_objects[id].seq; }
  static uint32_t &slot_seq() { return table.m_descriptors[CALLER][0].seq; }
  static uint32_t generation(uint32_t id) { return table.m_objects[id].generation; }
  static const void *created_word(uint32_t id) { return &table.m_objects[id].created; }
  static const void *creator_word(uint32_t id) { return &table.m_objects[id].creator_object; }
  static void set_created(uint32_t id, bool value) { table.m_objects[id].created = value; }
  static bool begin(uint32_t id) { return objects::row_write_begin(table.m_objects[id]); }
  static void end(uint32_t id) { objects::row_write_end(table.m_objects[id]); }
};
objects dispatcher_test_access::table{};
}  // namespace shizuku::selftest

namespace {
using access = shizuku::selftest::dispatcher_test_access;
using shizuku::object_error;

// 呼出し経路に実物の表の引きを渡す kobj。
struct table_kobj : mock_kobj {
  using method_t = objects::method_t;
  using callee_view = objects::callee_view;
  using descriptor_snapshot = objects::descriptor_snapshot;
  bool resolve_method_view_into(uintptr_t id, uintptr_t index, uintptr_t caller,
                                object_error &error, method_t &entry, callee_view &out) const {
    return access::table.resolve_method_view_into(id, index, caller, error, entry, out);
  }
  object_error resolve_method_descriptor(uint32_t caller, uint32_t index, uint32_t generation,
                                         descriptor_snapshot &out) const {
    return access::table.resolve_method_descriptor(caller, index, generation, out);
  }
};

using Adapter = shizuku::archs::armv8m_window_host<false>;
using K = mock_multicore_kernel<Adapter>;

struct caller_state {
  K kernel;
  table_kobj kobj;
  K::CONTEXT ctx{};
  alignas(32) stack_slot<Adapter> slot{};
  K::THREAD thread;
  caller_state() {
    ctx.sp = &slot.frame;
    ctx.exc_return = 0xFFFFFFFDu;
    ctx.stack_ceiling = reinterpret_cast<uintptr_t>(&slot) + sizeof(slot);
    ctx.control = Adapter::CONTROL_PRIV_PSP;
    slot.frame.pc = 0x10001000u;
    thread.base_object = CALLER;
    thread.call_stack.base_object_generation = 1;
  }
  bool call(uint32_t id) {
    slot.frame.r0 = 4;
    slot.frame.r1 = id;
    slot.frame.r2 = 0;
    slot.frame.r3 = 42;
    return shizuku::native::try_call_method_in_place(kernel, thread, ctx, kobj, make_test_core<Adapter>(0));
  }
  bool call_descriptor() {
    slot.frame.r0 = 33;
    slot.frame.r1 = 0;
    slot.frame.r2 = 42;
    return shizuku::native::try_call_descriptor_in_place(kernel, thread, ctx, kobj, make_test_core<Adapter>(0));
  }
  // 拒否の応答。呼び先へ入らず、呼出しの記録・スタック・世代が変わらない。
  void expect_refused(bool moved, object_error error) const {
    assert(!moved);
    assert(slot.frame.r0 == static_cast<uint32_t>(error));
    assert(slot.frame.r1 == 0);
    assert(ctx.sp == &slot.frame);
    assert(slot.frame.pc == 0x10001000u);
    assert(ctx.control == Adapter::CONTROL_PRIV_PSP);
    assert(thread.call_stack.depth == 0 && thread.call_stack.call_count == 0);
    assert(thread.call_stack.top == 0);
    assert(slot.record.object == 0);
    assert(thread.base_object == CALLER && thread.call_stack.base_object_generation == 1);
    assert(access::generation(TARGET) == 1 && access::generation(CALLER) == 1);
  }
};

// action を欄 word の読みの直前に差し込んで CALL_METHOD し、応答を確かめる。
void refused_while(const volatile void *word, void (*action)(), uint32_t id, object_error error) {
  caller_state c;
  hook_at = word;
  hook_action = action;
  const bool moved = c.call(id);
  assert(hook_at == nullptr);  // 差し込みが実際に起きた
  c.expect_refused(moved, error);
}

void succeeds() {
  caller_state c;
  assert(c.call(TARGET));
  assert(c.thread.call_stack.depth == 1 && c.slot.record.object == TARGET);
  assert(c.slot.frame.r0 == 42);
}
}  // namespace

int main() {
  access::initialize();
  succeeds();

  // 呼び先 / 呼び手の行が書換え中 (seq 奇数)。書換えが終われば同じ引数で成功する。
  for (uint32_t id : {TARGET, CALLER}) {
    assert(access::begin(id));
    caller_state c;
    c.expect_refused(c.call(TARGET), object_error::RETRY);
    access::end(id);
    assert(c.call(TARGET));
    assert(c.thread.call_stack.depth == 1);
  }

  // 読んでいる途中で版が動く (呼び先 / 呼び手の行が書換えを 1 回終えた)。
  refused_while(access::creator_word(CALLER),
                [] { assert(access::begin(TARGET)); access::end(TARGET); }, TARGET, object_error::RETRY);
  succeeds();
  refused_while(access::creator_word(CALLER),
                [] { assert(access::begin(CALLER)); access::end(CALLER); }, TARGET, object_error::RETRY);
  succeeds();

  // 未生成の行: 静止していれば BAD_OBJECT、読む途中で書換えが始まれば RETRY。
  caller_state absent;
  absent.expect_refused(absent.call(3), object_error::BAD_OBJECT);
  refused_while(access::created_word(3), [] { assert(access::begin(3)); }, 3, object_error::RETRY);
  access::set_created(3, true);  // 書き手が作り終える (親子でないので権限で断る)
  access::end(3);
  caller_state made;
  made.expect_refused(made.call(3), object_error::NOT_PRIVILEGED);
  access::set_created(3, false);
  caller_state range;
  range.expect_refused(range.call(4), object_error::BAD_OBJECT);

  // 版が尽きた行は奇数のまま戻らないので、再試行させない。
  for (uint32_t id : {TARGET, CALLER}) {
    const uint32_t saved = access::row_seq(id);
    access::row_seq(id) = UINT32_MAX - 1u;
    assert(!access::begin(id));
    caller_state c;
    c.expect_refused(c.call(TARGET), object_error::BAD_OBJECT);
    access::row_seq(id) = saved;
  }

  // CALL_METHOD_DESCRIPTOR: 項目が書換え中なら RETRY、尽きた項目は STALE のまま。
  const uint32_t slot_seq = access::slot_seq();
  access::slot_seq() = slot_seq + 1u;
  caller_state d;
  d.expect_refused(d.call_descriptor(), object_error::RETRY);
  access::slot_seq() = UINT32_MAX;
  d.expect_refused(d.call_descriptor(), object_error::STALE_DESCRIPTOR);
  access::slot_seq() = slot_seq + 2u;
  assert(d.call_descriptor());
  assert(d.thread.call_stack.depth == 1 && d.slot.record.object == TARGET);

  std::puts("method_retry_test: PASS");
}
