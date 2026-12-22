#include "arch/x86_64/paging.hpp"

#include <stdint.h>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/frame_allocator.hpp"

namespace shizuku::arch::x86_64::paging {
namespace {

constexpr uint64_t kPageSize = SHIZUKU_UEFI_PAGE_SIZE;
constexpr uint64_t kPageMask = kPageSize - 1;
constexpr uint64_t kAddrMask = UINT64_C(0x000FFFFFFFFFF000);
constexpr uint64_t kMaxIdentityPhys = UINT64_C(0x100000000);  // 4 GiB

constexpr uint64_t kPtePresent = UINT64_C(1) << 0;
constexpr uint64_t kPteWritable = UINT64_C(1) << 1;
constexpr uint64_t kPteUser = UINT64_C(1) << 2;
constexpr uint64_t kPtePwt = UINT64_C(1) << 3;
constexpr uint64_t kPtePcd = UINT64_C(1) << 4;
constexpr uint64_t kPteHuge = UINT64_C(1) << 7;
constexpr uint64_t kPteNx = UINT64_C(1) << 63;

/* Intermediate tables stay P|W|U with NX=0 so leaf PTEs control R/W/X/U
 * (including Stage D user mappings) without patching upper tables. */
constexpr uint64_t kIntermediateFlags = kPtePresent | kPteWritable | kPteUser;

uint64_t g_pml4_phys = 0;
bool g_cr3_active = false;

uint64_t align_down(uint64_t addr) {
    return addr & ~kPageMask;
}

uint64_t align_up(uint64_t addr) {
    if (addr > UINT64_MAX - kPageMask) {
        return UINT64_MAX & ~kPageMask;
    }
    return (addr + kPageMask) & ~kPageMask;
}

uint64_t* phys_to_table(uint64_t phys) {
    return reinterpret_cast<uint64_t*>(static_cast<uintptr_t>(phys & kAddrMask));
}

bool is_aligned(uint64_t addr) {
    return (addr & kPageMask) == 0;
}

uint64_t build_pte_flags(PageAttrs attrs) {
    uint64_t flags = kPtePresent;
    if (attrs.writable) {
        flags |= kPteWritable;
    }
    if (attrs.user) {
        flags |= kPteUser;
    }
    if (!attrs.executable) {
        flags |= kPteNx;
    }
    if (attrs.cache == CacheMode::WriteThrough) {
        flags |= kPtePwt;
    } else if (attrs.cache == CacheMode::Uncacheable) {
        flags |= (kPtePwt | kPtePcd);
    }
    return flags;
}

[[gnu::section(".bss.supervisor")]] KernelSections g_sections{};

uint64_t* walk_to_pte(uint64_t vaddr, bool create) {
    if (g_pml4_phys == 0) {
        return nullptr;
    }
    const uint64_t indices[3] = {
        (vaddr >> 39) & 0x1FFU,
        (vaddr >> 30) & 0x1FFU,
        (vaddr >> 21) & 0x1FFU,
    };
    uint64_t* table = phys_to_table(g_pml4_phys);
    for (int level = 0; level < 3; ++level) {
        uint64_t& entry = table[indices[level]];
        if ((entry & kPtePresent) == 0) {
            if (!create) {
                return nullptr;
            }
            const uint64_t next_phys = frames::alloc_frame();
            if (next_phys == 0) {
                return nullptr;
            }
            entry = (next_phys & kAddrMask) | kIntermediateFlags;
        } else if ((entry & kPteHuge) != 0) {
            return nullptr;
        }
        table = phys_to_table(entry);
    }
    return &table[(vaddr >> 12) & 0x1FFU];
}

bool map_range_identity(uint64_t start, uint64_t end, PageAttrs attrs, bool skip_zero) {
    const uint64_t a_start = align_down(start);
    const uint64_t a_end = align_up(end);
    for (uint64_t addr = a_start; addr < a_end; addr += kPageSize) {
        if (skip_zero && addr == 0) {
            continue;
        }
        if (!map_page(addr, addr, attrs)) {
            return false;
        }
    }
    return true;
}

bool should_identity_map_efi_type(uint32_t type) {
    /* Map UEFI RAM/firmware/ACPI/runtime/loader regions below 4 GiB.
     * Types: 1=LoaderCode, 2=LoaderData, 3=BSCode, 4=BSData, 5=RTCode,
     *        6=RTData, 7=Conventional, 9=ACPIReclaim, 10=ACPINVS. */
    return (type >= 1 && type <= 7) || type == 9 || type == 10;
}

bool apply_section_attrs(uint64_t start, uint64_t end, PageAttrs attrs) {
    if (start >= end) {
        return true;
    }
    if (!is_aligned(start) || !is_aligned(end)) {
        return false;
    }
    for (uint64_t addr = start; addr < end; addr += kPageSize) {
        if (!map_page(addr, addr, attrs)) {
            return false;
        }
    }
    return true;
}

}  // namespace

bool map_page(uint64_t vaddr, uint64_t paddr, PageAttrs attrs) {
    if (!is_aligned(vaddr) || !is_aligned(paddr)) {
        return false;
    }
    if (attrs.writable && attrs.executable) {
        return false;
    }
    uint64_t* pte = walk_to_pte(vaddr, true);
    if (pte == nullptr) {
        return false;
    }
    *pte = (paddr & kAddrMask) | build_pte_flags(attrs);
    if (g_cr3_active) {
        cpu::invlpg(vaddr);
    }
    return true;
}

const KernelSections& kernel_sections() {
    return g_sections;
}

bool set_user_access(uint64_t vaddr, bool user, bool writable) {
    uint64_t* pte = walk_to_pte(vaddr, false);
    if (pte == nullptr || (*pte & kPtePresent) == 0) {
        return false;
    }
    uint64_t value = *pte & ~(kPteUser | kPteWritable);
    value |= (user ? kPteUser : 0) | (writable ? kPteWritable : 0);
    *pte = value;
    cpu::invlpg(vaddr);
    return true;
}

bool data_page(uint64_t vaddr) {
    const uint64_t* pte = walk_to_pte(vaddr, false);
    return pte != nullptr && (*pte & (kPtePresent | kPteNx)) == (kPtePresent | kPteNx);
}

bool uncached_page(uint64_t vaddr) {
    const uint64_t* pte = walk_to_pte(vaddr, false);
    constexpr uint64_t kBits = kPtePresent | kPtePwt | kPtePcd;
    return pte != nullptr && (*pte & kBits) == kBits;
}

namespace {

/* level 4 = PML4. Intermediate tables carry U, so the leaf decides. */
uint64_t count_user_leaves(uint64_t table_phys, unsigned level) {
    const uint64_t* table = reinterpret_cast<const uint64_t*>(table_phys);
    uint64_t count = 0;
    for (unsigned i = 0; i < 512; ++i) {
        const uint64_t entry = table[i];
        if ((entry & kPtePresent) == 0) {
            continue;
        }
        if (level == 1) {
            count += (entry & kPteUser) != 0 ? 1 : 0;
        } else {
            count += count_user_leaves(entry & kAddrMask, level - 1);
        }
    }
    return count;
}

}  // namespace

uint64_t count_user_pages() {
    return count_user_leaves(cpu::read_cr3() & kAddrMask, 4);
}

bool set_page_attrs(uint64_t vaddr, PageAttrs attrs) {
    if (!is_aligned(vaddr)) {
        return false;
    }
    if (attrs.writable && attrs.executable) {
        return false;
    }
    uint64_t* pte = walk_to_pte(vaddr, false);
    if (pte == nullptr || (*pte & kPtePresent) == 0) {
        return false;
    }
    const uint64_t paddr = *pte & kAddrMask;
    *pte = paddr | build_pte_flags(attrs);
    if (g_cr3_active) {
        cpu::invlpg(vaddr);
    }
    return true;
}

bool unmap_page(uint64_t vaddr) {
    if (!is_aligned(vaddr)) {
        return false;
    }
    uint64_t* pte = walk_to_pte(vaddr, false);
    if (pte == nullptr) {
        return true;
    }
    *pte = 0;
    if (g_cr3_active) {
        cpu::invlpg(vaddr);
    }
    return true;
}

bool is_mapped(uint64_t vaddr) {
    uint64_t* pte = walk_to_pte(align_down(vaddr), false);
    return pte != nullptr && (*pte & kPtePresent) != 0;
}

uint64_t count_wx_pages(uint64_t* out_total_leaf_pages) {
    uint64_t total_leaves = 0;
    uint64_t wx_violations = 0;
    if (g_pml4_phys == 0) {
        if (out_total_leaf_pages != nullptr) {
            *out_total_leaf_pages = 0;
        }
        return 0;
    }

    const uint64_t* pml4 = phys_to_table(g_pml4_phys);
    for (uint32_t i4 = 0; i4 < 512; ++i4) {
        const uint64_t e4 = pml4[i4];
        if ((e4 & kPtePresent) == 0) {
            continue;
        }
        const uint64_t* pdpt = phys_to_table(e4);
        for (uint32_t i3 = 0; i3 < 512; ++i3) {
            const uint64_t e3 = pdpt[i3];
            if ((e3 & kPtePresent) == 0) {
                continue;
            }
            if ((e3 & kPteHuge) != 0) {
                ++total_leaves;
                ++wx_violations;  // Unexpected 1 GiB huge page violates 4 KiB policy.
                continue;
            }
            const uint64_t* pd = phys_to_table(e3);
            for (uint32_t i2 = 0; i2 < 512; ++i2) {
                const uint64_t e2 = pd[i2];
                if ((e2 & kPtePresent) == 0) {
                    continue;
                }
                if ((e2 & kPteHuge) != 0) {
                    ++total_leaves;
                    ++wx_violations;  // Unexpected 2 MiB huge page violates 4 KiB policy.
                    continue;
                }
                const uint64_t* pt = phys_to_table(e2);
                for (uint32_t i1 = 0; i1 < 512; ++i1) {
                    const uint64_t e1 = pt[i1];
                    if ((e1 & kPtePresent) == 0) {
                        continue;
                    }
                    ++total_leaves;
                    if ((e1 & kPteWritable) != 0 && (e1 & kPteNx) == 0) {
                        ++wx_violations;
                    }
                }
            }
        }
    }

    if (out_total_leaf_pages != nullptr) {
        *out_total_leaf_pages = total_leaves;
    }
    return wx_violations;
}

uint64_t root_cr3() {
    return g_pml4_phys;
}

InitResult init_identity(const ShizukuX86_64BootInfo* boot_info,
                         const KernelSections& sections,
                         uint64_t lapic_mmio_base) {
    InitResult result{};
    g_sections = sections;

    const cpu::CpuidResult ext = cpu::cpuid(0x80000000U);
    if (ext.eax >= 0x80000001U) {
        const cpu::CpuidResult ext1 = cpu::cpuid(0x80000001U);
        result.nx_supported = (ext1.edx & (1U << 20)) != 0;
    }
    if (!result.nx_supported) {
        return result;
    }

    g_cr3_active = false;
    g_pml4_phys = frames::alloc_frame();
    if (g_pml4_phys == 0) {
        return result;
    }

    const PageAttrs rw_nx_wb{
        .readable = true,
        .writable = true,
        .executable = false,
        .user = false,
        .cache = CacheMode::WriteBack,
    };
    const PageAttrs rx_wb{
        .readable = true,
        .writable = false,
        .executable = true,
        .user = false,
        .cache = CacheMode::WriteBack,
    };
    const PageAttrs ro_nx_wb{
        .readable = true,
        .writable = false,
        .executable = false,
        .user = false,
        .cache = CacheMode::WriteBack,
    };
    const PageAttrs rw_nx_uc{
        .readable = true,
        .writable = true,
        .executable = false,
        .user = false,
        .cache = CacheMode::Uncacheable,
    };

    const uint8_t* mmap_base =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(boot_info->memory_map_addr));
    for (uint64_t offset = 0;
         offset + boot_info->descriptor_size <= boot_info->memory_map_size;
         offset += boot_info->descriptor_size) {
        const auto* desc =
            reinterpret_cast<const ShizukuUefiMemoryDescriptor*>(mmap_base + offset);
        if (!should_identity_map_efi_type(desc->type) || desc->number_of_pages == 0) {
            continue;
        }
        const uint64_t start = desc->physical_start;
        if (start >= kMaxIdentityPhys) {
            continue;
        }
        const uint64_t len = desc->number_of_pages * kPageSize;
        const uint64_t end = (len > kMaxIdentityPhys - start) ? kMaxIdentityPhys : (start + len);
        if (!map_range_identity(start, end, rw_nx_wb, true)) {
            return result;
        }
    }

    /* Guarantee boot_info, memory map, and ACPI RSDP are mapped RW+NX. */
    const uint64_t bi_addr = reinterpret_cast<uint64_t>(boot_info);
    if (!map_range_identity(bi_addr, bi_addr + sizeof(ShizukuX86_64BootInfo), rw_nx_wb, true) ||
        !map_range_identity(boot_info->memory_map_addr,
                            boot_info->memory_map_addr + boot_info->memory_map_size,
                            rw_nx_wb,
                            true)) {
        return result;
    }
    if (boot_info->acpi_rsdp_addr != 0 &&
        !map_range_identity(boot_info->acpi_rsdp_addr,
                            boot_info->acpi_rsdp_addr + kPageSize,
                            rw_nx_wb,
                            true)) {
        return result;
    }

    /* Only shared code and constants are always open to CPL3. Data is opened per
     * object at the trap exit (protection.cpp). */
    PageAttrs user_text = rx_wb, user_rodata = ro_nx_wb;
    user_text.user = user_rodata.user = true;

    /* Apply strict W^X attributes to kernel sections. */
    if (!apply_section_attrs(sections.text_start, sections.text_end, user_text) ||
        !apply_section_attrs(sections.rodata_start, sections.rodata_end, user_rodata) ||
        !apply_section_attrs(sections.data_start, sections.data_end, rw_nx_wb) ||
        !apply_section_attrs(sections.bss_start, sections.bss_end, rw_nx_wb)) {
        return result;
    }

    /* Map LAPIC MMIO page uncacheable RW+NX. */
    if (lapic_mmio_base != 0) {
        if (!map_page(align_down(lapic_mmio_base), align_down(lapic_mmio_base), rw_nx_uc)) {
            return result;
        }
    }

    /* Explicitly leave physical/virtual page 0 unmapped. */
    if (!unmap_page(0)) {
        return result;
    }

    result.wx_pages = count_wx_pages(&result.mapped_pages);
    result.cr3 = g_pml4_phys;
    if (result.wx_pages != 0 || result.mapped_pages == 0) {
        return result;
    }

    /* Enable EFER.NXE BEFORE loading CR3 containing NX=1 PTEs. */
    cpu::write_cr0(cpu::read_cr0() | cpu::kCr0Wp);
    cpu::wrmsr(cpu::kMsrIa32Efer, cpu::rdmsr(cpu::kMsrIa32Efer) | cpu::kEferNxe);

    /* Stage C/D policy (stage-c-map.md §4.6): keep WP=1 and NXE=1, but clear
     * SMEP/SMAP so ring0 and future ring3 share code and kernel writes call records. */
    uint64_t cr4 = cpu::read_cr4();
    cr4 &= ~(cpu::kCr4Smep | cpu::kCr4Smap);
    cpu::write_cr4(cr4);
    result.smep_enabled = false;
    result.smap_enabled = false;

    cpu::write_cr3(g_pml4_phys);
    g_cr3_active = true;
    result.ok = true;
    return result;
}

}  // namespace shizuku::arch::x86_64::paging
