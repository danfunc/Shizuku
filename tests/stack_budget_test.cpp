// stack の余白の判定 (shizuku/stack_budget.hpp) を偽の arch で縛る。
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>

#include "shizuku/stack_budget.hpp"

namespace {

using shizuku::call_record_fits;
using shizuku::handler_return_room;
using shizuku::kernel_reserve_bytes;
using shizuku::stack_has_above;
using shizuku::stack_has_below;

struct fake_arch {
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 100;
  static constexpr uint32_t FAULT_CONTEXT_BYTES = 40;
  static constexpr uint32_t CALL_HEADROOM = 256;
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 8;
};

// 宣言を 1 つ欠いた arch は式を使えない。
struct no_frame {
  static constexpr uint32_t FAULT_CONTEXT_BYTES = 40, CALL_HEADROOM = 256, HANDLER_STACK_ARG_BYTES = 8;
};
struct no_fault {
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 100, CALL_HEADROOM = 256, HANDLER_STACK_ARG_BYTES = 8;
};
struct no_headroom {
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 100, FAULT_CONTEXT_BYTES = 40, HANDLER_STACK_ARG_BYTES = 8;
};
struct no_stack_arg {
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 100, FAULT_CONTEXT_BYTES = 40, CALL_HEADROOM = 256;
};
template <class A> concept has_reserve = requires { kernel_reserve_bytes<A>(0u); };
template <class A> concept has_return_room = requires { handler_return_room<A>(0u, 0u, 0u, 0u); };
static_assert(has_reserve<fake_arch> && has_return_room<fake_arch>);
static_assert(!has_reserve<no_frame> && !has_reserve<no_fault> && !has_reserve<no_headroom>);
static_assert(has_reserve<no_stack_arg> && !has_return_room<no_stack_arg>);

constexpr uintptr_t TOP = ~uintptr_t(0);

static_assert(kernel_reserve_bytes<fake_arch>(0) == 396);
static_assert(kernel_reserve_bytes<fake_arch>(64) == 460);

} // namespace

int main() {
  // 下限: 境界の 1 つ手前・ちょうど・1 つ先。
  assert(!stack_has_below(0x10000 + 511, 0x10000, 512));
  assert(stack_has_below(0x10000 + 512, 0x10000, 512));
  assert(stack_has_below(0x10000 + 513, 0x10000, 512));
  // sp が下限より下、bytes より小さい sp。
  assert(!stack_has_below(0x0ffff, 0x10000, 0));
  assert(!stack_has_below(511, 0, 512));
  assert(stack_has_below(512, 0, 512));
  // limit + bytes が桁あふれする値でも通さない。
  assert(!stack_has_below(TOP, TOP - 16, 32));
  assert(!stack_has_below(100, TOP - 16, 32));
  assert(!stack_has_below(TOP, 16, TOP));

  // 天井。
  assert(!stack_has_above(0x2000 - 31, 0x2000, 32));
  assert(stack_has_above(0x2000 - 32, 0x2000, 32));
  assert(stack_has_above(0x2000 - 33, 0x2000, 32));
  assert(!stack_has_above(0x2001, 0x2000, 0));
  assert(!stack_has_above(TOP - 8, TOP, 32));
  assert(!stack_has_above(0, 0, 0));

  // 記録: 下限と天井の両方。どちらかを知らなければ断る。
  assert(call_record_fits(0x1200, 0x1000, 0x1220, 32, 512));
  assert(!call_record_fits(0x1200 - 1, 0x1000, 0x1220, 32, 512));
  assert(!call_record_fits(0x1200 + 1, 0x1000, 0x1220, 32, 512));
  assert(!call_record_fits(0x1200, 0, 0x1220, 32, 512));
  assert(!call_record_fits(0x1200, 0x1000, 0, 32, 512));
  assert(!call_record_fits(TOP - 8, 0x1000, TOP, 32, 512));

  // 戻りの dispatch の余白: header 16 + frame 32 + 引数 8 = 56 (揃え済み)。
  // 2 * 56 + (56 + 396) = 564。
  assert(!handler_return_room<fake_arch>(0x1000 + 563, 0x1000, 16, 32));
  assert(handler_return_room<fake_arch>(0x1000 + 564, 0x1000, 16, 32));
  assert(handler_return_room<fake_arch>(0x1000 + 565, 0x1000, 16, 32));
  // 揃え: header 17 -> 1 枚は 57 を 64 に切り上げる。2 * 64 + (57 + 396) = 581。
  assert(!handler_return_room<fake_arch>(0x1000 + 580, 0x1000, 17, 32));
  assert(handler_return_room<fake_arch>(0x1000 + 581, 0x1000, 17, 32));
  assert(!handler_return_room<fake_arch>(0x0fff, 0x1000, 16, 32));
  return 0;
}
