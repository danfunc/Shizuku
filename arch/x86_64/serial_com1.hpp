#ifndef SHIZUKU_ARCH_X86_64_SERIAL_COM1_HPP_
#define SHIZUKU_ARCH_X86_64_SERIAL_COM1_HPP_

#include <stdint.h>

namespace shizuku::arch::x86_64::com1 {

inline constexpr uint16_t kBasePort = 0x03F8;

void init();
void write_byte(char c);
void write_str(const char* s);
void write_hex64(uint64_t value);
void write_dec64(uint64_t value);

}  // namespace shizuku::arch::x86_64::com1

#endif  // SHIZUKU_ARCH_X86_64_SERIAL_COM1_HPP_
