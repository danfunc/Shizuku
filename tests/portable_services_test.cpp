// 直書きを arch へ移した口の宣言 (concepts/arch.hpp) と、armv8m の遅延消去を縛る。
#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include <cassert>
#include <cstdint>

#include "shizuku/archs/dummy.hpp"
#include "shizuku/concepts/arch.hpp"
// Apple の host は armv8m.hpp の ARM asm を受け付けない (protection_backend_test と同じ扱い)。
#if defined(__ARM_ARCH_8M_MAIN__) || !defined(__APPLE__)
#include "arch/armv8m/armv8m.hpp"
#endif

namespace {

using dummy = shizuku::archs::dummy;
using shizuku::concepts::arch_requires;
static_assert(arch_requires<dummy>);

// 宣言を欠いた arch (private にして見えなくする) と型の違う宣言は concept を満たさない。
struct no_service_port : dummy {
private:
  using dummy::HAS_KERNEL_SERVICE_PORT;
};
struct no_resume_scrub : dummy {
private:
  using dummy::HAS_RESUME_SCRUB;
};
struct wrong_cfsr : dummy {
  static constexpr int HAS_CFSR_FAULT_STATUS = 0;
};
struct no_service_gate : dummy {
private:
  using dummy::at_service_gate;
};
static_assert(!arch_requires<no_service_port>);
static_assert(!arch_requires<no_resume_scrub>);
static_assert(!arch_requires<wrong_cfsr>);
static_assert(!arch_requires<no_service_gate>);

// 能力を true にして関数を欠く arch も満たさない。
struct scrub_without_function : dummy {
  static constexpr bool HAS_RESUME_SCRUB = true;
};
struct port_without_functions : dummy {
  static constexpr bool HAS_KERNEL_SERVICE_PORT = true;
};
static_assert(!arch_requires<scrub_without_function>);
static_assert(!arch_requires<port_without_functions>);

#if defined(__ARM_ARCH_8M_MAIN__) || !defined(__APPLE__)
using A = shizuku::archs::armv8m<8, 4>;

void fill(A::context_t &context) {
  context.r4 = context.r5 = context.r6 = context.r7 = 4u;
  context.r8 = context.r9 = context.r10 = context.r11 = 8u;
  for (auto &word : context.fp) word = 16u;
}
bool all_saved(const A::context_t &context, uint32_t low, uint32_t high, uint32_t fp) {
  bool same = context.r4 == low && context.r5 == low && context.r6 == low && context.r7 == low &&
              context.r8 == high && context.r9 == high && context.r10 == high && context.r11 == high;
  for (const auto word : context.fp) same = same && word == fp;
  return same;
}

void scrub_on_resume() {
  // 例外フレームの直後の 18 語が FP の退避。その次の 1 語は番人。
  alignas(8) static uint32_t stack[sizeof(A::exception_frame_t) / 4 + 19];
  A::context_t context{};
  context.sp = reinterpret_cast<A::exception_frame_t *>(stack);
  uint32_t *const fp = stack + sizeof(A::exception_frame_t) / 4;
  const auto reset = [&](uint32_t exc_return) {
    fill(context);
    for (auto &word : stack) word = 32u;
    context.exc_return = exc_return;
  };

  // 積まれていないコアは何も変えない。
  reset(0xFFFFFFEDu);
  A::s_resume_scrub[0] = false;
  A::s_resume_scrub[1] = true;
  A::scrub_on_resume(context, 0);
  assert(all_saved(context, 4u, 8u, 16u) && fp[0] == 32u && A::s_resume_scrub[1]);

  // FP フレームあり (bit4 = 0): レジスタ・fp と、フレーム直後の 18 語だけを 0 にする。
  A::scrub_on_resume(context, 1);
  assert(!A::s_resume_scrub[1] && all_saved(context, 0u, 0u, 0u));
  for (unsigned i = 0; i < 18; ++i) assert(fp[i] == 0u);
  assert(fp[18] == 32u && stack[0] == 32u);

  // FP フレームなし (bit4 = 1): stack には触らない。
  reset(0xFFFFFFFDu);
  A::s_resume_scrub[0] = true;
  A::scrub_on_resume(context, 0);
  assert(!A::s_resume_scrub[0] && all_saved(context, 0u, 0u, 0u) && fp[0] == 32u && fp[17] == 32u);
}

#endif

} // namespace

int main() {
#if defined(__ARM_ARCH_8M_MAIN__) || !defined(__APPLE__)
  scrub_on_resume();
#endif
  return 0;
}
