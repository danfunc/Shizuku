// ===========================================================================
//  窓の切替えの負荷試験 (実機、ARMv8-M) — //configs:window_switch_stress=true のときだけ
// ===========================================================================
//  旧い窓 = SRAM の上の方の 32B、新しい窓 = bootrom の中の 32B。直接上書きすると途中で
//  [bootrom, SRAM の上の方] の XN の窓ができ、flash (region 0 と重なる) と SRAM の code を全部覆う。
//  その瞬間に割り込みが入ると handler の命令フェッチが fault する。直っていれば最後まで走って 1 行出す。
//
//  通る経路は実装そのもの: program_unprivileged_resume / restore_unprivileged_resume (STM のまとめ書き) と
//  write_object_image (region_program)。窓の値だけをここで作る。U へは入らない。
//  ★region_program の危険は STR 2 つの間の 1 命令境界、STM の危険は STM の途中への割り込みで、どちらも
//    当たるのは確率。割り込みの周期と loop の長さをずらして回数で当てる。
#include "shizuku/kernel.hpp"
#include "shizuku/selftest.hpp"

#if defined(SHIZUKU_WINDOW_SWITCH_STRESS) && SHIZUKU_WINDOW_SWITCH_STRESS && \
    defined(__ARM_ARCH_8M_MAIN__)
#include "shizuku/svc_ram_instances.hpp"  // kernel が使う SRAM の実体を呼ぶ (配置を変えない)
#include "hardware/irq.h"
#include "hardware/pwm.h"
#include "pico/platform.h"

namespace shizuku {
namespace selftest {
namespace {

using ARCH = KERNEL::ARCH;

constexpr unsigned SLICE = 11;               // RP2350A ではピンに出ない slice
constexpr uint32_t IRQ_PERIOD_CYCLES = 997;  // loop と同期しないように素数
constexpr uint32_t CHUNKS = 2000;
constexpr uint32_t SWITCHES_PER_CHUNK = 128;
constexpr uintptr_t ROM_BLOCK = 0x00000100u;

alignas(32) uint8_t s_high_block[32];
volatile uint32_t s_interrupts = 0;

void __not_in_flash_func(window_switch_irq)() {
  pwm_hw->intr = 1u << SLICE;
  s_interrupts = s_interrupts + 1;
}

[[gnu::noinline]] void run_chunk(const ARCH::core_num core, uint32_t &phase) {
  const auto high = ARCH::encode_data_window(reinterpret_cast<uintptr_t>(s_high_block),
                                             reinterpret_cast<uintptr_t>(s_high_block) + 32u);
  const auto low = ARCH::encode_data_window(ROM_BLOCK, ROM_BLOCK + 32u);
  const uint32_t no_object = ARCH::kMaxObjectWindows;  // 範囲外 = 空の data / MMIO
  ARCH::protection_image high_image{}, low_image{};
  high_image.data = high;
  low_image.data = low;
  ARCH::resume_image high_resume{}, low_resume{};
  high_resume.data_rbar = high.rbar;
  high_resume.data_rlar = high.rlar;
  low_resume.data_rbar = low.rbar;
  low_resume.data_rlar = low.rlar;

  // どの経路も「開いた窓 → 別の開いた窓」になる順 (w と v は常に反対の窓)。
  high_resume.stack_rlar = high.rlar;
  low_resume.stack_rlar = low.rlar;
  for (uint32_t i = 0; i < SWITCHES_PER_CHUNK; ++i) {
    const bool to_high = (i & 1u) == 0;
    const auto &w = to_high ? high : low;
    const auto &v = to_high ? low : high;
    // 1) まとめ書き (再計算の経路): stack 窓が w -> v。
    ARCH::program_unprivileged_resume(core, w.rbar, w.rlar, no_object, 0, 0);
    ARCH::program_unprivileged_resume(core, v.rbar, v.rlar, no_object, 0, 0);
    // 2) まとめ書き (像の書戻しの経路): stack 窓が v -> w -> v、data 窓が w -> v。
    auto &rw = to_high ? high_resume : low_resume;
    auto &rv = to_high ? low_resume : high_resume;
    rw.window_epoch = rv.window_epoch = ARCH::bounds_table::window_epoch();
    ARCH::restore_unprivileged_resume(core, w.rbar, rw, no_object);
    ARCH::restore_unprivileged_resume(core, v.rbar, rv, no_object);
    // 3) 1 region ずつ: data 窓が v -> w -> v。
    ARCH::write_object_image(to_high ? high_image : low_image, core.index());
    ARCH::write_object_image(to_high ? low_image : high_image, core.index());
    // 割り込みの当たる位相をずらす。
    phase = phase * 1103515245u + 12345u;
    for (uint32_t spin = phase >> 27; spin != 0; --spin) __asm__ volatile("nop");
  }
  ARCH::write_object_image(ARCH::EMPTY_IMAGE, core.index());
  ARCH::apply_stack_window(ARCH::PRIVILEGED_STACK_RBAR, ARCH::PRIVILEGED_STACK_RLAR, core);
  ARCH::apply_grant_window(0, 0, core);
  ARCH::mpu_sync(core);
  ARCH::bounds_table::invalidate(core.index());
}

}  // namespace

void window_switch_stress() {
  const ARCH::core_num core;
  KERNEL::BOARD::diag_printf("[WINSW] start (a fault here means an open-to-open window leaked)\n");

  pwm_config config = pwm_get_default_config();
  pwm_config_set_wrap(&config, IRQ_PERIOD_CYCLES - 1u);
  pwm_init(SLICE, &config, false);
  pwm_clear_irq(SLICE);
  pwm_set_irq0_enabled(SLICE, true);
  irq_set_exclusive_handler(PWM_IRQ_WRAP_0, window_switch_irq);
  irq_set_priority(PWM_IRQ_WRAP_0, 0x40);
  irq_set_enabled(PWM_IRQ_WRAP_0, true);
  pwm_set_enabled(SLICE, true);

  uint32_t phase = 1;
  for (uint32_t chunk = 0; chunk < CHUNKS; ++chunk) {
    // chunk の間は PendSV (最低優先度) だけ止める: 影と MPU を書く順の途中で他の thread に替わらない。
    // 上の割り込みは通る。
    uint32_t basepri;
    __asm__ volatile("mrs %0, basepri\n\tmsr basepri, %1" : "=&r"(basepri) : "r"(0x80u) : "memory");
    run_chunk(core, phase);
    __asm__ volatile("msr basepri, %0" :: "r"(basepri) : "memory");
  }

  pwm_set_enabled(SLICE, false);
  irq_set_enabled(PWM_IRQ_WRAP_0, false);
  irq_remove_handler(PWM_IRQ_WRAP_0, window_switch_irq);
  pwm_set_irq0_enabled(SLICE, false);
  KERNEL::BOARD::diag_printf("[WINSW] PASS switches=%lu interrupts=%lu\n",
                             (unsigned long)(CHUNKS * SWITCHES_PER_CHUNK * 6u),
                             (unsigned long)s_interrupts);
}

}  // namespace selftest
}  // namespace shizuku
#endif
