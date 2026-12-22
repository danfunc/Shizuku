#include "shizuku/memory_managers/freestanding.hpp"

#include <cstddef>
#include <cstdint>

namespace shizuku::memory_managers {
namespace {

constexpr size_t kX86_64HeapBytes = 8u * 1024u * 1024u;
constexpr uintptr_t kHeapAlign = 16u;

alignas(16) __attribute__((section(".shizuku_heap")))
uint8_t s_x86_64_kernel_heap[kX86_64HeapBytes];
uintptr_t s_allocated_offset = 0;

}  // namespace

templates::result<void*> freestanding::kernel_malloc(uintptr_t size) {
  if (size == 0 || size > sizeof(s_x86_64_kernel_heap) - s_allocated_offset) {
    return {result_code::allocation_failed,
            "x86_64 static heap exhausted or invalid size\n"};
  }
  const uintptr_t aligned_size =
      (size + (kHeapAlign - 1u)) & ~(kHeapAlign - 1u);
  if (aligned_size > sizeof(s_x86_64_kernel_heap) - s_allocated_offset) {
    return {result_code::allocation_failed, "x86_64 static heap exhausted\n"};
  }
  void* addr = &s_x86_64_kernel_heap[s_allocated_offset];
  s_allocated_offset += aligned_size;
  return addr;
}

templates::result<void> freestanding::kernel_free(void* ptr) {
  if (ptr == nullptr) {
    return {};
  }
  return {result_code::allocation_failed,
          "individual free not supported on x86_64 monotonic heap\n"};
}

templates::result<void> freestanding::init() {
  s_allocated_offset = 0;
  return {};
}

}  // namespace shizuku::memory_managers
