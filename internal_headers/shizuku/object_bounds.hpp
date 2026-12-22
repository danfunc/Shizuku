#ifndef SHIZUKU_OBJECT_BOUNDS_HPP
#define SHIZUKU_OBJECT_BOUNDS_HPP

#include <concepts>
#include <cstdint>
#include "shizuku/core_num.hpp"

namespace shizuku {

enum class grant_access : uint8_t {
  NONE = 0,
  READ_ONLY = 1,
  READ_WRITE = 2,
};

template <class A>
concept protection_capabilities_declared = requires {
  requires std::same_as<decltype(A::HAS_OBJECT_PROTECTION), const bool>;
  requires std::same_as<decltype(A::PROTECTION_GRANULE_BYTES), const uint32_t>;
  requires std::same_as<decltype(A::HAS_OBJECT_CODE_RANGE), const bool>;
  requires std::same_as<decltype(A::HAS_OBJECT_USER_ENTRY), const bool>;
  requires std::same_as<decltype(A::REBUILDS_UNPRIVILEGED_RESUME_FRAME), const bool>;
  requires std::same_as<decltype(A::GRANT_ACCESS), const grant_access>;
  requires std::same_as<decltype(A::GRANT_ROUNDS_OUTWARD), const bool>;
  requires std::same_as<decltype(A::GRANT_CLEARED_BY_RESUME_FRAME), const bool>;
  requires std::same_as<decltype(A::OBJECT_WINDOW_AT_RESUME), const bool>;
  requires std::same_as<decltype(A::HAS_STACK_WINDOW), const bool>;
  requires std::same_as<decltype(A::context_t::HAS_STACK_WINDOW), const bool>;
  requires A::HAS_STACK_WINDOW == A::context_t::HAS_STACK_WINDOW;
  requires std::same_as<decltype(A::STACK_WINDOW_ALIGN), const uintptr_t>;
  requires std::same_as<decltype(A::RESTRICT_UNPRIVILEGED_CREATE), const bool>;
};

template <class A>
concept protection_switch_ops =
    requires(uintptr_t address) {
      { A::encode_stack_window(address, address).rbar } -> std::convertible_to<uint32_t>;
      { A::encode_stack_window(address, address).rlar } -> std::convertible_to<uint32_t>;
    } &&
    ((arch_has_core_num<A> &&
      requires(typename A::context_t &context, typename A::exception_frame_t &frame,
               uint32_t id, bool flag, core_arg_t<A> core) {
        { A::switch_callee_protection(context, frame, id, flag, core) } -> std::same_as<void>;
        { A::switch_caller_protection(id, core) } -> std::same_as<void>;
      }) ||
     (!arch_has_core_num<A> &&
      requires(typename A::context_t &context, typename A::exception_frame_t &frame,
               uint32_t id, bool flag) {
        { A::switch_callee_protection(context, frame, id, flag) } -> std::same_as<void>;
        { A::switch_caller_protection(id) } -> std::same_as<void>;
      }));

template <class A>
concept protection_backend =
    protection_capabilities_declared<A> &&
    (!A::HAS_OBJECT_PROTECTION || protection_switch_ops<A>) &&
    (!A::HAS_OBJECT_USER_ENTRY ||
     requires(typename A::exception_frame_t &frame, uintptr_t pc, uint32_t id) {
       { A::set_entry_for_object(frame, pc, id) } -> std::same_as<void>;
     }) &&
    (!A::REBUILDS_UNPRIVILEGED_RESUME_FRAME ||
     requires(typename A::exception_frame_t &frame, uintptr_t sp, uintptr_t top, bool scrub) {
       { A::trusted_stack_top() } -> std::same_as<uintptr_t>;
       { A::set_unprivileged_resume_metadata(frame, sp, top, scrub) } -> std::same_as<void>;
     });

template <class A, bool REQUIRED>
concept protection_config_ok =
    protection_backend<A> &&
    (A::HAS_OBJECT_PROTECTION == REQUIRED) &&
    (A::HAS_OBJECT_PROTECTION == (A::PROTECTION_GRANULE_BYTES != 0u)) &&
    (!A::HAS_OBJECT_CODE_RANGE || A::HAS_OBJECT_PROTECTION) &&
    (!A::HAS_STACK_WINDOW || A::HAS_OBJECT_PROTECTION) &&
    (!A::OBJECT_WINDOW_AT_RESUME || A::HAS_OBJECT_PROTECTION) &&
    (!A::HAS_OBJECT_PROTECTION || A::GRANT_ACCESS != grant_access::NONE);

namespace protection_detail {

template <class A, bool REQUIRED>
consteval bool matches_required() {
  if constexpr (protection_backend<A>) {
    return A::HAS_OBJECT_PROTECTION == REQUIRED;
  } else {
    return true;
  }
}

template <class A>
consteval bool granule_consistent() {
  if constexpr (protection_backend<A>) {
    return A::HAS_OBJECT_PROTECTION == (A::PROTECTION_GRANULE_BYTES != 0u);
  } else {
    return true;
  }
}

template <class A>
consteval bool code_range_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_OBJECT_CODE_RANGE || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool stack_window_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_STACK_WINDOW || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool window_at_resume_valid() {
  if constexpr (protection_backend<A>) {
    return !A::OBJECT_WINDOW_AT_RESUME || A::HAS_OBJECT_PROTECTION;
  } else {
    return true;
  }
}

template <class A>
consteval bool grant_access_valid() {
  if constexpr (protection_backend<A>) {
    return !A::HAS_OBJECT_PROTECTION || A::GRANT_ACCESS != grant_access::NONE;
  } else {
    return true;
  }
}

} // namespace protection_detail

template <class A, bool REQUIRED>
struct protection_check {
  static_assert(protection_backend<A>,
                "能力を宣言し、有るなら関数も用意すること");
  static_assert(protection_detail::matches_required<A, REQUIRED>(),
                "製品の構成と arch の保護が食い違う");
  static_assert(protection_detail::granule_consistent<A>(),
                "HAS_OBJECT_PROTECTION と PROTECTION_GRANULE_BYTES が食い違う");
  static_assert(protection_detail::code_range_valid<A>(),
                "HAS_OBJECT_CODE_RANGE は HAS_OBJECT_PROTECTION が必要");
  static_assert(protection_detail::stack_window_valid<A>(),
                "HAS_STACK_WINDOW は HAS_OBJECT_PROTECTION が必要");
  static_assert(protection_detail::window_at_resume_valid<A>(),
                "OBJECT_WINDOW_AT_RESUME は HAS_OBJECT_PROTECTION が必要");
  static_assert(protection_detail::grant_access_valid<A>(),
                "保護ありの構成で GRANT_ACCESS == NONE は不可");
};

} // namespace shizuku

namespace shizuku::object_bounds_detail {

template <bool ReadOwner, class Window, class Load>
[[gnu::always_inline]] inline bool snapshot_window(const Window &window, const uint32_t &seq,
                                                    Window &copy, uint32_t &version, Load load) {
  const uint32_t before = load(seq);
  if (before & 1u) return false;
  if constexpr (ReadOwner) copy.owner_id = load(window.owner_id);
  copy.data.rbar = load(window.data.rbar);
  copy.data.rlar = load(window.data.rlar);
  copy.mmio.rbar = load(window.mmio.rbar);
  copy.mmio.rlar = load(window.mmio.rlar);
  version = load(seq);
  return before == version && !(version & 1u);
}

template <class Window, unsigned Count, class Acquire, class Load, class Apply>
[[gnu::always_inline]] inline void ensure_window(
    uint32_t id, uint32_t &programmed, uint32_t &programmed_seq,
    const Window (&windows)[Count], const uint32_t (&seq)[Count],
    Acquire acquire, Load load, Apply apply) {
  Window copy{};
  uint32_t version;
  if (id < Count) {
    if (programmed == id) {
      version = acquire(seq[id]);
      if (!(version & 1u) && programmed_seq == version) return;
    }
    if (snapshot_window<false>(windows[id], seq[id], copy, version, load)) {
      apply(copy);
      programmed = id;
      programmed_seq = version;
      return;
    }
  }
  apply(Window{});
  programmed = UINT32_MAX;
}

} // namespace shizuku::object_bounds_detail

#endif // SHIZUKU_OBJECT_BOUNDS_HPP
