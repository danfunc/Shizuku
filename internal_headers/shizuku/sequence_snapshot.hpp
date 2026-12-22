#ifndef SHIZUKU_SEQUENCE_SNAPSHOT_HPP
#define SHIZUKU_SEQUENCE_SNAPSHOT_HPP

#include <atomic>
#include <cstdint>
#include <type_traits>

namespace shizuku::sequence_snapshot {

template <class T>
[[gnu::always_inline]] inline std::remove_cv_t<T> load(const T &word) {
  using Value = std::remove_cv_t<T>;
  static_assert(std::is_trivially_copyable_v<Value>);
  Value value;
  // host 試験が「読んでいる途中の書換え」を決まった欄の直前に差し込む口。製品では定義しない。
#ifdef SHIZUKU_SEQUENCE_SNAPSHOT_TEST_HOOK
  SHIZUKU_SEQUENCE_SNAPSHOT_TEST_HOOK(static_cast<const volatile void *>(&word));
#endif
  __atomic_load(&word, &value, __ATOMIC_RELAXED);
  return value;
}

template <class T>
[[gnu::always_inline]] inline void store(T &word, T value) {
  __atomic_store_n(&word, value, __ATOMIC_RELAXED);
}

[[gnu::always_inline]] inline uint32_t read_begin(const uint32_t &seq) {
  return __atomic_load_n(&seq, __ATOMIC_ACQUIRE);
}

inline bool read_end(const uint32_t &seq, uint32_t before) {
  // A payload load that sees a concurrent writer's store connects these
  // fences and forces the closing sequence load to see its odd value or later.
  std::atomic_thread_fence(std::memory_order_acquire);
  return load(seq) == before;
}

[[gnu::always_inline]] inline bool read_end_pair(
    const uint32_t &seq1, uint32_t before1,
    const uint32_t &seq2, uint32_t before2) {
  // Both payloads were read before either closing check, so one acquire fence
  // pairs with the writer release stores for both sequence words.
  std::atomic_thread_fence(std::memory_order_acquire);
  return load(seq1) == before1 && load(seq2) == before2;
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
