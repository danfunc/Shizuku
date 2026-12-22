#include "arch/x86_64/frame_allocator.hpp"

#include <stdint.h>

namespace shizuku::arch::x86_64::frames {
namespace {

constexpr uint64_t kPageSize = SHIZUKU_UEFI_PAGE_SIZE;
constexpr uint64_t kPageMask = kPageSize - 1;
constexpr uint64_t kFirstMeg = UINT64_C(0x00100000);
constexpr uint64_t kMaxIdentityPhys = UINT64_C(0x100000000);  // 4 GiB
constexpr uint32_t kMaxRanges = 256;
constexpr uint32_t kFreeCacheCap = 128;

Range g_ranges[kMaxRanges];
uint32_t g_range_count = 0;
uint64_t g_free_cache[kFreeCacheCap];
uint32_t g_free_cache_len = 0;
uint64_t g_allocated_count = 0;

uint64_t align_down(uint64_t addr) {
    return addr & ~kPageMask;
}

uint64_t align_up(uint64_t addr) {
    if (addr > UINT64_MAX - kPageMask) {
        return UINT64_MAX & ~kPageMask;
    }
    return (addr + kPageMask) & ~kPageMask;
}

void zero_page(uint64_t phys_addr) {
    volatile uint64_t* ptr = reinterpret_cast<volatile uint64_t*>(phys_addr);
    for (uint64_t i = 0; i < (kPageSize / sizeof(uint64_t)); ++i) {
        ptr[i] = 0;
    }
}

void add_range(uint64_t base, uint64_t end) {
    if (base >= end || g_range_count >= kMaxRanges) {
        return;
    }
    g_ranges[g_range_count++] = {base, end};
}

void remove_at(uint32_t idx) {
    for (uint32_t j = idx; j + 1 < g_range_count; ++j) {
        g_ranges[j] = g_ranges[j + 1];
    }
    --g_range_count;
}

void exclude_range(uint64_t exc_base, uint64_t exc_end) {
    if (exc_base >= exc_end) {
        return;
    }
    uint32_t i = 0;
    while (i < g_range_count) {
        Range& r = g_ranges[i];
        if (exc_end <= r.base || exc_base >= r.end) {
            ++i;
            continue;
        }
        const uint64_t orig_base = r.base;
        const uint64_t orig_end = r.end;
        if (exc_base <= orig_base && exc_end >= orig_end) {
            remove_at(i);
            continue;
        }
        if (exc_base <= orig_base) {
            r.base = exc_end;
            ++i;
            continue;
        }
        if (exc_end >= orig_end) {
            r.end = exc_base;
            ++i;
            continue;
        }
        /* Split in the middle. */
        r.end = exc_base;
        if (g_range_count < kMaxRanges) {
            add_range(exc_end, orig_end);
        }
        ++i;
    }
}

}  // namespace

bool init(const ShizukuX86_64BootInfo* boot_info, uint64_t current_rsp) {
    g_range_count = 0;
    g_free_cache_len = 0;
    g_allocated_count = 0;

    if (boot_info == nullptr ||
        boot_info->memory_map_addr == 0 ||
        boot_info->descriptor_size < sizeof(ShizukuUefiMemoryDescriptor) ||
        boot_info->memory_map_size < boot_info->descriptor_size) {
        return false;
    }

    const uint8_t* mmap_base =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(boot_info->memory_map_addr));
    for (uint64_t offset = 0;
         offset + boot_info->descriptor_size <= boot_info->memory_map_size;
         offset += boot_info->descriptor_size) {
        const auto* desc =
            reinterpret_cast<const ShizukuUefiMemoryDescriptor*>(mmap_base + offset);
        if (desc->type != SHIZUKU_UEFI_CONVENTIONAL_MEMORY || desc->number_of_pages == 0) {
            continue;
        }
        const uint64_t start = desc->physical_start;
        if (start >= kMaxIdentityPhys) {
            continue;
        }
        const uint64_t byte_len = desc->number_of_pages * kPageSize;
        uint64_t end = (byte_len > kMaxIdentityPhys - start) ? kMaxIdentityPhys : (start + byte_len);
        const uint64_t aligned_start = align_up(start);
        const uint64_t aligned_end = align_down(end);
        add_range(aligned_start, aligned_end);
    }

    /* Exclude first 1 MiB. */
    exclude_range(0, kFirstMeg);

    /* Exclude kernel image (includes .text, .rodata, .data, .bss, boot & IST stacks). */
    exclude_range(align_down(boot_info->kernel_phys_base),
                  align_up(boot_info->kernel_phys_end));

    /* Exclude boot_info structure itself. */
    const uint64_t bi_addr = reinterpret_cast<uint64_t>(boot_info);
    exclude_range(align_down(bi_addr), align_up(bi_addr + sizeof(ShizukuX86_64BootInfo)));

    /* Exclude UEFI memory map buffer. */
    exclude_range(align_down(boot_info->memory_map_addr),
                  align_up(boot_info->memory_map_addr + boot_info->memory_map_size));

    /* Exclude ACPI RSDP page defensively. */
    if (boot_info->acpi_rsdp_addr != 0) {
        exclude_range(align_down(boot_info->acpi_rsdp_addr),
                      align_up(boot_info->acpi_rsdp_addr + kPageSize));
    }

    /* Exclude defensive window around current RSP. */
    const uint64_t stack_low = (current_rsp > 16384) ? (current_rsp - 16384) : 0;
    exclude_range(align_down(stack_low), align_up(current_rsp + kPageSize));

    return free_count() > 0;
}

uint64_t alloc_frame() {
    uint64_t phys = 0;
    if (g_free_cache_len > 0) {
        phys = g_free_cache[--g_free_cache_len];
    } else if (g_range_count > 0) {
        Range& r = g_ranges[0];
        phys = r.base;
        r.base += kPageSize;
        if (r.base >= r.end) {
            remove_at(0);
        }
    } else {
        return 0;
    }

    zero_page(phys);
    ++g_allocated_count;
    return phys;
}

void free_frame(uint64_t phys_addr) {
    if ((phys_addr & kPageMask) != 0 || phys_addr < kFirstMeg) {
        return;
    }
    if (g_free_cache_len < kFreeCacheCap) {
        g_free_cache[g_free_cache_len++] = phys_addr;
    } else {
        add_range(phys_addr, phys_addr + kPageSize);
    }
}

uint64_t free_count() {
    uint64_t total = g_free_cache_len;
    for (uint32_t i = 0; i < g_range_count; ++i) {
        total += (g_ranges[i].end - g_ranges[i].base) / kPageSize;
    }
    return total;
}

uint64_t allocated_count() {
    return g_allocated_count;
}

}  // namespace shizuku::arch::x86_64::frames
