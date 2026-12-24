#ifndef SHIZUKU_ARCH_X86_64_GDT_HPP_
#define SHIZUKU_ARCH_X86_64_GDT_HPP_

#include <stdint.h>

namespace shizuku::arch::x86_64::gdt {

/* Ordered for 64-bit SYSRET in Stage D:
 * STAR[47:32] = kKernelCs (0x08), STAR[63:48] = kKernelDs (0x10)
 * -> SYSRET SS = (0x10 + 8) | 3 = 0x1B, CS = (0x10 + 16) | 3 = 0x23. */
inline constexpr uint16_t kKernelCs = 0x08;
inline constexpr uint16_t kKernelDs = 0x10;
inline constexpr uint16_t kUserDs = 0x1B;
inline constexpr uint16_t kUserCs = 0x23;
inline constexpr uint16_t kTssSelector = 0x28;

/* 1-based IST indices referenced by IDT gate descriptors. */
inline constexpr uint8_t kIstDoubleFault = 1;
inline constexpr uint8_t kIstNmi = 2;
inline constexpr uint8_t kIstMachineCheck = 3;
inline constexpr uint8_t kIstSyscall = 4;
inline constexpr uint8_t kIstTimer = 5;

inline constexpr uint64_t kIstStackSize = 16384;

struct StackRange {
    uint64_t bottom;
    uint64_t top;
};

void init();
StackRange exception_stack_range();
/* Address of the GDT itself (never user accessible). */
uint64_t supervisor_probe_address();
void set_rsp0(uint64_t rsp0);
uint64_t rsp0();
StackRange ist_stack_range(uint8_t ist_index);

}  // namespace shizuku::arch::x86_64::gdt

#endif  // SHIZUKU_ARCH_X86_64_GDT_HPP_
