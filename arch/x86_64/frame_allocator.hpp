#ifndef SHIZUKU_ARCH_X86_64_FRAME_ALLOCATOR_HPP_
#define SHIZUKU_ARCH_X86_64_FRAME_ALLOCATOR_HPP_

#include <stdint.h>

#include "arch/x86_64/boot_info.h"

namespace shizuku::arch::x86_64::frames {

struct Range {
    uint64_t base;
    uint64_t end;
};

/* Initializes physical 4 KiB frame allocator from UEFI ConventionalMemory (< 4 GiB),
 * excluding [0, 1 MiB), kernel_phys, boot_info, memory map, ACPI RSDP, and current stack. */
bool init(const ShizukuX86_64BootInfo* boot_info, uint64_t current_rsp);

/* Allocates one zeroed 4 KiB-aligned physical frame, or returns 0 on OOM. */
uint64_t alloc_frame();

/* Returns a 4 KiB-aligned frame to the bounded free cache. */
void free_frame(uint64_t phys_addr);

uint64_t free_count();
uint64_t allocated_count();

}  // namespace shizuku::arch::x86_64::frames

#endif  // SHIZUKU_ARCH_X86_64_FRAME_ALLOCATOR_HPP_
