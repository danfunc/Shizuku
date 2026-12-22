#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include "armv6m.hpp"

#include <cassert>

namespace {

struct fake_port {
  static inline uint32_t current_core = 0;
  static inline uint32_t hw_rbar[2][8] = {};
  static inline uint32_t hw_rasr[2][8] = {};
  static inline unsigned mpu_write_count[2] = {};
  static inline unsigned mpu_disable_count[2] = {};
  static inline unsigned dsb_count[2] = {};
  static inline unsigned dmb_count[2] = {};
  static inline unsigned isb_count[2] = {};

  static void reset_counts() {
    for (unsigned c = 0; c < 2; ++c) {
      mpu_write_count[c] = 0;
      mpu_disable_count[c] = 0;
      dsb_count[c] = 0;
      dmb_count[c] = 0;
      isb_count[c] = 0;
    }
  }
  static void reset() {
    reset_counts();
    current_core = 0;
    for (unsigned c = 0; c < 2; ++c) {
      for (unsigned r = 0; r < 8; ++r) {
        hw_rbar[c][r] = 0;
        hw_rasr[c][r] = 0;
      }
    }
  }
  static void mpu_write(uint32_t index, uint32_t rbar, uint32_t rasr) {
    hw_rbar[current_core][index] = rbar;
    hw_rasr[current_core][index] = rasr;
    ++mpu_write_count[current_core];
  }
  static void mpu_disable(uint32_t index) {
    hw_rasr[current_core][index] = 0;
    ++mpu_disable_count[current_core];
  }
  static void mpu_ctrl_write(uint32_t) {}
  static uint32_t core_slot() { return current_core; }
  static void dsb() { ++dsb_count[current_core]; }
  static void dmb() { ++dmb_count[current_core]; }
  static void isb() { ++isb_count[current_core]; }
  static uint32_t atomic_lock(uintptr_t, uintptr_t) { return 0; }
  static void atomic_unlock(uint32_t, uintptr_t, uintptr_t) {}
};

using arch = shizuku::archs::armv6m<8, 2, fake_port>;

} // namespace

int main() {
  fake_port::reset();
  const auto w1 = arch::encode_stack_window(0x20011000u, 0x20012000u);
  const auto w2 = arch::encode_stack_window(0x20013000u, 0x20014000u);
  assert(w1.rlar != 0 && w2.rlar != 0);

  // core 0: 初回の書込みは 1 回、2 回目の同じ値は書込み 0 回。
  fake_port::current_core = 0;
  arch::apply_stack_window(w1.rbar, w1.rlar);
  assert(fake_port::mpu_write_count[0] == 1);
  assert(fake_port::mpu_disable_count[0] == 0);
  assert(fake_port::dsb_count[0] == 1);
  assert(fake_port::hw_rbar[0][arch::REGION_STACK] == w1.rbar);
  assert(fake_port::hw_rasr[0][arch::REGION_STACK] == w1.rlar);

  fake_port::reset_counts();
  arch::apply_stack_window(w1.rbar, w1.rlar);
  assert(fake_port::mpu_write_count[0] == 0);
  assert(fake_port::mpu_disable_count[0] == 0);
  assert(fake_port::dsb_count[0] == 0);

  // core 1 は独立したキャッシュを持つ。
  fake_port::current_core = 1;
  arch::apply_stack_window(w1.rbar, w1.rlar);
  assert(fake_port::mpu_write_count[1] == 1);
  assert(fake_port::dsb_count[1] == 1);
  assert(fake_port::mpu_write_count[0] == 0);

  fake_port::reset_counts();
  arch::apply_stack_window(w1.rbar, w1.rlar);
  assert(fake_port::mpu_write_count[1] == 0);
  assert(fake_port::dsb_count[1] == 0);

  // 別の値へ変更すると再び 1 回だけ書く。
  fake_port::current_core = 0;
  fake_port::reset_counts();
  arch::apply_stack_window(w2.rbar, w2.rlar);
  assert(fake_port::mpu_write_count[0] == 1);
  assert(fake_port::dsb_count[0] == 1);
  assert(fake_port::hw_rbar[0][arch::REGION_STACK] == w2.rbar);
  assert(fake_port::hw_rasr[0][arch::REGION_STACK] == w2.rlar);
  assert(fake_port::hw_rbar[1][arch::REGION_STACK] == w1.rbar);
  return 0;
}
