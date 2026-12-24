#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP

#include "arch/riscv/rv32.hpp"
#include "chips/esp32_c6/chip.hpp"
#include "boards/esp32_c6/esp32_c6.hpp"
#include "shizuku/concepts/arch.hpp"
#include "shizuku/concepts/board.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/memory_managers/freestanding.hpp"
#include "shizuku/templates/cpu_manager.hpp"
#include "shizuku/templates/kernel.hpp"
#include "shizuku/templates/kernel_object.hpp"

namespace shizuku::boards {
// esp32_c6 の型のまま、猶予期間だけを 2 コアの doorbell にした host 用の板。待ちは試験が差し替えて
// 観測する (何番を待ったか・どのコアが未応答か)。
struct revoke_host_board : esp32_c6 {
  static constexpr uint32_t CORE_COUNT = 2;
  static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::DOORBELL;
  static bool quiesce();
  static uint32_t quiesce_request();
  static bool quiesce_done(uint32_t ticket);
  static bool quiesce_wait(uint32_t ticket);
};
}  // namespace shizuku::boards

namespace shizuku {
using ARCH = shizuku::archs::rv32<16, 4, shizuku::chips::esp32_c6::plic_vector_mode>;
using CHIP = shizuku::chips::esp32_c6::chip;
namespace stream {
template <typename REC>
using handle = basic_handle<REC, ::shizuku::ARCH>;
}
using BOARD = shizuku::boards::revoke_host_board;
using CPU_MANAGER = shizuku::templates::cpu_manager<ARCH, CHIP, BOARD, 1>;
using MEMORY_MANAGER = shizuku::memory_managers::freestanding;
using KERNEL = shizuku::templates::kernel<CPU_MANAGER, MEMORY_MANAGER>;
using KERNEL_OBJECT = shizuku::templates::kernel_object<KERNEL, 72, 16, 32, 32>;
inline constexpr bool xip_cost_probe_enabled = false;
inline constexpr bool route_cost_probe_enabled = false;
inline constexpr unsigned layout_pad_bytes = 0;
inline constexpr decltype(sizeof(0)) BOOKKEEPING_BYTES = 65536;
inline constexpr decltype(sizeof(0)) OBJECT_ARENA_BYTES = 131072;
inline constexpr decltype(sizeof(0)) THREAD_STACK_BYTES = 4096;
inline constexpr decltype(sizeof(0)) BOOT_STACK_BYTES = 8192;
inline constexpr decltype(sizeof(0)) BOOT_STACK_ALIGN = 8;
#if defined(SHIZUKU_C6_UMODE)
inline constexpr bool OBJECT_PROTECTION_REQUIRED = true;
#else
inline constexpr bool OBJECT_PROTECTION_REQUIRED = false;
#endif
}  // namespace shizuku

template struct shizuku::protection_check<shizuku::ARCH, shizuku::OBJECT_PROTECTION_REQUIRED>;

#endif  // SHIZUKU_CONFIG_HPP
