#include <stddef.h>
#include <stdint.h>

extern "C" {

void* memcpy(void* dst, const void* src, size_t n) {
  auto* d = static_cast<uint8_t*>(dst);
  const auto* s = static_cast<const uint8_t*>(src);
  for (size_t i = 0; i < n; ++i) {
    d[i] = s[i];
    asm volatile("" ::: "memory");
  }
  return dst;
}

void* memset(void* dst, int value, size_t n) {
  auto* d = static_cast<uint8_t*>(dst);
  const auto v = static_cast<uint8_t>(value);
  for (size_t i = 0; i < n; ++i) {
    d[i] = v;
    asm volatile("" ::: "memory");
  }
  return dst;
}

void* memmove(void* dst, const void* src, size_t n) {
  auto* d = static_cast<uint8_t*>(dst);
  const auto* s = static_cast<const uint8_t*>(src);
  if (reinterpret_cast<uintptr_t>(d) <= reinterpret_cast<uintptr_t>(s)) {
    for (size_t i = 0; i < n; ++i) {
      d[i] = s[i];
      asm volatile("" ::: "memory");
    }
  } else {
    for (size_t i = n; i-- > 0;) {
      d[i] = s[i];
      asm volatile("" ::: "memory");
    }
  }
  return dst;
}

int memcmp(const void* a, const void* b, size_t n) {
  const auto* pa = static_cast<const uint8_t*>(a);
  const auto* pb = static_cast<const uint8_t*>(b);
  for (size_t i = 0; i < n; ++i) {
    if (pa[i] != pb[i]) {
      return static_cast<int>(pa[i]) - static_cast<int>(pb[i]);
    }
  }
  return 0;
}

size_t strlen(const char* s) {
  size_t len = 0;
  while (s[len] != '\0') {
    ++len;
  }
  return len;
}

int strcmp(const char* a, const char* b) {
  while (*a != '\0' && *a == *b) {
    ++a;
    ++b;
  }
  return static_cast<int>(static_cast<unsigned char>(*a)) -
         static_cast<int>(static_cast<unsigned char>(*b));
}

}  // extern "C"
