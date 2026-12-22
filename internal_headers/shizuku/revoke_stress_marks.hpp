#ifndef SHIZUKU_REVOKE_STRESS_MARKS_HPP
#define SHIZUKU_REVOKE_STRESS_MARKS_HPP
// --config=revoke_stress だけの観測用の印 (SHIZUKU_REVOKE_STRESS_MARKS=1)。製品の像には入らない。
// 例外 (SVC / PendSV) の中で数えるだけで、MPU にも表にも書かない。
#include <cstdint>
#include "shizuku/kernel.hpp"

namespace shizuku::revoke_stress_marks {

struct counters {
  uint32_t restore_hit;     // EXIT: 像の世代が一致して書き戻した
  uint32_t restore_miss;    // EXIT: 世代が違い、再計算へ落ちた
  uint32_t strict_checks;   // 世代が動いていない状態で実レジスタ・影・公開値を比べた回数
  uint32_t skipped;         // 比べる間に世代が動いた (比較しない)
  uint32_t shadow_mismatch; // 実レジスタ != 影 (違反)
  uint32_t restore_stale;   // 書き戻した窓 != 公開値 (違反: 取り消した窓が戻った)
  uint32_t recompute_stale; // 再計算で古い貸与窓を今の世代で張った (危険状態)
  uint32_t expired;         // PendSV: 期限切れで巻き取った
  uint32_t deferred;        // PendSV: kernel object / handler の中なので延期した
  uint32_t bad_rbar, bad_rlar, want_rbar, want_rlar, bad_region;
};
inline counters g[2];

// region 4..7 を読む。RNR は常に 4 (region_set も 4 へ戻す) なので別名で読める。
inline void check_shadow(uint32_t core, counters &c) {
  for (uint32_t i = 0; i < 4; ++i) {
    const auto &want = ARCH::s_programmed_region[core][4 + i];
    const uint32_t rbar = shizuku::archs::ppb::mpu->region_alias[i].rbar;
    const uint32_t rlar = shizuku::archs::ppb::mpu->region_alias[i].rlar;
    const bool ok = want.rlar == 0 ? (rlar & 1u) == 0 : (rbar == want.rbar && rlar == want.rlar);
    if (!ok) {
      ++c.shadow_mismatch;
      c.bad_region = 4 + i;
      c.bad_rbar = rbar, c.bad_rlar = rlar, c.want_rbar = want.rbar, c.want_rlar = want.rlar;
    }
  }
}

template <class Objects>
inline bool published_matches(uint32_t core, uint32_t object, const Objects &objects) {
  using table = ARCH::bounds_table;
  const auto &image = table::image_of(object);
  const auto window = objects.return_region(object);
  const auto grant = ARCH::grant_window_entry(window.base, window.limit);
  const uint32_t want_rbar[3] = {image.data.rbar, image.mmio.rbar, grant.rbar};
  const uint32_t want_rlar[3] = {image.data.rlar, image.mmio.rlar, grant.rlar};
  for (uint32_t i = 0; i < 3; ++i) {
    const auto &held = ARCH::s_programmed_region[core][5 + i];
    if (!ARCH::region_matches(held, want_rbar[i], want_rlar[i]))
      return false;
  }
  return true;
}

// 非特権の再開で MPU を書いた直後。restored = 像の書き戻し。
template <class Objects>
[[gnu::noinline]] inline void resume(uint32_t core, uint32_t object, const Objects &objects,
                                     bool restored, uint32_t image_epoch) {
  counters &c = g[core];
  using table = ARCH::bounds_table;
  check_shadow(core, c);
  if (table::window_epoch() != image_epoch) {
    ++c.skipped;
    return;
  }
  bool same = published_matches(core, object, objects);
  if (!same) {
    // 書き手が面を切り替えてから世代を進めるまでの数 cycle を除く。
    for (volatile uint32_t i = 0; i < 64; i = i + 1) {
    }
    if (table::window_epoch() != image_epoch) {
      ++c.skipped;
      return;
    }
    same = published_matches(core, object, objects);
  }
  ++c.strict_checks;
  if (!same) {
    if (restored)
      ++c.restore_stale;
    else
      ++c.recompute_stale;
  }
}

} // namespace shizuku::revoke_stress_marks
#endif
