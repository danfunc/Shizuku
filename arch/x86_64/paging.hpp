#ifndef SHIZUKU_ARCH_X86_64_PAGING_HPP_
#define SHIZUKU_ARCH_X86_64_PAGING_HPP_

#include <stdint.h>

#include "arch/x86_64/boot_info.h"

namespace shizuku::arch::x86_64::paging {

enum class CacheMode : uint8_t {
    WriteBack = 0,
    WriteThrough = 1,
    Uncacheable = 2,
};

struct PageAttrs {
    bool readable = true;
    bool writable = false;
    bool executable = false;
    bool user = false;
    CacheMode cache = CacheMode::WriteBack;
};

struct KernelSections {
    uint64_t text_start;
    uint64_t text_end;
    uint64_t rodata_start;
    uint64_t rodata_end;
    uint64_t data_start;
    uint64_t data_end;
    uint64_t bss_start;
    uint64_t bss_end;
    /* Inside bss: descriptor tables and IST/RSP0/boot stacks, kept U=0. */
    uint64_t supervisor_start;
    uint64_t supervisor_end;
};

struct InitResult {
    bool ok;
    bool nx_supported;
    bool smep_enabled;
    bool smap_enabled;
    uint64_t cr3;
    uint64_t mapped_pages;
    uint64_t wx_pages;
};

/* Builds a 4 KiB-granularity identity map, validates W^X (zero W+X pages),
 * enables EFER.NXE, CR0.WP, and SMEP/SMAP if present, then switches CR3. */
InitResult init_identity(const ShizukuX86_64BootInfo* boot_info,
                         const KernelSections& sections,
                         uint64_t lapic_mmio_base);

/* Maps a single 4 KiB page. Rejects unaligned addresses or W+X attributes. */
bool map_page(uint64_t vaddr, uint64_t paddr, PageAttrs attrs);

/* Stage D MPU-region backing primitive: updates attributes (R/W/X/U/Cache)
 * for an existing 4 KiB leaf mapping and executes invlpg. Rejects W+X. */
/* The section addresses init_identity was given. */
const KernelSections& kernel_sections();
/* Changes only the U and W bits of a present 4 KiB leaf. */
bool set_user_access(uint64_t vaddr, bool user, bool writable);
/* Present and not executable: a page that a data window may cover. */
bool data_page(uint64_t vaddr);
/* Present with both cache-disable bits (PWT and PCD). */
bool uncached_page(uint64_t vaddr);
/* Number of leaf pages CPL3 can reach, over the whole page table. */
uint64_t count_user_pages();
bool set_page_attrs(uint64_t vaddr, PageAttrs attrs);

/* Unmaps a single 4 KiB page and executes invlpg. */
bool unmap_page(uint64_t vaddr);

bool is_mapped(uint64_t vaddr);

/* Walks all present PML4->PDPT->PD->PT entries and counts W+X leaf pages
 * (and unexpected PS=1 huge pages). */
uint64_t count_wx_pages(uint64_t* out_total_leaf_pages = nullptr);

uint64_t root_cr3();

}  // namespace shizuku::arch::x86_64::paging

#endif  // SHIZUKU_ARCH_X86_64_PAGING_HPP_
