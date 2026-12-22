#include <array>
#include <atomic>
#include <concepts>
#include <cstdarg>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <initializer_list>
#include <type_traits>
#include <utility>

namespace shizuku::arch::x86_64::cxx_check {

enum class SampleEnum : uint16_t { A = 1, B = 2 };

static_assert(std::is_same_v<std::size_t, decltype(sizeof(int))>);
static_assert(sizeof(std::byte) == 1);
static_assert(std::is_same_v<std::uint64_t, unsigned long>);
static_assert(std::is_same_v<std::underlying_type_t<SampleEnum>, uint16_t>);
static_assert(std::is_enum_v<SampleEnum>);
static_assert(std::is_integral_v<std::uintptr_t>);
static_assert(!std::is_integral_v<void*>);
static_assert(std::is_pointer_v<const int*>);
static_assert(std::is_function_v<void(int)>);
static_assert(!std::is_function_v<void (*)(int)>);
static_assert(std::is_trivially_copyable_v<int>);
static_assert(std::is_same_v<std::remove_cv_t<const volatile int>, int>);
static_assert(std::is_same_v<std::remove_pointer_t<int* const>, int>);
static_assert(std::is_same_v<std::conditional_t<true, int, long>, int>);
static_assert(std::is_same_v<std::conditional_t<false, int, long>, long>);
static_assert(std::same_as<int, int>);
static_assert(!std::same_as<int, unsigned int>);
static_assert(std::convertible_to<int, long>);
static_assert(std::is_same_v<std::make_index_sequence<3>,
                             std::index_sequence<0, 1, 2>>);

constexpr int sum_array() {
  std::array<int, 5> a{};
  for (unsigned i : {0u, 1u, 2u, 3u, 4u}) {
    a[i] = static_cast<int>(i + 1);
  }
  int s = 0;
  for (int v : a) {
    s += v;
  }
  return s;
}
static_assert(sum_array() == 15);
static_assert(std::array<int, 0>{}.empty());

void check_runtime_symbols() {
  std::atomic_thread_fence(std::memory_order_acquire);
  std::atomic_thread_fence(std::memory_order_release);
  int x = 1;
  int y = 2;
  std::swap(x, y);
  (void)x;
  (void)y;
}

}  // namespace shizuku::arch::x86_64::cxx_check
