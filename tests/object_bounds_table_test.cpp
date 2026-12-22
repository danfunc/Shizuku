// object_bounds_table の判断 (登録・失敗・取消し・切替え) を偽の arch で縛る。
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>

#include "shizuku/object_bounds.hpp"

namespace {

struct fake_entry {
  uint32_t rbar = 0, rlar = 0;
};
struct fake_image {
  fake_entry data{}, mmio{};
};

struct fake_arch {
  using protection_image = fake_image;
  static constexpr protection_image EMPTY_IMAGE{};
  static inline unsigned writes = 0;
  static inline protection_image hw[2] = {};
  static bool encode_object_image(const shizuku::object_bounds &b, protection_image &image) {
    if (b.data.base & 3u) return false;
    image.data = {static_cast<uint32_t>(b.data.base), static_cast<uint32_t>(b.data.limit)};
    image.mmio = {static_cast<uint32_t>(b.mmio.base), static_cast<uint32_t>(b.mmio.limit)};
    return true;
  }
  static void write_object_image(const protection_image &image, uint32_t core) {
    ++writes;
    hw[core] = image;
  }
  static uint32_t load_acquire32(volatile uint32_t *word) { return __atomic_load_n(word, __ATOMIC_ACQUIRE); }
  static void store_release32(volatile uint32_t *word, uint32_t value) {
    __atomic_store_n(word, value, __ATOMIC_RELEASE);
  }
  static bool cas32(volatile uint32_t *word, uint32_t expected, uint32_t desired) {
    return __atomic_compare_exchange_n(word, &expected, desired, false, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
  }
};

using table = shizuku::object_bounds_table<fake_arch, 8, 2>;
using shizuku::bounds_error;

shizuku::object_bounds data_only(uintptr_t base, uintptr_t limit) {
  shizuku::object_bounds value{};
  value.data = {base, limit};
  return value;
}

} // namespace

int main() {
  shizuku::object_bounds out{};
  uint32_t version = 0;

  // 未登録と範囲外は読めない。
  assert(!table::read(3, out, version));
  assert(!table::read(table::kRows, out, version));
  assert(table::set(table::kRows, data_only(0x1000, 0x2000)) == bounds_error::BAD_ID);
  assert(table::revoke(table::kRows) == bounds_error::BAD_ID);

  // 登録すると元の範囲が読める。64bit の番地は切れない。
  const uintptr_t high = sizeof(uintptr_t) == 8 ? static_cast<uintptr_t>(0x123456789000ull)
                                                : static_cast<uintptr_t>(0x20010000u);
  assert(table::set(3, data_only(high, high + 0x100)) == bounds_error::OK);
  assert(table::read(3, out, version));
  assert(version == 2 && out.data.base == high && out.data.limit == high + 0x100);
  assert(out.mmio.limit == 0 && out.attributes == shizuku::BOUNDS_NONE);

  // 切替え: 最初は書く。同じ版なら書かない。invalidate の後は書く。コアは独立。
  table::activate(3, 0);
  assert(fake_arch::writes == 1 && table::programmed_id[0] == 3 && table::programmed_version[0] == 2);
  table::activate(3, 0);
  assert(fake_arch::writes == 1);
  table::activate(3, 1);
  assert(fake_arch::writes == 2);
  table::invalidate(0);
  table::activate(3, 0);
  assert(fake_arch::writes == 3);

  // 失敗した set は版も中身も変えない。
  assert(table::set(3, data_only(high + 1, high + 0x100)) == bounds_error::NOT_REPRESENTABLE);
  auto mmio = data_only(high, high + 0x100);
  mmio.mmio = {0x40000000u, 0x40001000u};
  assert(table::set(3, mmio) == bounds_error::NOT_PERMITTED);
  assert(table::version[3] == 2 && table::bounds[3].data.base == high && table::bounds[3].mmio.limit == 0);

  // 登録し直すと次の activate で書く。
  assert(table::set(3, data_only(0x3000, 0x4000)) == bounds_error::OK);
  table::activate(3, 0);
  assert(fake_arch::writes == 4 && fake_arch::hw[0].data.rbar == 0x3000);

  // 取消しは空の image を新しい版で公開する。
  assert(table::revoke(3) == bounds_error::OK);
  assert(table::read(3, out, version) && version == 6 && out.data.limit == 0);
  table::activate(3, 0);
  assert(fake_arch::writes == 5 && fake_arch::hw[0].data.rlar == 0);

  // 書込み中 (奇数) は登録も読みも断り、空を張って持ち主を忘れる。飽和した版も断る。
  table::version[3] = 7;
  assert(table::set(3, data_only(0x3000, 0x4000)) == bounds_error::BUSY);
  assert(!table::read(3, out, version));
  table::activate(3, 0);
  assert(fake_arch::hw[0].data.rlar == 0 && table::programmed_id[0] == UINT32_MAX);
  table::version[3] = UINT32_MAX - 1u;
  assert(table::set(3, data_only(0x3000, 0x4000)) == bounds_error::EXHAUSTED);
  assert(table::version[3] == UINT32_MAX - 1u);

  // 範囲外の id の切替えは空を張る。
  table::activate(table::kRows, 1);
  assert(fake_arch::hw[1].data.rlar == 0 && table::programmed_id[1] == UINT32_MAX);
  return 0;
}
