#ifndef SHIZUKU_BOARDS_X86_64_QEMU_ISA_DEBUG_EXIT_HPP_
#define SHIZUKU_BOARDS_X86_64_QEMU_ISA_DEBUG_EXIT_HPP_

#include <stdint.h>

#include "arch/x86_64/port_io.hpp"

namespace shizuku::boards::x86_64_qemu {

inline constexpr uint16_t kIsaDebugExitPort = 0x00F4;
/* QEMU isa-debug-exit returns ((code << 1) | 1): 0x10 -> 33, 0x11 -> 35. */
inline constexpr uint8_t kQemuExitSuccessCode = 0x10;
inline constexpr uint8_t kQemuExitFailureCode = 0x11;

[[noreturn]] inline void exit_qemu(uint8_t code) {
    shizuku::arch::x86_64::outb(kIsaDebugExitPort, code);
    for (;;) {
        asm volatile("cli; hlt");
    }
}

}  // namespace shizuku::boards::x86_64_qemu

#endif  // SHIZUKU_BOARDS_X86_64_QEMU_ISA_DEBUG_EXIT_HPP_
