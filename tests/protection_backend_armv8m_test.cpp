// コンパイル時検証: armv8m の全 12 能力値。protection_backend_test の 2 つ目の翻訳単位
// (armv6m.hpp と armv8m.hpp は同じ翻訳単位に include できない)。
// Apple の host clang は armv8m の asm をコンパイルできないので飛ばす。
#if defined(__ARM_ARCH_8M_MAIN__) || !defined(__APPLE__)
#include "arch/armv8m/armv8m.hpp"
#include "shizuku/object_bounds.hpp"

namespace protection_backend_armv8m_test_cases {

using shizuku::grant_access;
using shizuku::protection_backend;
using shizuku::protection_config_ok;

using v8m = shizuku::archs::armv8m_rp2350;
static_assert(protection_backend<v8m>);
static_assert(protection_config_ok<v8m, true>);
static_assert(!protection_config_ok<v8m, false>);
// 貸与窓は丸めて張るので、端が揃わない範囲も受け付ける (armv6m の値は arch/armv6m/region_range_test)。
static_assert(v8m::region_range_representable(0x20000001u, 0x20000003u));
static_assert(v8m::region_range_representable(0, 0));
// 登録の拒否条件: DMA / PIO / PPB にかかる MMIO と、32B に揃わない端 (空の範囲は対象外)。
static_assert(v8m::mmio_permitted({0x40070000u, 0x40071000u}));
static_assert(!v8m::mmio_permitted({0x50000000u, 0x50001000u}));
static_assert(!v8m::mmio_permitted({0x4FFFF000u, 0x50000100u}));
static_assert(!v8m::mmio_permitted({0x50200000u, 0x50201000u}));
static_assert(!v8m::mmio_permitted({0xE000E000u, 0xE000F000u}));
static_assert(v8m::object_window_aligned({0x20040020u, 0x20040040u}));
static_assert(!v8m::object_window_aligned({0x20040010u, 0x20040040u}));
static_assert(!v8m::object_window_aligned({0x20040000u, 0x20040041u}));
static_assert(v8m::object_window_aligned({0, 0}));
static_assert(v8m::HAS_OBJECT_PROTECTION == true);
static_assert(v8m::PROTECTION_GRANULE_BYTES == 32u);
static_assert(v8m::HAS_OBJECT_CODE_RANGE == false);
static_assert(v8m::HAS_OBJECT_USER_ENTRY == true);
static_assert(v8m::GRANT_ACCESS == grant_access::READ_ONLY);
static_assert(v8m::GRANT_ROUNDS_OUTWARD == true);
static_assert(v8m::GRANT_CLEARED_BY_RESUME_FRAME == true);
static_assert(v8m::OBJECT_WINDOW_AT_RESUME == true);
static_assert(v8m::REBUILDS_UNPRIVILEGED_RESUME_FRAME == false);
static_assert(v8m::HAS_STACK_WINDOW == false);
static_assert(v8m::context_t::HAS_STACK_WINDOW == false);
static_assert(v8m::STACK_WINDOW_ALIGN == 32u);
static_assert(v8m::RESTRICT_UNPRIVILEGED_CREATE == false);

} // namespace protection_backend_armv8m_test_cases
#endif
