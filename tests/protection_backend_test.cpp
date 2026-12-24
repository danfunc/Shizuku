// コンパイル時検証: protection_backend / protection_config_ok の要件と 4 arch の全 12 能力値。
#include <cstdint>

#include "arch/armv6m/armv6m.hpp"
#define SHIZUKU_C5_SKELETON_PERMITTED 1
#include "chips/esp32_c5/rv32_c5.hpp"
#define SHIZUKU_C6_SKELETON_PERMITTED 1
#include "chips/esp32_c6/rv32_c6.hpp"
#include "shizuku/object_bounds.hpp"

namespace protection_backend_test_cases {

using shizuku::grant_access;
using shizuku::protection_backend;
using shizuku::protection_config_ok;

// 保護ありの偽の arch が持つ、共通の表の口。
struct fake_image_ops {
  using protection_image = int;
  static constexpr int EMPTY_IMAGE = 0;
  static bool encode_object_image(const shizuku::object_bounds &, int &) { return true; }
  static void write_object_image(const int &, uint32_t) {}
  static bool mmio_permitted(const shizuku::address_range &) { return true; }
};

// ---------------------------------------------------------------------------
// 1. 4 arch の全 12 能力値を設計案 3 節の表どおり static_assert で固定する
// ---------------------------------------------------------------------------
// armv8m の値は protection_backend_armv8m_test.cpp (別の翻訳単位: armv6m.hpp と armv8m.hpp は
// 同じ名前の extern "C" 関数を別の型で宣言するので、同じ翻訳単位に置けない)。

using v6m = shizuku::archs::armv6m_rp2040;
static_assert(protection_backend<v6m>);
static_assert(protection_config_ok<v6m, true>);
static_assert(!protection_config_ok<v6m, false>);
static_assert(v6m::HAS_OBJECT_PROTECTION == true);
static_assert(v6m::PROTECTION_GRANULE_BYTES == 256u);
static_assert(v6m::HAS_OBJECT_CODE_RANGE == false);
static_assert(v6m::HAS_OBJECT_USER_ENTRY == false);
static_assert(v6m::GRANT_ACCESS == grant_access::READ_ONLY);
static_assert(v6m::GRANT_ROUNDS_OUTWARD == false);
static_assert(v6m::GRANT_CLEARED_BY_RESUME_FRAME == true);
static_assert(v6m::OBJECT_WINDOW_AT_RESUME == false);
static_assert(v6m::REBUILDS_UNPRIVILEGED_RESUME_FRAME == false);
static_assert(v6m::HAS_STACK_WINDOW == false);
static_assert(v6m::context_t::HAS_STACK_WINDOW == false);
static_assert(v6m::STACK_WINDOW_ALIGN == 4096u);
static_assert(v6m::RESTRICT_UNPRIVILEGED_CREATE == false);

using c6 = shizuku::archs::rv32_c6;
static_assert(protection_backend<c6>);
#if defined(SHIZUKU_C6_UMODE)
static_assert(protection_config_ok<c6, true>);
static_assert(!protection_config_ok<c6, false>);
static_assert(c6::HAS_OBJECT_PROTECTION == true);
static_assert(c6::PROTECTION_GRANULE_BYTES == 4u);
static_assert(c6::HAS_OBJECT_CODE_RANGE == true);
static_assert(c6::HAS_OBJECT_USER_ENTRY == true);
static_assert(c6::GRANT_ACCESS == grant_access::READ_WRITE);
static_assert(c6::GRANT_ROUNDS_OUTWARD == true);
static_assert(c6::HAS_STACK_WINDOW == true);
static_assert(c6::context_t::HAS_STACK_WINDOW == true);
#else
static_assert(protection_config_ok<c6, false>);
static_assert(!protection_config_ok<c6, true>);
static_assert(c6::HAS_OBJECT_PROTECTION == false);
static_assert(c6::PROTECTION_GRANULE_BYTES == 0u);
static_assert(c6::HAS_OBJECT_CODE_RANGE == false);
static_assert(c6::HAS_OBJECT_USER_ENTRY == false);
static_assert(c6::GRANT_ACCESS == grant_access::NONE);
static_assert(c6::GRANT_ROUNDS_OUTWARD == false);
static_assert(c6::HAS_STACK_WINDOW == false);
static_assert(c6::context_t::HAS_STACK_WINDOW == false);
#endif
static_assert(c6::GRANT_CLEARED_BY_RESUME_FRAME == false);
static_assert(c6::OBJECT_WINDOW_AT_RESUME == false);
static_assert(c6::REBUILDS_UNPRIVILEGED_RESUME_FRAME == true);
static_assert(c6::STACK_WINDOW_ALIGN == 8u);
static_assert(c6::RESTRICT_UNPRIVILEGED_CREATE == true);

using c5 = shizuku::archs::rv32_c5;
static_assert(protection_backend<c5>);
static_assert(protection_config_ok<c5, false>);
// 貸与窓は丸めずに PMP の TOR で張る: rv32 はどの範囲も受け付ける。
static_assert(c5::region_range_representable(0x40800001u, 0x40800003u));
static_assert(c6::region_range_representable(0x40800001u, 0x40800003u));
static_assert(!protection_config_ok<c5, true>);
static_assert(c5::HAS_OBJECT_PROTECTION == false);
static_assert(c5::PROTECTION_GRANULE_BYTES == 0u);
static_assert(c5::HAS_OBJECT_CODE_RANGE == false);
static_assert(c5::HAS_OBJECT_USER_ENTRY == false);
static_assert(c5::GRANT_ACCESS == grant_access::NONE);
static_assert(c5::GRANT_ROUNDS_OUTWARD == false);
static_assert(c5::GRANT_CLEARED_BY_RESUME_FRAME == false);
static_assert(c5::OBJECT_WINDOW_AT_RESUME == false);
static_assert(c5::REBUILDS_UNPRIVILEGED_RESUME_FRAME == true);
static_assert(c5::HAS_STACK_WINDOW == false);
static_assert(c5::context_t::HAS_STACK_WINDOW == false);
static_assert(c5::STACK_WINDOW_ALIGN == 8u);
static_assert(c5::RESTRICT_UNPRIVILEGED_CREATE == false);

// ---------------------------------------------------------------------------
// 2. 最小の正常ベース型 (保護あり / 保護なし / core_num あり)
// ---------------------------------------------------------------------------
struct dummy_frame {};
struct dummy_window {
  uint32_t rbar = 0;
  uint32_t rlar = 0;
};
struct dummy_ctx_false {
  static constexpr bool HAS_STACK_WINDOW = false;
};
struct dummy_ctx_true {
  static constexpr bool HAS_STACK_WINDOW = true;
};

struct valid_protected : fake_image_ops {
  using context_t = dummy_ctx_true;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = true;
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 4u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = true;
  static constexpr bool HAS_OBJECT_USER_ENTRY = true;
  static constexpr grant_access GRANT_ACCESS = grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = true;
  static constexpr bool STACK_WINDOW_FIXED_BOTTOM = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;

  static dummy_window encode_stack_window(uintptr_t, uintptr_t) { return {}; }
  static void switch_callee_protection(context_t &, exception_frame_t &, uint32_t, bool) {}
  static void switch_caller_protection(uint32_t) {}
  static void set_entry_for_object(exception_frame_t &, uintptr_t, uint32_t) {}
  static uintptr_t trusted_stack_top() { return 0; }
  static void set_unprivileged_resume_metadata(exception_frame_t &, uintptr_t, uintptr_t, bool) {}
};
static_assert(protection_backend<valid_protected>);
static_assert(protection_config_ok<valid_protected, true>);
static_assert(!protection_config_ok<valid_protected, false>);

struct valid_unprotected {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
static_assert(protection_backend<valid_unprotected>);
static_assert(protection_config_ok<valid_unprotected, false>);
static_assert(!protection_config_ok<valid_unprotected, true>);

// CHECKS_USER_POINTERS は必須の宣言で、true なら判定の 2 口も必須。
struct window_without_shape : valid_unprotected {
  static constexpr bool HAS_STACK_WINDOW = true;
};
static_assert(!shizuku::stack_window_shape_declared<window_without_shape>);
struct window_with_shape : window_without_shape {
  static constexpr bool STACK_WINDOW_FIXED_BOTTOM = true;
};
static_assert(shizuku::stack_window_shape_declared<window_with_shape>);
struct checks_without_functions : valid_unprotected {
  static constexpr bool CHECKS_USER_POINTERS = true;
};
static_assert(!protection_backend<checks_without_functions>);
struct checks_with_functions : checks_without_functions {
  static bool caller_may_access(const context_t &, uintptr_t, uintptr_t, bool) { return false; }
  static bool user_string_allowed(uintptr_t, uintptr_t) { return false; }
};
static_assert(protection_backend<checks_with_functions>);
struct checks_wrong_type : valid_unprotected {
  static constexpr int CHECKS_USER_POINTERS = 0;
};
static_assert(!protection_backend<checks_wrong_type>);

// 保護が無くても非特権の再開フレームを作り直す型 (rv32_c5 相当)。2 関数があれば正常。
struct valid_unprotected_rebuilds : valid_unprotected {
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = true;
  static uintptr_t trusted_stack_top() { return 0; }
  static void set_unprivileged_resume_metadata(exception_frame_t &, uintptr_t, uintptr_t, bool) {}
};
static_assert(protection_backend<valid_unprotected_rebuilds>);
static_assert(protection_config_ok<valid_unprotected_rebuilds, false>);

struct dummy_cpuid {
  static uint32_t read() noexcept { return 0; }
};
struct valid_core_aware : valid_protected {
  using core_num = shizuku::basic_core_num<dummy_cpuid>;
  static void switch_callee_protection(context_t &, exception_frame_t &, uint32_t, bool, core_num) {}
  static void switch_caller_protection(uint32_t, core_num) {}
};
static_assert(protection_backend<valid_core_aware>);
static_assert(protection_config_ok<valid_core_aware, true>);

// ---------------------------------------------------------------------------
// 3. 12 項目の各宣言を 1 つ欠いた型と型誤り -> !protection_backend
// ---------------------------------------------------------------------------
struct miss_has_prot {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_granule {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_code_range {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_user_entry {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_grant_access {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_grant_rounds {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_grant_cleared {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_window_at_resume {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_stack_window {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_stack_align {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
};
struct miss_restrict_create {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = false;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
};
struct wrong_granule_type : valid_unprotected {
  static constexpr int PROTECTION_GRANULE_BYTES = 0;
};
struct mismatch_ctx_stack_window : valid_unprotected {
  using context_t = dummy_ctx_true;
};

static_assert(!protection_backend<miss_has_prot>);
static_assert(!protection_backend<miss_granule>);
static_assert(!protection_backend<miss_code_range>);
static_assert(!protection_backend<miss_user_entry>);
static_assert(!protection_backend<miss_grant_access>);
static_assert(!protection_backend<miss_grant_rounds>);
static_assert(!protection_backend<miss_grant_cleared>);
static_assert(!protection_backend<miss_window_at_resume>);
static_assert(!protection_backend<miss_stack_window>);
static_assert(!protection_backend<miss_stack_align>);
static_assert(!protection_backend<miss_restrict_create>);
static_assert(!protection_backend<wrong_granule_type>);
static_assert(!protection_backend<mismatch_ctx_stack_window>);

// REBUILDS_UNPRIVILEGED_RESUME_FRAME の宣言だけを欠く型。
template <class BASE> struct without_rebuild_decl {
  using context_t = typename BASE::context_t;
  using exception_frame_t = typename BASE::exception_frame_t;
  static constexpr bool HAS_OBJECT_PROTECTION = BASE::HAS_OBJECT_PROTECTION;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = BASE::PROTECTION_GRANULE_BYTES;
  static constexpr bool HAS_OBJECT_CODE_RANGE = BASE::HAS_OBJECT_CODE_RANGE;
  static constexpr bool HAS_OBJECT_USER_ENTRY = BASE::HAS_OBJECT_USER_ENTRY;
  static constexpr grant_access GRANT_ACCESS = BASE::GRANT_ACCESS;
  static constexpr bool GRANT_ROUNDS_OUTWARD = BASE::GRANT_ROUNDS_OUTWARD;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = BASE::GRANT_CLEARED_BY_RESUME_FRAME;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = BASE::OBJECT_WINDOW_AT_RESUME;
  static constexpr bool HAS_STACK_WINDOW = BASE::HAS_STACK_WINDOW;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = BASE::STACK_WINDOW_ALIGN;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = BASE::RESTRICT_UNPRIVILEGED_CREATE;
  static constexpr bool CHECKS_USER_POINTERS = BASE::CHECKS_USER_POINTERS;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = BASE::HAS_SUPERVISOR_PROBE_ADDRESS;
};
static_assert(!protection_backend<without_rebuild_decl<valid_unprotected>>);

// ---------------------------------------------------------------------------
// 4. 必要な関数を 1 つ欠いた型 -> !protection_backend
// ---------------------------------------------------------------------------
struct miss_encode_stack : fake_image_ops {
  using context_t = dummy_ctx_false;
  using exception_frame_t = dummy_frame;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 4u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = false;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8u;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
  static void switch_callee_protection(context_t &, exception_frame_t &, uint32_t, bool) {}
  static void switch_caller_protection(uint32_t) {}
};
struct miss_switch_callee : miss_encode_stack {
  static dummy_window encode_stack_window(uintptr_t, uintptr_t) { return {}; }
  static void switch_callee_protection() = delete;
};
struct miss_switch_caller : miss_encode_stack {
  static dummy_window encode_stack_window(uintptr_t, uintptr_t) { return {}; }
  static void switch_caller_protection() = delete;
};
struct miss_encode_image : valid_protected {
  static bool encode_object_image() = delete;
};
struct miss_write_image : valid_protected {
  static void write_object_image() = delete;
};
static_assert(!protection_backend<miss_encode_image>);
static_assert(!protection_backend<miss_write_image>);
struct miss_mmio_permitted : valid_protected {
  static bool mmio_permitted() = delete;
};
static_assert(!protection_backend<miss_mmio_permitted>);
struct miss_entry_fn : valid_protected {
  static void set_entry_for_object() = delete;
};
struct miss_kstack_top_fn : valid_protected {
  static uintptr_t trusted_stack_top() = delete;
};
struct miss_resume_meta_fn : valid_protected {
  static void set_unprivileged_resume_metadata() = delete;
};
struct miss_core_switch_fn : valid_core_aware {
  static void switch_caller_protection(uint32_t) {}
  static void switch_caller_protection(uint32_t, core_num) = delete;
};

static_assert(!protection_backend<miss_encode_stack>);
static_assert(!protection_backend<miss_switch_callee>);
static_assert(!protection_backend<miss_switch_caller>);
static_assert(!protection_backend<miss_entry_fn>);
static_assert(!protection_backend<miss_kstack_top_fn>);
static_assert(!protection_backend<miss_resume_meta_fn>);
static_assert(!protection_backend<miss_core_switch_fn>);
// 保護が無くても REBUILDS_UNPRIVILEGED_RESUME_FRAME が true なら 2 関数とも必須。
struct miss_kstack_top_unprot : valid_unprotected_rebuilds {
  static uintptr_t trusted_stack_top() = delete;
};
struct miss_resume_meta_unprot : valid_unprotected_rebuilds {
  static void set_unprivileged_resume_metadata() = delete;
};
static_assert(!protection_backend<miss_kstack_top_unprot>);
static_assert(!protection_backend<miss_resume_meta_unprot>);

// ---------------------------------------------------------------------------
// 5. 構成食い違い・禁止組合せ -> !protection_config_ok
// ---------------------------------------------------------------------------
struct bad_granule_nonzero : valid_unprotected {
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 4u;
};
struct bad_granule_zero : valid_protected {
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 0u;
};
struct bad_code_no_prot : valid_unprotected {
  static constexpr bool HAS_OBJECT_CODE_RANGE = true;
  static uintptr_t trusted_stack_top() { return 0; }
  static void set_unprivileged_resume_metadata(exception_frame_t &, uintptr_t, uintptr_t, bool) {}
};
struct bad_stack_no_prot : valid_unprotected {
  using context_t = dummy_ctx_true;
  static constexpr bool HAS_STACK_WINDOW = true;
};
struct bad_resume_win_no_prot : valid_unprotected {
  static constexpr bool OBJECT_WINDOW_AT_RESUME = true;
};
struct bad_grant_none_with_prot : valid_protected {
  static constexpr grant_access GRANT_ACCESS = grant_access::NONE;
};

static_assert(!protection_config_ok<bad_granule_nonzero, false>);
static_assert(!protection_config_ok<bad_granule_zero, true>);
static_assert(!protection_config_ok<bad_code_no_prot, false>);
static_assert(!protection_config_ok<bad_stack_no_prot, false>);
static_assert(!protection_config_ok<bad_resume_win_no_prot, false>);
static_assert(!protection_config_ok<bad_grant_none_with_prot, true>);

} // namespace protection_backend_test_cases

int main() { return 0; }
