// 閉じた窓の RBAR は、どの旧 RLAR と組んでも空になること。
// STM は region を RBAR → RLAR の順に書くので、閉じる途中の実機は「新しい RBAR + 古い RLAR (有効)」になる。
// その区間 [RBAR.BASE, RLAR.LIMIT] が番地を含むと、flash の region 0 と重なって fault し得る。
#include "arch/armv8m/armv8m.hpp"

#ifdef NDEBUG
#error "closed_window_test requires assertions"
#endif
#include <cassert>
#include <cstdint>
#include <cstdio>

// bounds_table の登録・取消しが待つ猶予期間。host に他コアは無い。
void shizuku_armv8m_object_image_quiesce() {}

namespace {
using arch = shizuku::archs::armv8m<8, 4>;
using table = arch::bounds_table;

// 有効な旧 RLAR の LIMIT (32B ブロックの先頭)。最後は data / MMIO の窓が取り得る最大
// (終端は 32B 揃いなので、LIMIT は最後のブロックに届かない)。
constexpr uint32_t kOldLimits[] = {
    0x00000000u,                            // ROM の先頭
    0x10000000u, 0x101FFFE0u, 0x10FFFFE0u,  // flash
    0x20000000u, 0x2003FFE0u, 0x20081FE0u,  // SRAM
    0x40070000u, 0x50000000u, 0x5FFFFFE0u,  // 周辺
    0xE00FFFE0u, 0xFFFFFFC0u,               // PPB、上限
};

// 閉じ値の RBAR と閉じ値の RLAR (= 0) を確かめ、書換えの途中の区間が空であることを見る。
void assert_closed(uint32_t rbar, uint32_t rlar) {
  assert(rlar == 0);
  for (const uint32_t old_limit : kOldLimits) {
    for (uint32_t attribute = 0; attribute < 8; ++attribute) {
      const uint32_t old_rlar = old_limit | (attribute << 1) | 1u;
      const uint32_t base = rbar & ~31u;
      const uint32_t limit = old_rlar | 31u;
      assert(base > limit);
    }
  }
}
void assert_closed(const arch::mpu_window_entry &w) { assert_closed(w.rbar, w.rlar); }
void assert_closed(const arch::protection_image &image) {
  assert_closed(image.data);
  assert_closed(image.mmio);
}
}  // namespace

int main() {
  // 定数と、0 引数で作る値。
  assert_closed(arch::CLOSED_RBAR, 0);
  assert_closed(arch::PRIVILEGED_STACK_RBAR, arch::PRIVILEGED_STACK_RLAR);
  assert_closed(arch::mpu_window_entry{});
  assert_closed(arch::protection_image{});
  assert_closed(arch::EMPTY_IMAGE);

  // 閉じた窓を返す引数の全部。
  assert_closed(arch::grant_window_entry(0, 0));
  assert_closed(arch::grant_window_entry(0x10100000u, 0));
  for (const auto encode : {&arch::encode_data_window, &arch::encode_mmio_window,
                            &arch::encode_stack_window}) {
    assert_closed(encode(0, 0));
    assert_closed(encode(0, 0x100u));                  // base == 0
    assert_closed(encode(0x20010000u, 0x20010000u));   // 空
    assert_closed(encode(0x20010100u, 0x20010000u));   // 逆順
  }
  assert_closed(arch::encode_mmio_window(0x50000000u, 0x50001000u));  // 登録できない周辺

  // 一度も登録していない表 (起動直後) の image。
  for (uint32_t id = 0; id < arch::kMaxObjectWindows; ++id) {
    assert_closed(table::image_of(id));
    assert_closed(table::take_image(id, 0));
  }
  assert_closed(table::take_image(arch::kMaxObjectWindows, 0));  // 範囲外の id

  // 取消し後の表の image (2 面の両方を順に公開面にする)。
  for (int round = 0; round < 2; ++round) {
    shizuku::object_bounds value{};
    value.data = {0x20010000u, 0x20010100u};
    assert(table::set(3, value) == shizuku::bounds_error::OK);
    assert(table::image_of(3).data.rlar != 0);
    assert_closed(table::image_of(3).mmio);  // 登録した行の、窓の無い側
    assert(table::revoke(3) == shizuku::bounds_error::OK);
    assert_closed(table::image_of(3));
  }

  std::puts("closed_window_test: PASS");
}
