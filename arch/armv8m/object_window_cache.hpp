#ifndef SHIZUKU_ARCH_ARMV8M_OBJECT_WINDOW_CACHE_HPP
#define SHIZUKU_ARCH_ARMV8M_OBJECT_WINDOW_CACHE_HPP

#include <cstdint>

namespace shizuku::archs::armv8m_detail {

template <class Entry>
struct cached_object_window {
  uint32_t id = 0xFFFFFFFFu;
  uint32_t seq = 0;
  Entry data{};
  Entry mmio{};
};

// Shared production/test seqlock read. Payload is trusted only after both version
// observations match and are even. read_payload may model a writer between reads.
template <class Window, class ReadSnapshotVersion, class ReadPayload>
[[gnu::always_inline]] inline bool snapshot_object_window(
    uint32_t id, uint32_t maximum, ReadSnapshotVersion read_version, ReadPayload read_payload,
    Window &copy, uint32_t &version) {
  if (id >= maximum) return false;
  const uint32_t before = read_version(id);
  if (before & 1u) return false;
  copy = read_payload(id);
  version = read_version(id);
  return before == version && !(version & 1u);
}

template <class Window, class Entry, class ReadAcquireVersion, class ReadSnapshotVersion,
          class ReadPayload,
          class MakeWindow, class Apply, class Close>
[[gnu::always_inline]] inline void ensure_object_window(
    uint32_t id, uint32_t maximum, uint32_t &programmed,
    uint32_t &programmed_seq, cached_object_window<Entry> (&cache)[2], uint32_t &next,
    ReadAcquireVersion read_acquire_version, ReadSnapshotVersion read_snapshot_version,
    ReadPayload read_payload, MakeWindow make_window, Apply apply, Close close) {
  uint32_t version = id < maximum ? read_acquire_version(id) : 1u;
  if (programmed == id && !(version & 1u) && programmed_seq == version) return;
  if (id < maximum && !(version & 1u)) {
    for (const auto &cached : cache) {
      if (cached.id == id && cached.seq == version) {
        apply(make_window(id, cached.data, cached.mmio));
        programmed = id;
        programmed_seq = version;
        return;
      }
    }
  }
  Window copy{};
  if (!snapshot_object_window(id, maximum, read_snapshot_version, read_payload, copy, version)) {
    close();
    programmed = 0xFFFFFFFFu;
    return;
  }
  apply(copy);
  auto &slot = cache[next++ & 1u];
  slot.data = copy.data;
  slot.mmio = copy.mmio;
  slot.seq = version;
  slot.id = id;
  programmed = id;
  programmed_seq = version;
}

template <bool UseCache, class C0Path, class CachedPath>
[[gnu::always_inline]] inline void ensure_object_window_path(C0Path c0_path,
                                                              CachedPath cached_path) {
  if constexpr (UseCache) cached_path();
  else c0_path();
}

} // namespace shizuku::archs::armv8m_detail
#endif
