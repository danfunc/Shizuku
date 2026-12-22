#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include "armv6m.hpp"

#include <cassert>
#include <initializer_list>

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

void reset_state() {
  fake_port::reset();
  for (auto &w : arch::s_object_windows) w = {};
  for (auto &s : arch::s_object_window_seq) s = 0;
  for (unsigned c = 0; c < 2; ++c) {
    arch::s_programmed_object[c] = 0xFFFFFFFFu;
    arch::s_programmed_object_seq[c] = 0;
  }
}

void test_reregister_on_core(uint32_t core) {
  reset_state();
  fake_port::current_core = core;
  constexpr uint32_t id = 5;
  const auto win_a = arch::encode_data_window(0x20012100u, 0x20012200u);
  const auto win_b = arch::encode_data_window(0x20012400u, 0x20012500u);
  assert(win_a.rlar != 0 && win_b.rlar != 0);

  // 窓 A で登録して張る。
  assert(arch::set_object_bounds(id, 0x20012100u, 0x20012200u, 0, 0));
  arch::ensure_object_window(id);
  assert(fake_port::hw_rbar[core][arch::REGION_DATA] == win_a.rbar);
  assert(fake_port::hw_rasr[core][arch::REGION_DATA] == win_a.rlar);
  assert(fake_port::hw_rasr[core][arch::REGION_MMIO] == 0);

  // 張ってある id 5 を窓 B で登録し直して張り直す: 古い窓 A が残ってはならない。
  assert(arch::set_object_bounds(id, 0x20012400u, 0x20012500u, 0, 0));
  arch::ensure_object_window(id);
  assert(fake_port::hw_rbar[core][arch::REGION_DATA] == win_b.rbar);
  assert(fake_port::hw_rasr[core][arch::REGION_DATA] == win_b.rlar);
  assert(fake_port::hw_rasr[core][arch::REGION_MMIO] == 0);

  // 空で登録し直して張り直す: data / mmio の RASR は 0。
  assert(arch::set_object_bounds(id, 0, 0, 0, 0));
  arch::ensure_object_window(id);
  assert(fake_port::hw_rasr[core][arch::REGION_DATA] == 0);
  assert(fake_port::hw_rasr[core][arch::REGION_MMIO] == 0);
}

void test_reregister_both_cores_shared() {
  reset_state();
  constexpr uint32_t id = 5;
  const auto win_a = arch::encode_data_window(0x20012100u, 0x20012200u);
  const auto win_b = arch::encode_data_window(0x20012400u, 0x20012500u);

  assert(arch::set_object_bounds(id, 0x20012100u, 0x20012200u, 0, 0));
  for (uint32_t c : {0u, 1u}) {
    fake_port::current_core = c;
    arch::ensure_object_window(id);
    assert(fake_port::hw_rbar[c][arch::REGION_DATA] == win_a.rbar);
    assert(fake_port::hw_rasr[c][arch::REGION_DATA] == win_a.rlar);
  }

  assert(arch::set_object_bounds(id, 0x20012400u, 0x20012500u, 0, 0));
  for (uint32_t c : {0u, 1u}) {
    fake_port::current_core = c;
    arch::ensure_object_window(id);
    assert(fake_port::hw_rbar[c][arch::REGION_DATA] == win_b.rbar);
    assert(fake_port::hw_rasr[c][arch::REGION_DATA] == win_b.rlar);
  }

  assert(arch::set_object_bounds(id, 0, 0, 0, 0));
  for (uint32_t c : {0u, 1u}) {
    fake_port::current_core = c;
    arch::ensure_object_window(id);
    assert(fake_port::hw_rasr[c][arch::REGION_DATA] == 0);
    assert(fake_port::hw_rasr[c][arch::REGION_MMIO] == 0);
  }
}

void test_odd_version_programs_empty_window() {
  reset_state();
  constexpr uint32_t id = 5;
  const auto win_a = arch::encode_data_window(0x20012100u, 0x20012200u);
  const auto mmio_a = arch::encode_mmio_window(0x40034000u, 0x40035000u);
  assert(win_a.rlar != 0 && mmio_a.rlar != 0);

  assert(arch::set_object_bounds(id, 0x20012100u, 0x20012200u, 0x40034000u, 0x40035000u));
  fake_port::current_core = 0;
  arch::ensure_object_window(id);
  assert(fake_port::hw_rasr[0][arch::REGION_DATA] == win_a.rlar);
  assert(fake_port::hw_rasr[0][arch::REGION_MMIO] == mmio_a.rlar);
  assert(arch::s_programmed_object[0] == id);

  // 版を奇数 (書込み中) にすると、一致していた core 0 でも未登録の core 1 でも空の窓を張る。
  arch::s_object_window_seq[id] |= 1u;
  for (uint32_t c : {0u, 1u}) {
    fake_port::current_core = c;
    arch::ensure_object_window(id);
    assert(fake_port::hw_rasr[c][arch::REGION_DATA] == 0);
    assert(fake_port::hw_rasr[c][arch::REGION_MMIO] == 0);
    assert(arch::s_programmed_object[c] == 0xFFFFFFFFu);
  }
}

void test_odd_and_saturated_version_rejects_reregister() {
  reset_state();
  constexpr uint32_t id = 5;
  const auto win_a = arch::encode_data_window(0x20012100u, 0x20012200u);
  assert(arch::set_object_bounds(id, 0x20012100u, 0x20012200u, 0, 0));

  // 奇数のときは false で、版と中身を変えない。
  const uint32_t odd_seq = arch::s_object_window_seq[id] | 1u;
  arch::s_object_window_seq[id] = odd_seq;
  assert(!arch::set_object_bounds(id, 0x20012400u, 0x20012500u, 0, 0));
  assert(arch::s_object_window_seq[id] == odd_seq);
  assert(arch::s_object_windows[id].owner_id == id);
  assert(arch::s_object_windows[id].data.rbar == win_a.rbar);
  assert(arch::s_object_windows[id].data.rlar == win_a.rlar);

  // 飽和版 (UINT32_MAX - 1u) でも登録を断り、版と中身を変えない。
  arch::s_object_window_seq[id] = UINT32_MAX - 1u;
  assert(!arch::set_object_bounds(id, 0x20012400u, 0x20012500u, 0, 0));
  assert(arch::s_object_window_seq[id] == UINT32_MAX - 1u);
  assert(arch::s_object_windows[id].data.rbar == win_a.rbar);
  assert(arch::s_object_windows[id].data.rlar == win_a.rlar);
}

void test_same_version_skips_writes() {
  reset_state();
  constexpr uint32_t id = 5;
  const auto win_a = arch::encode_data_window(0x20012100u, 0x20012200u);
  assert(arch::set_object_bounds(id, 0x20012100u, 0x20012200u, 0, 0));

  for (uint32_t c : {0u, 1u}) {
    fake_port::current_core = c;
    fake_port::reset_counts();
    arch::ensure_object_window(id);
    assert(fake_port::hw_rbar[c][arch::REGION_DATA] == win_a.rbar);
    assert(fake_port::hw_rasr[c][arch::REGION_DATA] == win_a.rlar);
    assert(fake_port::mpu_write_count[c] == 1);
    assert(fake_port::dsb_count[c] == 1);

    fake_port::reset_counts();
    arch::ensure_object_window(id);
    assert(fake_port::mpu_write_count[c] == 0);
    assert(fake_port::mpu_disable_count[c] == 0);
    assert(fake_port::dsb_count[c] == 0);
  }
}

} // namespace

int main() {
  test_reregister_on_core(0);
  test_reregister_on_core(1);
  test_reregister_both_cores_shared();
  test_odd_version_programs_empty_window();
  test_odd_and_saturated_version_rejects_reregister();
  test_same_version_skips_writes();
  return 0;
}
