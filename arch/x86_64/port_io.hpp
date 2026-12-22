#ifndef SHIZUKU_ARCH_X86_64_PORT_IO_HPP_
#define SHIZUKU_ARCH_X86_64_PORT_IO_HPP_

#include <stdint.h>

namespace shizuku::arch::x86_64 {

inline uint8_t inb(uint16_t port) {
    uint8_t value = 0;
    asm volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

inline void outb(uint16_t port, uint8_t value) {
    asm volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

inline void outl(uint16_t port, uint32_t value) {
    asm volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

}  // namespace shizuku::arch::x86_64

#endif  // SHIZUKU_ARCH_X86_64_PORT_IO_HPP_
