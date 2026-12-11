// 戻り口の巻き戻しが弾かれたとき、そのスレッドだけが止まり他へ渡ることを、本物の dispatch.cpp /
// thread.cpp で縛る host 試験。
//   1. 戻り口が撃つ EXIT を実際に弾かせ (UNWIND_REJECTED + kernel_error、深さは変わらない)、
//   2. 戻り口が次に踏む `udf #RETURN_STUB_TRAP_IMM` のフォールトを fault_dispatch に渡すと、
//      弾かれた応答 (r0 / r1) と pc が記録され、スレッドは TERMINATED、復帰先のスレッドが走る。
//   見分け (ARCH::return_stub_trapped) の否定側: UNDEFINSTR が無ければ pc を読まない、別の即値の
//   udf は戻り口と見なさない。
// 命令は試験用 ARCH の表 (host_code) に置き、frame の pc をその表へ引き直す (config.hpp)。
#include "shizuku/config.hpp"
#include "tests/arm_inplace/core_num_test_access.hpp"

#include <cassert>
#include <cstdio>
#include <cstring>
#ifdef NDEBUG
#error "This test requires assert()"
#endif

namespace shizuku {
KERNEL kernel_instance;
KERNEL_OBJECT kernel_object_instance;

namespace selftest {
struct dispatcher_test_access {
  static void declare(uint32_t id, uint32_t creator, uintptr_t entry) {
    auto &row = kernel_object_instance.m_objects[id];
    row.created = true;
    row.creator_object = creator;
    row.kind = object_kind::PLAIN;
    row.flags = 0;
    row.parent_handler_object = 0;
    row.parent_handler_entry = 0x42010000u;
    row.methods[0] = (KERNEL_OBJECT::method_t)entry;
    row.region_base = 0;
    row.region_limit = 0;
  }
};
}  // namespace selftest

template <>
call_request KERNEL_OBJECT::callee_request(uintptr_t id, uintptr_t entry_pc) const {
  call_request request{};
  request.entry_pc = entry_pc;
  request.callee_object = (uint32_t)id;
  request.callee_kind = (uint32_t)m_objects[id].kind;
  request.callee_generation = m_objects[id].instance_generation;
  request.parent_handler_object = m_objects[id].parent_handler_object;
  request.parent_handler_entry = m_objects[id].parent_handler_entry;
  request.protection = PROTECTION_PRIVILEGED;
  return request;
}
}  // namespace shizuku

// Link placeholders only: the ARM assembly veneers are not executed on host.
extern "C" void shizuku_armv8m_call_entry() {}
extern "C" void shizuku_armv8m_return_stub() {}

using namespace shizuku;
static_assert(ARCH::RETURN_STUB_TRAP_HOST_TEST,
              "return stub trap test must compile with its host fault registers");
static_assert(RETURN_STUB_TRAP_THUMB == 0xDE5Au, "T1 UDF #0x5A");

namespace {
constexpr uint32_t CFSR_UNDEFINSTR = 1u << 16;
constexpr uint32_t CFSR_DACCVIOL = 1u << 1;

uint32_t code_pc(unsigned index) { return ARCH::HOST_CODE_BASE + 2u * index; }

void predicate_cases() {
  ARCH::exception_frame_t frame{};
  ARCH::host_code[0] = RETURN_STUB_TRAP_THUMB;
  ARCH::host_code[1] = 0xDE5Bu;
  ARCH::host_code[2] = 0xBF00u; // nop
  // UNDEFINSTR が無い: pc の命令を読まない (読めない pc で落ちた場合もある)。
  frame.pc = code_pc(0);
  ARCH::host_code_reads = 0;
  assert(!ARCH::return_stub_trapped(frame, 0));
  assert(!ARCH::return_stub_trapped(frame, CFSR_DACCVIOL));
  assert(ARCH::host_code_reads == 0);
  // 戻り口の udf だけを戻り口と見なす。Thumb ビットが立った pc でも同じ。
  assert(ARCH::return_stub_trapped(frame, CFSR_UNDEFINSTR));
  frame.pc |= 1u;
  assert(ARCH::return_stub_trapped(frame, CFSR_UNDEFINSTR));
  frame.pc = code_pc(1);
  assert(!ARCH::return_stub_trapped(frame, CFSR_UNDEFINSTR));
  frame.pc = code_pc(2);
  assert(!ARCH::return_stub_trapped(frame, CFSR_UNDEFINSTR));
  assert(ARCH::host_code_reads == 4);
}
}  // namespace

int main() {
  predicate_cases();

  const auto core = core_num_test_access<ARCH::core_num>::make(0);
  alignas(16) static uint8_t stack[8192]{};
  alignas(16) static uint8_t recovery_stack[4096]{};
  alignas(8) static uint8_t thread_storage[2 * KERNEL::thread_record_bytes()];
  alignas(8) static KERNEL::call_ledger_entry ledger[8]{};
  alignas(8) static KERNEL::call_ledger_entry recovery_ledger[8]{};
  kernel_instance.set_thread_storage(thread_storage, sizeof(thread_storage));
  assert(kernel_instance.thread_count() == 2);
  kernel_instance.set_object_handler(0x42010000u, 0);
  kernel_instance.set_thread_ledger(0, ledger, 8, 1, (uint32_t)object_kind::PLAIN, 0, 0x42010000u);

  KERNEL::spawn_request recovery{};
  recovery.entry_pc = 0x42004000u;
  recovery.protection = PROTECTION_PRIVILEGED;
  recovery.affinity = 1u;
  recovery.stack_base = (uintptr_t)recovery_stack;
  recovery.stack_bytes = sizeof(recovery_stack);
  recovery.object_id = 1;
  recovery.ledger = recovery_ledger;
  recovery.ledger_capacity = 8;
  const auto spawned = kernel_instance.spawn(recovery);
  assert(spawned.error == kernel_error::OK && spawned.thread == 1);
  assert(kernel_instance.thread_state(1) == KERNEL::THREAD::state_t::READY);
  kernel_instance.set_recovery_thread(1);

  selftest::dispatcher_test_access::declare(1, 0, 0x42001000u);
  selftest::dispatcher_test_access::declare(2, 1, 0x42002000u);
  auto *context = kernel_instance.current_context();
  auto *caller = reinterpret_cast<KERNEL::FRAME *>(stack + sizeof(stack) - sizeof(KERNEL::FRAME) - 64);
  context->sp = caller;
  ARCH::stack_limit_set(*context, (uintptr_t)stack);
  ARCH::set_priv(*context, true);
  caller->pc = 0x42000100u;
  caller->r0 = (uint32_t)object_api::CALL_METHOD;
  caller->r1 = 2;
  caller->r2 = 0;
  caller->r3 = 0x51u;
  kernel_instance.svc_call_method(context, core);
  assert(kernel_instance.current_thread_id() == 0);
  assert(kernel_instance.current_depth() == 1);

  // 1. 呼び先の EXIT が深さの申告を誤る。1 枚も落とさず、応答だけが返る。
  auto *callee = context->sp;
  callee->r0 = (uint32_t)primitive::RETURN;
  callee->r1 = 5; // 今の深さ (1) より深い戻り先
  callee->r2 = 0x61u;
  callee->r3 = 0;
  callee->r12 = 0;
  kernel_instance.svc_exit_method(context, core);
  assert(kernel_instance.current_depth() == 1);
  assert(context->sp == callee);
  assert(callee->r0 == (uint32_t)object_error::UNWIND_REJECTED);
  assert(callee->r1 == (uint32_t)kernel_error::DEPTH_MISMATCH);

  // 2. 戻り口は SVC の次の udf を踏む。UsageFault (UNDEFINSTR) として受け口へ来る。
  callee->pc = code_pc(0);
  ARCH::host_cfsr = CFSR_UNDEFINSTR;
  assert(ARCH::faulted_in_thread_mode(*context));
  kernel_instance.fault_dispatch(context);

  const auto &failure = kernel_instance.return_stub_failures();
  assert(failure.count == 1);
  assert(failure.thread == 0);
  assert(failure.pc == code_pc(0));
  assert(failure.r0 == (uintptr_t)object_error::UNWIND_REJECTED);
  assert(failure.r1 == (uintptr_t)kernel_error::DEPTH_MISMATCH);
  assert(kernel_instance.faults().count == 1);
  assert(kernel_instance.faults().usagefault == 1);
  assert(ARCH::host_cfsr == 0);
  // 間違えた者だけが止まり、系は復帰先で続く。
  assert(kernel_instance.thread_state(0) == KERNEL::THREAD::state_t::TERMINATED);
  assert(kernel_instance.current_thread_id() == 1);
  assert(kernel_instance.thread_state(1) == KERNEL::THREAD::state_t::RUNNING);

  std::printf("[PASS] rejected return stub isolates only its thread\n");
  return 0;
}
