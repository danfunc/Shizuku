#ifndef SHIZUKU_ARCH_X86_64_BOOT_INFO_H_
#define SHIZUKU_ARCH_X86_64_BOOT_INFO_H_

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SHIZUKU_X86_64_BOOT_INFO_MAGIC UINT64_C(0x53485A4B58363442) /* "SHZKX64B" */
#define SHIZUKU_X86_64_BOOT_INFO_VERSION UINT32_C(1)

/* UEFI Spec EFI_MEMORY_TYPE values relevant to Stage A usable RAM summary. */
#define SHIZUKU_UEFI_BOOT_SERVICES_CODE UINT32_C(3)
#define SHIZUKU_UEFI_BOOT_SERVICES_DATA UINT32_C(4)
#define SHIZUKU_UEFI_CONVENTIONAL_MEMORY UINT32_C(7)

#define SHIZUKU_UEFI_PAGE_SIZE UINT64_C(4096)

/* Matches UEFI Spec EFI_MEMORY_DESCRIPTOR layout (always stride by descriptor_size). */
typedef struct ShizukuUefiMemoryDescriptor {
    uint32_t type;
    uint32_t pad;
    uint64_t physical_start;
    uint64_t virtual_start;
    uint64_t number_of_pages;
    uint64_t attribute;
} ShizukuUefiMemoryDescriptor;

/* Handoff struct passed in %rdi from UEFI loader to ELF kernel entry (SysV ABI). */
typedef struct ShizukuX86_64BootInfo {
    uint64_t magic;
    uint32_t version;
    uint32_t reserved;
    uint64_t memory_map_addr;
    uint64_t memory_map_size;
    uint64_t descriptor_size;
    uint32_t descriptor_version;
    uint32_t acpi_rsdp_revision;
    uint64_t acpi_rsdp_addr;
    uint64_t kernel_phys_base;
    uint64_t kernel_phys_end;
} ShizukuX86_64BootInfo;

#ifdef __cplusplus
static_assert(sizeof(ShizukuUefiMemoryDescriptor) == 40,
              "ShizukuUefiMemoryDescriptor must match EFI_MEMORY_DESCRIPTOR");
static_assert(sizeof(ShizukuX86_64BootInfo) == 72,
              "ShizukuX86_64BootInfo size must remain 72 bytes");
#else
_Static_assert(sizeof(ShizukuUefiMemoryDescriptor) == 40,
               "ShizukuUefiMemoryDescriptor must match EFI_MEMORY_DESCRIPTOR");
_Static_assert(sizeof(ShizukuX86_64BootInfo) == 72,
               "ShizukuX86_64BootInfo size must remain 72 bytes");
#endif

#ifdef __cplusplus
}
#endif

#endif /* SHIZUKU_ARCH_X86_64_BOOT_INFO_H_ */
