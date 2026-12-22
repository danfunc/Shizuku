// 静的な照合の「疑い 1」の host 再現。現行の armv8m_prepare_resume では失敗する (manual)。
// 再開は貸与窓を読んだ後で program_unprivileged_resume が窓の世代を読む。その間に他コアの
// publish_grant (面の切替え + 世代を進める) が入ると、古い窓が新しい世代を名乗り、
// CALL がその影を像へ写せば EXIT は取り消し後の古い窓を書き戻す。
// 世代を読む側は鏡 (本物は arch/armv8m/armv8m.hpp program_unprivileged_resume)、呼ぶ順は本物。
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>
#include <cstdio>

#include "shizuku/armv8m_resume.hpp"
#include "shizuku/native_call.hpp"
#include "tests/arm_inplace/arm_inplace_fixture.hpp"

namespace shizuku {
KERNEL kernel_instance;
} // namespace shizuku

namespace {

uint32_t g_epoch = 1;
uint32_t g_saved_epoch = 0;
uintptr_t g_saved_grant_limit = 0;
shizuku::native::return_region_window g_published{0x20020000u, 0x20021000u};

struct racing_kobj {
  bool privileged_of(uint32_t) const { return false; }
  // 読んだ直後に他コアが取り消す。
  shizuku::native::return_region_window return_region(uint32_t) const {
    const auto seen = g_published;
    g_published = {0, 0};
    ++g_epoch;
    return seen;
  }
  bool return_region_is_closed(uint32_t) const { return g_published.limit == 0; }
};

struct race_arch : shizuku::ARCH {
  static void program_unprivileged_resume(core_num, uint32_t, uint32_t, uint32_t, uintptr_t,
                                          uintptr_t grant_end) {
    g_saved_epoch = g_epoch;
    g_saved_grant_limit = grant_end;
  }
};

} // namespace

int main() {
  using ARCH = shizuku::ARCH;
  const auto core = shizuku::core_num_test_access<ARCH::core_num>::make(0);
  ARCH::context_t ctx{};
  ctx.control = ARCH::CONTROL_UNPRIV_PSP;
  shizuku::KERNEL::THREAD thread;
  thread.context = &ctx;
  thread.base_object = 2;

  shizuku::armv8m_prepare_resume<true, false, false, racing_kobj, race_arch>(thread, core,
                                                                             racing_kobj{});

  // 「今の世代を名乗る像」が持つ貸与窓は、今公開されている窓と同じでなければならない。
  std::fprintf(stderr, "epoch saved=%u now=%u grant_limit saved=%lx published=%lx\n",
               (unsigned)g_saved_epoch, (unsigned)g_epoch, (unsigned long)g_saved_grant_limit,
               (unsigned long)g_published.limit);
  assert(g_saved_epoch != g_epoch || g_saved_grant_limit == g_published.limit);
}
