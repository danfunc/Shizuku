#ifndef SHIZUKU_SEQUENCE_SNAPSHOT_HPP
#define SHIZUKU_SEQUENCE_SNAPSHOT_HPP

#include <atomic>
#include <cstdint>

namespace shizuku::sequence_snapshot {

template <class T>
inline T load(const T &word) {
  return __atomic_load_n(&word, __ATOMIC_RELAXED);
}

template <class T>
inline void store(T &word, T value) {
  __atomic_store_n(&word, value, __ATOMIC_RELAXED);
}

inline uint32_t read_begin(const uint32_t &seq) {
  return __atomic_load_n(&seq, __ATOMIC_ACQUIRE);
}

inline bool read_end(const uint32_t &seq, uint32_t before) {
  // A payload load that sees a concurrent writer's store connects these
  // fences and forces the closing sequence load to see its odd value or later.
  std::atomic_thread_fence(std::memory_order_acquire);
  return load(seq) == before;
}

// The caller serializes writers. Leave a saturated counter permanently odd.
inline bool write_begin(uint32_t &seq) {
  const uint32_t before = load(seq);
  if (before & 1u) return false;
  store(seq, before + 1u);
  if (before == UINT32_MAX - 1u) return false;
  std::atomic_thread_fence(std::memory_order_release);
  return true;
}

inline void write_end(uint32_t &seq) {
  __atomic_store_n(&seq, load(seq) + 1u, __ATOMIC_RELEASE);
}

} // namespace shizuku::sequence_snapshot

#endif
