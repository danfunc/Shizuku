// 再開の像の窓の世代の照合 (arch/armv8m/armv8m.hpp restore_unprivileged_resume) の host 試験。
// 保存と復元の間で世代が進んだら、像は MPU にも影にも書かれずに false になる。
// 世代一致の側は MPU レジスタへ書くので host では実行しない (実機の revoke_stress が数える)。
// 照合を外すと MPU の番地への書込みで落ちるので、この試験は失敗する。
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>
#include <cstring>

#include "arch/armv8m/armv8m.hpp"
#include "tests/arm_inplace/core_num_test_access.hpp"

namespace {
using Arch = shizuku::archs::armv8m<8, 4>;
using Table = Arch::bounds_table;

void run_stale(bool cleared) {
  const auto core = shizuku::core_num_test_access<Arch::core_num>::make(0);
  constexpr uint32_t first = Arch::DYNAMIC_REGION_BASE;
  auto &shadow = Arch::s_programmed_region[0];
  for (uint32_t i = 0; i < 4; ++i)
    shadow.region[first + i] = {0x20000000u + 0x100u * i, 0x200000E1u + 0x100u * i};
  shadow.resume_epoch = Table::window_epoch();

  alignas(32) static uint8_t stack[512];
  const uintptr_t record = reinterpret_cast<uintptr_t>(stack) + 256;
  Arch::save_resume_image(record, 0);
  const Arch::resume_image &image = *Arch::resume_image_at_record(record);
  assert(image.window_epoch == Table::window_epoch());
  assert(image.grant_rlar == shadow.region[first + 3].rlar);

  if (cleared)
    Arch::clear_resume_image(record);
  else
    Table::advance_window_epoch(); // 保存と復元の間に、どれかの窓の面が切り替わった
  assert(image.window_epoch != Table::window_epoch());

  Arch::core_shadow before = shadow;
  assert(!Arch::restore_unprivileged_resume(core, 0x20010000u, image, 7u));
  assert(std::memcmp(&before, &shadow, sizeof(before)) == 0);
}
} // namespace

int main() {
  run_stale(false);
  run_stale(true);
}
