#ifndef SHIZUKU_OBJECT_BOUNDS_HPP
#define SHIZUKU_OBJECT_BOUNDS_HPP

#include <cstdint>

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
