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
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static bool mmio_permitted(const shizuku::address_range &) { return true; }
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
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

// 1 コアで code の範囲と入口を持つ構成 (C6 の形)。
struct code_image {
  uintptr_t code_base = 0, code_limit = 0;
};
struct code_arch : fake_arch {
  static constexpr bool HAS_OBJECT_CODE_RANGE = true;
  static constexpr bool HAS_OBJECT_USER_ENTRY = true;
  static constexpr void (*DEFAULT_USER_ENTRY)() = nullptr;
  using protection_image = code_image;
  static constexpr protection_image EMPTY_IMAGE{};
  static inline unsigned code_writes = 0;
  static inline protection_image hw{};
  static bool encode_object_image(const shizuku::object_bounds &b, protection_image &image) {
    if (b.code.limit <= b.code.base) return false;
    image = {b.code.base, b.code.limit};
    return true;
  }
  static void write_object_image(const protection_image &image, uint32_t) {
    ++code_writes;
    hw = image;
  }
};
using code_table = shizuku::object_bounds_table<code_arch, 8, 1>;
using shizuku::bounds_error;

shizuku::object_bounds data_only(uintptr_t base, uintptr_t limit) {
  shizuku::object_bounds value{};
  value.data = {base, limit};
  return value;
}

void single_core_with_code_range() {
  shizuku::object_bounds value{};
  value.code = {0x1000, 0x2000};
  unsigned checks = 0;
  uint32_t checked_id = 0, checked_version = 0;
  const auto on_write = [&](uint32_t id, uint32_t version) {
    ++checks;
    checked_id = id;
    checked_version = version;
  };

  // 未登録と範囲外は false で、空の image を張る。入口も持たない。
  assert(!code_table::activate(3, 0, on_write));
  assert(code_arch::code_writes == 1 && code_arch::hw.code_limit == 0 && checks == 0);
  assert(!code_table::activate(code_table::kRows, 0));
  assert(!code_table::enterable(3) && !code_table::enterable(code_table::kRows));

  // id 0 は登録できない。属性の無い MMIO は拒否。登録前は入口を受け付けない。
  assert(code_table::set(0, value) == bounds_error::BAD_ID);
  auto mmio = value;
  mmio.mmio = {0x60000000u, 0x60001000u};
  assert(code_table::set(3, mmio) == bounds_error::NOT_PERMITTED);
  assert(!code_table::set_user_entry(3, 0x1800));

  // 入口は登録済みの code の内側だけ。
  assert(code_table::set(3, value) == bounds_error::OK);
  assert(!code_table::enterable(3));
  assert(!code_table::set_user_entry(3, 0x0ffc) && !code_table::set_user_entry(3, 0x2000));
  assert(code_table::set_user_entry(3, 0x1800));
  assert(code_table::enterable(3) && code_table::user_entry_of(3) == 0x1800);

  // 書き直したときだけ on_write。同じ版なら書かない。invalidate の後は書く。
  assert(code_table::activate(3, 0, on_write));
  assert(code_arch::code_writes == 3 && code_arch::hw.code_base == 0x1000);
  assert(checks == 1 && checked_id == 3 && checked_version == 2);
  assert(code_table::activate(3, 0, on_write));
  assert(code_arch::code_writes == 3 && checks == 1);
  code_table::invalidate(0);
  assert(code_table::activate(3, 0, on_write));
  assert(code_arch::code_writes == 4 && checks == 2);

  // 登録し直すと入口が消え、次の activate で書く。
  value.code = {0x3000, 0x4000};
  assert(code_table::set(3, value) == bounds_error::OK);
  assert(!code_table::enterable(3) && code_table::user_entry_of(3) == 0);
  assert(code_table::activate(3, 0, on_write));
  assert(code_arch::code_writes == 5 && code_arch::hw.code_base == 0x3000 && checked_version == 4);

  // 書込み中は false。取消し後は空の image と入口なし。
  code_table::version_of(3) = 5;
  assert(!code_table::activate(3, 0));
  assert(code_arch::hw.code_limit == 0);
  code_table::version_of(3) = 4;
  assert(code_table::set_user_entry(3, 0x3000));
  assert(code_table::revoke(3) == bounds_error::OK);
  assert(!code_table::enterable(3) && !code_table::set_user_entry(3, 0x3000));
  assert(code_table::activate(3, 0));
  assert(code_arch::hw.code_limit == 0);
}

// ---- 2 面公開 (2 コア + doorbell の形) -------------------------------------
struct two_face_arch : fake_arch {
  static constexpr bool OBJECT_IMAGE_TWO_FACES = true;
  static inline void (*in_grace)() = nullptr;
  static inline unsigned quiesced = 0;
  static void object_image_quiesce() {
    ++quiesced;
    if (in_grace) in_grace();
  }
};
using two = shizuku::object_bounds_table<two_face_arch, 8, 2>;
static_assert(two::two_faces() && !table::two_faces() && !code_table::two_faces());

const fake_image &back_face(uint32_t id) {
  return two::faces<two_face_arch>[id][two::current<two_face_arch>[id] ^ 1u];
}

void two_face_publication() {
  fake_arch::writes = 0;
  fake_arch::hw[0] = fake_arch::hw[1] = {};

  // 登録は猶予期間を 1 回通る。同じ object の 2 回目の activate は書込み 0。
  assert(two::set(3, data_only(0x1000, 0x2000)) == bounds_error::OK);
  assert(two_face_arch::quiesced == 1 && two::image_of(3).data.rbar == 0x1000);
  two::activate(3, 0);
  two::activate(3, 1);
  assert(fake_arch::writes == 2 && fake_arch::hw[1].data.rbar == 0x1000);
  two::activate(3, 0);
  two::activate(3, 1);
  assert(fake_arch::writes == 2);

  // 登録し直し: 猶予期間の中では新しい面が公開済みで旧面はそのまま。ハンドラが走るまでコアは
  // 旧い窓のまま。旧面を書く次の登録は通らない。
  two_face_arch::in_grace = [] {
    assert(two::image_of(3).data.rbar == 0x3000);
    assert(back_face(3).data.rbar == 0x1000 && back_face(3).data.rlar == 0x2000);
    two::activate(3, 0);
    assert(fake_arch::writes == 2 && fake_arch::hw[0].data.rbar == 0x1000);
    assert(two::set(3, data_only(0x5000, 0x6000)) == bounds_error::BUSY);
    assert(two::revoke(3) == bounds_error::BUSY);
    assert(back_face(3).data.rbar == 0x1000);
    two::refresh(0);
    two::refresh(1);
  };
  assert(two::set(3, data_only(0x3000, 0x4000)) == bounds_error::OK);
  two_face_arch::in_grace = nullptr;
  assert(two_face_arch::quiesced == 2);
  assert(fake_arch::writes == 4 && fake_arch::hw[0].data.rbar == 0x3000 &&
         fake_arch::hw[1].data.rbar == 0x3000);
  two::activate(3, 0);
  assert(fake_arch::writes == 4);

  // 別の object へ切り替えて戻ると公開中の面を書く。
  two::activate(4, 0);
  assert(fake_arch::writes == 5 && fake_arch::hw[0].data.rlar == 0);
  two::activate(3, 0);
  assert(fake_arch::writes == 6 && fake_arch::hw[0].data.rbar == 0x3000);

  // 取消し: activate を通らないコア (走り続けている object) からも、返る前に窓が消える。
  two_face_arch::in_grace = [] { two::refresh(0); two::refresh(1); };
  assert(two::revoke(3) == bounds_error::OK);
  two_face_arch::in_grace = nullptr;
  assert(fake_arch::hw[0].data.rlar == 0 && fake_arch::hw[1].data.rlar == 0);

  // 読めない番号と範囲外は空の image。持ち主を覚えないので refresh は何も書かない。
  two::activate(two::kRows, 0);
  assert(two::programmed_id[0] == UINT32_MAX && fake_arch::hw[0].data.rlar == 0);
  const unsigned writes = fake_arch::writes;
  two::refresh(0);
  assert(fake_arch::writes == writes);
  two::activate(two::kRows, 0);
  assert(fake_arch::writes == writes + 1);

  // 失敗した set は面も番号も変えず、猶予期間にも入らない。
  const uint8_t face = two::current<two_face_arch>[3];
  const unsigned quiesced = two_face_arch::quiesced;
  assert(two::set(3, data_only(0x3001, 0x4000)) == bounds_error::NOT_REPRESENTABLE);
  assert(two::current<two_face_arch>[3] == face && two_face_arch::quiesced == quiesced);
  // 後続の試験は書込みの回数を 0 から数える。
  fake_arch::writes = 0;
  fake_arch::hw[0] = fake_arch::hw[1] = {};
}

} // namespace

int main() {
  single_core_with_code_range();
  two_face_publication();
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
