#include <type_traits>
#include <cassert>
#include <cstdio>
#include <initializer_list>
#define SHIZUKU_C6_SKELETON_PERMITTED 1
#include "chips/esp32_c6/rv32_c6.hpp"
#include "boards/esp32_c6/esp32_c6.hpp"
#include "chips/esp32_c6/stop_capture.hpp"
#include "chips/esp32_c6/trap_api.hpp"

using arch = shizuku::archs::rv32_c6;
using board = shizuku::boards::esp32_c6;

// Context layout deduction concept validation
static_assert(shizuku::chips::esp32_c6::stop_capture::layout_of<arch::context_t>().object_bytes ==
                  sizeof(arch::context_t),
              "deduced layout size must match sizeof(arch::context_t)");
static_assert(shizuku::chips::esp32_c6::stop_capture::layout_of<arch::context_t>().sp_offset ==
                  offsetof(arch::context_t, sp),
              "deduced layout sp_offset must match offsetof");
static_assert(shizuku::chips::esp32_c6::stop_capture::layout_of<arch::context_t>().privileged_offset ==
                  offsetof(arch::context_t, privileged),
              "deduced layout privileged_offset must match offsetof");

// Policy concept validation for make_irq_dispatch_hooks
struct test_empty_policy {};
struct test_full_policy {
  static void on_enter(uint32_t, uint32_t) {}
  static void on_exit(uint32_t) {}
};
static_assert(shizuku::chips::esp32_c6::make_irq_dispatch_hooks<test_empty_policy>().on_enter == nullptr &&
              shizuku::chips::esp32_c6::make_irq_dispatch_hooks<test_empty_policy>().on_exit == nullptr,
              "empty policy must yield null hooks");
static_assert(shizuku::chips::esp32_c6::make_irq_dispatch_hooks<test_full_policy>().on_enter != nullptr &&
              shizuku::chips::esp32_c6::make_irq_dispatch_hooks<test_full_policy>().on_exit != nullptr,
              "full policy must yield valid hook function pointers");

// static_assert による concept 検証
static_assert(shizuku::concepts::arch_requires<arch>,
              "rv32_c6 must strictly satisfy concepts::arch_requires");
static_assert(shizuku::protection_backend<arch>,
              "rv32_c6 must satisfy protection_backend");
#if defined(SHIZUKU_C6_UMODE)
static_assert(shizuku::protection_config_ok<arch, true>);
static_assert(arch::HAS_OBJECT_PROTECTION == true);
static_assert(arch::PROTECTION_GRANULE_BYTES == 4u);
static_assert(arch::HAS_OBJECT_CODE_RANGE == true);
static_assert(arch::HAS_OBJECT_USER_ENTRY == true);
static_assert(arch::GRANT_ACCESS == shizuku::grant_access::READ_WRITE);
static_assert(arch::GRANT_ROUNDS_OUTWARD == true);
static_assert(arch::HAS_STACK_WINDOW == true);
#else
static_assert(shizuku::protection_config_ok<arch, false>);
static_assert(arch::HAS_OBJECT_PROTECTION == false);
static_assert(arch::PROTECTION_GRANULE_BYTES == 0u);
static_assert(arch::HAS_OBJECT_CODE_RANGE == false);
static_assert(arch::HAS_OBJECT_USER_ENTRY == false);
static_assert(arch::GRANT_ACCESS == shizuku::grant_access::NONE);
static_assert(arch::GRANT_ROUNDS_OUTWARD == false);
static_assert(arch::HAS_STACK_WINDOW == false);
#endif
static_assert(arch::GRANT_CLEARED_BY_RESUME_FRAME == false);
static_assert(arch::OBJECT_WINDOW_AT_RESUME == false);
static_assert(arch::REBUILDS_UNPRIVILEGED_RESUME_FRAME == true);
static_assert(arch::STACK_WINDOW_ALIGN == 8u);
static_assert(arch::RESTRICT_UNPRIVILEGED_CREATE == true);
static_assert(shizuku::concepts::board_requires<board>,
              "esp32_c6 must strictly satisfy concepts::board_requires");

// Shared assembly/C++ frame size.
static_assert(sizeof(arch::exception_frame_t) == RV32_FRAME_BYTES,
              "exception_frame_t must be match shared assembly layout");

// Chip selection: ARCH is the chip-selected rv32 specialization (C6: 16 PMP entries, 4B granule,
// PLIC vector mode). The chip constants must be the ones that reach the template.
static_assert(std::is_same_v<shizuku::chips::esp32_c6::chip::arch_type,
                             shizuku::archs::rv32<16, 4, shizuku::chips::esp32_c6::plic_vector_mode>>,
              "chip::arch_type must be rv32<16,4,plic_vector_mode>");
static_assert(shizuku::chips::esp32_c6::chip::kPmpEntries == 16 &&
              shizuku::chips::esp32_c6::chip::kPmpGranuleBytes == 4,
              "C6 PMP parameters: 16 entries, 4-byte granule");
static_assert(std::is_same_v<arch::pmp_codec_t, shizuku::ports::riscv::pmp_codec<4>>,
              "C6 PMP codec must be pmp_codec<4> (current behavior)");
static_assert(shizuku::chips::esp32_c6::plic_vector_mode::HAS_CYCLE_COUNTER,
              "C6 plic_vector_mode must enable HAS_CYCLE_COUNTER for V0 baseline measurement");
static_assert(arch::HAS_CYCLE_COUNTER,
              "rv32_c6 arch specialization must forward HAS_CYCLE_COUNTER = true");

static void test_rv32_c6_frame_abi() {
  arch::exception_frame_t frame{};
  const uintptr_t test_args[4] = {0x11111111, 0x22222222, 0x33333333, 0x44444444};

  // 1. set_args / arg ABI 検証 (dispatch.cpp:188, 332-335 と照合)
  arch::set_args(frame, test_args);
  assert(arch::arg(frame, 0) == 0x11111111u);
  assert(arch::arg(frame, 1) == 0x22222222u);
  assert(arch::arg(frame, 2) == 0x33333333u);
  assert(arch::arg(frame, 3) == 0x44444444u);

  // 2. arg(4) スロット検証 (dispatch.cpp:239 claim 読出しスロット: frame.a4)
  frame.a4 = 0x55555555;
  assert(arch::arg(frame, 4) == 0x55555555u);

  // 3. set_result ABI 検証 (a0 = error, a1 = value)
  arch::set_result(frame, 0x1234, 0x5678);
  assert(frame.a0 == 0x1234u);
  assert(frame.a1 == 0x5678u);

  // 4. set_entry ABI 検証 (mepc = pc, ra = lr)
  arch::set_entry(frame, 0x40801000, 0x40802000);
  assert(frame.mepc == 0x40801000u);
  assert(frame.ra == 0x40802000u);
  assert(arch::frame_pc(frame) == 0x40801000u);

  // 5. 文脈幾何検証 (psp_after_return が sp + sizeof(exception_frame_t) と一致)
  arch::context_t ctx{};
  ctx.sp = &frame;
  assert(arch::exc_frame_bytes(ctx) == RV32_FRAME_BYTES);
  assert(arch::psp_after_return(ctx) == reinterpret_cast<uintptr_t>(&frame) + RV32_FRAME_BYTES);

  // 6. 単核 board 整合性
  assert(board::CORE_COUNT == 1u);
  assert(board::core_num() == 0u);
  static_assert(offsetof(arch::exception_frame_t, mcause) == 72);
  static_assert(offsetof(arch::exception_frame_t, mtval) == 76);
}

static void test_initial_return() {
  alignas(16) unsigned char stack[512];
  arch::context_t c{};
  auto top = reinterpret_cast<uintptr_t>(stack + sizeof(stack));
  for (bool privileged : {true, false}) {
    c.privileged = privileged;
    arch::prepare_thread_entry(c, top, 0x40801234, 0x40802340, 0x1234);
    assert((reinterpret_cast<uintptr_t>(c.sp) & 15) == 0);
    assert(arch::psp_after_return(c) == top);
    assert(c.sp->mepc == 0x40801234 && c.sp->ra == 0x40802340);
    assert(c.sp->a0 == 0x1234);
    assert(c.sp->mstatus == (privileged ? RV32_MSTATUS_MPP : 0));
    assert((c.sp->mstatus & (8 | RV32_MSTATUS_MPIE)) == 0);
    assert(c.sp->t0 == 0 && c.sp->a7 == 0 && c.sp->s11 == 0);
    assert(c.sp->mcause == 0 && c.sp->mtval == 0);
  }
}
int main() {
  printf("[TEST] Verifying C6 arch & board concepts...\n");
  printf("[TEST]   arch_requires<rv32_c6>: OK\n");
  printf("[TEST]   board_requires<esp32_c6>: OK\n");
  test_rv32_c6_frame_abi();
  test_initial_return();
  printf("[TEST]   rv32_c6 frame ABI & geometry assertions: OK\n");
  printf("[TEST] All concept & ABI validations PASSED!\n");
  return 0;
}
