#include <Uefi.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/SimpleFileSystem.h>
#include <Guid/FileInfo.h>
#include <Guid/Acpi.h>

#include "arch/x86_64/boot_info.h"

/* Freestanding memory primitives so -nodefaultlib never misses memcpy/memset. */
void *memcpy(void *dst, const void *src, UINTN n) {
    volatile UINT8 *d = (volatile UINT8 *)dst;
    const UINT8 *s = (const UINT8 *)src;
    for (UINTN i = 0; i < n; ++i) {
        d[i] = s[i];
    }
    return dst;
}

void *memset(void *dst, int c, UINTN n) {
    volatile UINT8 *d = (volatile UINT8 *)dst;
    UINT8 v = (UINT8)c;
    for (UINTN i = 0; i < n; ++i) {
        d[i] = v;
    }
    return dst;
}

typedef struct {
    UINT8  e_ident[16];
    UINT16 e_type;
    UINT16 e_machine;
    UINT32 e_version;
    UINT64 e_entry;
    UINT64 e_phoff;
    UINT64 e_shoff;
    UINT32 e_flags;
    UINT16 e_ehsize;
    UINT16 e_phentsize;
    UINT16 e_phnum;
    UINT16 e_shentsize;
    UINT16 e_shnum;
    UINT16 e_shstrndx;
} Elf64_Ehdr;

typedef struct {
    UINT32 p_type;
    UINT32 p_flags;
    UINT64 p_offset;
    UINT64 p_vaddr;
    UINT64 p_paddr;
    UINT64 p_filesz;
    UINT64 p_memsz;
    UINT64 p_align;
} Elf64_Phdr;

#define ELF_CLASS_64  2
#define ELF_DATA_LSB  1
#define ELF_TYPE_EXEC 2
#define ELF_MACH_X64  62
#define ELF_PT_LOAD   1

static EFI_GUID kLoadedImageProtocolGuid = EFI_LOADED_IMAGE_PROTOCOL_GUID;
static EFI_GUID kSimpleFileSystemProtocolGuid = EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID;
static EFI_GUID kFileInfoGuid = EFI_FILE_INFO_ID;
static EFI_GUID kAcpi20TableGuid = EFI_ACPI_20_TABLE_GUID;
static EFI_GUID kAcpi10TableGuid = ACPI_TABLE_GUID;

static BOOLEAN GuidsEqual(const EFI_GUID *a, const EFI_GUID *b) {
    if (a->Data1 != b->Data1 || a->Data2 != b->Data2 || a->Data3 != b->Data3) {
        return FALSE;
    }
    for (UINTN i = 0; i < 8; ++i) {
        if (a->Data4[i] != b->Data4[i]) {
            return FALSE;
        }
    }
    return TRUE;
}

static void PrintStr(EFI_SYSTEM_TABLE *st, CONST CHAR16 *msg) {
    if (st != NULL && st->ConOut != NULL && msg != NULL) {
        st->ConOut->OutputString(st->ConOut, (CHAR16 *)msg);
    }
}

static void PrintError(EFI_SYSTEM_TABLE *st, CONST CHAR16 *msg) {
    PrintStr(st, L"SHIZUKU_LOADER_ERROR: ");
    PrintStr(st, msg);
    PrintStr(st, L"\r\n");
}

static UINT64 AlignDownPage(UINT64 addr) {
    return addr & ~(SHIZUKU_UEFI_PAGE_SIZE - 1);
}

static UINT64 AlignUpPage(UINT64 addr) {
    return (addr + SHIZUKU_UEFI_PAGE_SIZE - 1) & ~(SHIZUKU_UEFI_PAGE_SIZE - 1);
}

static EFI_STATUS ReadKernelFile(EFI_HANDLE image_handle,
                                 EFI_SYSTEM_TABLE *st,
                                 UINT8 **out_buf,
                                 UINTN *out_size) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = NULL;
    EFI_STATUS status = bs->HandleProtocol(
        image_handle, &kLoadedImageProtocolGuid, (VOID **)&loaded_image);
    if (EFI_ERROR(status) || loaded_image == NULL) {
        PrintError(st, L"HandleProtocol(LoadedImage) failed");
        return EFI_ERROR(status) ? status : EFI_LOAD_ERROR;
    }

    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    status = bs->HandleProtocol(
        loaded_image->DeviceHandle, &kSimpleFileSystemProtocolGuid, (VOID **)&fs);
    if (EFI_ERROR(status) || fs == NULL) {
        PrintError(st, L"HandleProtocol(SimpleFileSystem) failed");
        return EFI_ERROR(status) ? status : EFI_LOAD_ERROR;
    }

    EFI_FILE_PROTOCOL *root = NULL;
    status = fs->OpenVolume(fs, &root);
    if (EFI_ERROR(status) || root == NULL) {
        PrintError(st, L"OpenVolume failed");
        return EFI_ERROR(status) ? status : EFI_LOAD_ERROR;
    }

    EFI_FILE_PROTOCOL *file = NULL;
    status = root->Open(root, &file, L"\\kernel.elf", EFI_FILE_MODE_READ, 0);
    if (EFI_ERROR(status) || file == NULL) {
        PrintError(st, L"failed to open \\kernel.elf");
        root->Close(root);
        return EFI_ERROR(status) ? status : EFI_NOT_FOUND;
    }

    UINT8 info_stack[256];
    UINTN info_size = sizeof(info_stack);
    EFI_FILE_INFO *file_info = (EFI_FILE_INFO *)info_stack;
    BOOLEAN info_allocated = FALSE;
    status = file->GetInfo(file, &kFileInfoGuid, &info_size, file_info);
    if (status == EFI_BUFFER_TOO_SMALL) {
        status = bs->AllocatePool(EfiLoaderData, info_size, (VOID **)&file_info);
        if (EFI_ERROR(status)) {
            PrintError(st, L"AllocatePool(EFI_FILE_INFO) failed");
            file->Close(file);
            root->Close(root);
            return status;
        }
        info_allocated = TRUE;
        status = file->GetInfo(file, &kFileInfoGuid, &info_size, file_info);
    }
    if (EFI_ERROR(status)) {
        PrintError(st, L"GetInfo(\\kernel.elf) failed");
        if (info_allocated) {
            bs->FreePool(file_info);
        }
        file->Close(file);
        root->Close(root);
        return status;
    }

    UINTN file_size = (UINTN)file_info->FileSize;
    if (info_allocated) {
        bs->FreePool(file_info);
    }
    if (file_size < sizeof(Elf64_Ehdr)) {
        PrintError(st, L"\\kernel.elf smaller than ELF64 header");
        file->Close(file);
        root->Close(root);
        return EFI_LOAD_ERROR;
    }

    UINT8 *buf = NULL;
    status = bs->AllocatePool(EfiLoaderData, file_size, (VOID **)&buf);
    if (EFI_ERROR(status) || buf == NULL) {
        PrintError(st, L"AllocatePool(kernel.elf) failed");
        file->Close(file);
        root->Close(root);
        return EFI_ERROR(status) ? status : EFI_OUT_OF_RESOURCES;
    }

    UINTN total_read = 0;
    while (total_read < file_size) {
        UINTN chunk = file_size - total_read;
        status = file->Read(file, &chunk, buf + total_read);
        if (EFI_ERROR(status) || chunk == 0) {
            PrintError(st, L"Read(\\kernel.elf) failed");
            bs->FreePool(buf);
            file->Close(file);
            root->Close(root);
            return EFI_ERROR(status) ? status : EFI_LOAD_ERROR;
        }
        total_read += chunk;
    }

    file->Close(file);
    root->Close(root);
    *out_buf = buf;
    *out_size = file_size;
    return EFI_SUCCESS;
}

static EFI_STATUS LoadElfSegments(EFI_SYSTEM_TABLE *st,
                                  const UINT8 *file_buf,
                                  UINTN file_size,
                                  UINT64 *out_entry,
                                  UINT64 *out_phys_base,
                                  UINT64 *out_phys_end) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    if (file_size < sizeof(Elf64_Ehdr)) {
        PrintError(st, L"ELF buffer too small");
        return EFI_LOAD_ERROR;
    }

    const Elf64_Ehdr *ehdr = (const Elf64_Ehdr *)file_buf;
    if (ehdr->e_ident[0] != 0x7F || ehdr->e_ident[1] != 'E' ||
        ehdr->e_ident[2] != 'L' || ehdr->e_ident[3] != 'F') {
        PrintError(st, L"invalid ELF magic");
        return EFI_LOAD_ERROR;
    }
    if (ehdr->e_ident[4] != ELF_CLASS_64 || ehdr->e_ident[5] != ELF_DATA_LSB ||
        ehdr->e_type != ELF_TYPE_EXEC || ehdr->e_machine != ELF_MACH_X64) {
        PrintError(st, L"unsupported ELF class/endian/type/machine");
        return EFI_LOAD_ERROR;
    }
    if (ehdr->e_phnum == 0 || ehdr->e_phentsize < sizeof(Elf64_Phdr)) {
        PrintError(st, L"invalid ELF program header table");
        return EFI_LOAD_ERROR;
    }
    if (ehdr->e_phoff > file_size ||
        (UINT64)ehdr->e_phnum * ehdr->e_phentsize > file_size - ehdr->e_phoff) {
        PrintError(st, L"ELF program headers out of bounds");
        return EFI_LOAD_ERROR;
    }

    BOOLEAN found_load = FALSE;
    UINT64 min_paddr = 0;
    UINT64 max_paddr = 0;

    for (UINT16 i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(
            file_buf + ehdr->e_phoff + (UINTN)i * ehdr->e_phentsize);
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0) {
            continue;
        }
        if (ph->p_memsz < ph->p_filesz) {
            PrintError(st, L"ELF segment p_memsz < p_filesz");
            return EFI_LOAD_ERROR;
        }
        if (ph->p_offset > file_size || ph->p_filesz > file_size - ph->p_offset) {
            PrintError(st, L"ELF segment extends past file end");
            return EFI_LOAD_ERROR;
        }
        if (ph->p_paddr > UINT64_MAX - ph->p_memsz) {
            PrintError(st, L"ELF segment address overflow");
            return EFI_LOAD_ERROR;
        }
        UINT64 seg_start = ph->p_paddr;
        UINT64 seg_end = ph->p_paddr + ph->p_memsz;
        if (!found_load) {
            min_paddr = seg_start;
            max_paddr = seg_end;
            found_load = TRUE;
        } else {
            if (seg_start < min_paddr) {
                min_paddr = seg_start;
            }
            if (seg_end > max_paddr) {
                max_paddr = seg_end;
            }
        }
    }

    if (!found_load) {
        PrintError(st, L"no PT_LOAD segments in kernel.elf");
        return EFI_LOAD_ERROR;
    }

    UINT64 alloc_base = AlignDownPage(min_paddr);
    UINT64 alloc_end = AlignUpPage(max_paddr);
    if (ehdr->e_entry < alloc_base || ehdr->e_entry >= alloc_end) {
        PrintError(st, L"ELF entry outside loaded PT_LOAD range");
        return EFI_LOAD_ERROR;
    }

    UINTN num_pages = (UINTN)((alloc_end - alloc_base) / SHIZUKU_UEFI_PAGE_SIZE);
    EFI_PHYSICAL_ADDRESS alloc_addr = alloc_base;
    EFI_STATUS status = bs->AllocatePages(
        AllocateAddress, EfiLoaderData, num_pages, &alloc_addr);
    if (EFI_ERROR(status)) {
        PrintError(st, L"AllocatePages(AllocateAddress) for kernel failed");
        return status;
    }

    /* Zero entire allocated span (covers all BSS and inter-segment gaps). */
    memset((VOID *)(UINTN)alloc_base, 0, (UINTN)(alloc_end - alloc_base));

    for (UINT16 i = 0; i < ehdr->e_phnum; ++i) {
        const Elf64_Phdr *ph = (const Elf64_Phdr *)(
            file_buf + ehdr->e_phoff + (UINTN)i * ehdr->e_phentsize);
        if (ph->p_type != ELF_PT_LOAD || ph->p_memsz == 0) {
            continue;
        }
        if (ph->p_filesz > 0) {
            memcpy((VOID *)(UINTN)ph->p_paddr,
                   file_buf + ph->p_offset,
                   (UINTN)ph->p_filesz);
        }
        if (ph->p_memsz > ph->p_filesz) {
            memset((VOID *)(UINTN)(ph->p_paddr + ph->p_filesz),
                   0,
                   (UINTN)(ph->p_memsz - ph->p_filesz));
        }
    }

    *out_entry = ehdr->e_entry;
    *out_phys_base = alloc_base;
    *out_phys_end = alloc_end;
    return EFI_SUCCESS;
}

static void FindAcpiRsdp(EFI_SYSTEM_TABLE *st,
                         UINT64 *out_addr,
                         UINT32 *out_revision) {
    *out_addr = 0;
    *out_revision = 0;
    for (UINTN i = 0; i < st->NumberOfTableEntries; ++i) {
        EFI_CONFIGURATION_TABLE *entry = &st->ConfigurationTable[i];
        if (GuidsEqual(&entry->VendorGuid, &kAcpi20TableGuid)) {
            *out_addr = (UINT64)(UINTN)entry->VendorTable;
            *out_revision = 2;
            return;
        }
        if (GuidsEqual(&entry->VendorGuid, &kAcpi10TableGuid) && *out_addr == 0) {
            *out_addr = (UINT64)(UINTN)entry->VendorTable;
            *out_revision = 1;
        }
    }
}

static __attribute__((noreturn)) void JumpToKernelSysV(
    UINT64 entry_addr,
    const ShizukuX86_64BootInfo *boot_info) {
    __asm__ volatile(
        "cli\n\t"
        "cld\n\t"
        "jmp *%[entry]\n\t"
        :
        : "D"(boot_info), [entry] "r"(entry_addr)
        : "memory");
    __builtin_unreachable();
}

EFI_STATUS EFIAPI EfiMain(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable) {
    EFI_BOOT_SERVICES *bs = SystemTable->BootServices;
    PrintStr(SystemTable, L"SHIZUKU UEFI loader starting\r\n");

    UINT8 *file_buf = NULL;
    UINTN file_size = 0;
    EFI_STATUS status = ReadKernelFile(ImageHandle, SystemTable, &file_buf, &file_size);
    if (EFI_ERROR(status)) {
        return status;
    }

    UINT64 entry_addr = 0;
    UINT64 kernel_phys_base = 0;
    UINT64 kernel_phys_end = 0;
    status = LoadElfSegments(SystemTable,
                             file_buf,
                             file_size,
                             &entry_addr,
                             &kernel_phys_base,
                             &kernel_phys_end);
    bs->FreePool(file_buf);
    if (EFI_ERROR(status)) {
        return status;
    }

    UINT64 rsdp_addr = 0;
    UINT32 rsdp_rev = 0;
    FindAcpiRsdp(SystemTable, &rsdp_addr, &rsdp_rev);

    EFI_PHYSICAL_ADDRESS boot_info_phys = 0;
    status = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, 1, &boot_info_phys);
    if (EFI_ERROR(status)) {
        PrintError(SystemTable, L"AllocatePages(boot_info) failed");
        return status;
    }

    ShizukuX86_64BootInfo *boot_info = (ShizukuX86_64BootInfo *)(UINTN)boot_info_phys;
    memset(boot_info, 0, sizeof(*boot_info));
    boot_info->magic = SHIZUKU_X86_64_BOOT_INFO_MAGIC;
    boot_info->version = SHIZUKU_X86_64_BOOT_INFO_VERSION;
    boot_info->acpi_rsdp_revision = rsdp_rev;
    boot_info->acpi_rsdp_addr = rsdp_addr;
    boot_info->kernel_phys_base = kernel_phys_base;
    boot_info->kernel_phys_end = kernel_phys_end;

    UINTN map_size = 0;
    UINTN map_key = 0;
    UINTN desc_size = 0;
    UINT32 desc_ver = 0;
    status = bs->GetMemoryMap(&map_size, NULL, &map_key, &desc_size, &desc_ver);
    if (status != EFI_BUFFER_TOO_SMALL) {
        PrintError(SystemTable, L"initial GetMemoryMap probe failed");
        return EFI_ERROR(status) ? status : EFI_LOAD_ERROR;
    }

    UINTN buf_cap = map_size + desc_size * 16 + SHIZUKU_UEFI_PAGE_SIZE;
    UINTN buf_pages = (buf_cap + SHIZUKU_UEFI_PAGE_SIZE - 1) / SHIZUKU_UEFI_PAGE_SIZE;
    buf_cap = buf_pages * SHIZUKU_UEFI_PAGE_SIZE;
    EFI_PHYSICAL_ADDRESS map_phys = 0;
    status = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, buf_pages, &map_phys);
    if (EFI_ERROR(status)) {
        PrintError(SystemTable, L"AllocatePages(memory_map) failed");
        return status;
    }

    PrintStr(SystemTable, L"SHIZUKU UEFI loader exiting BootServices\r\n");

    /* ExitBootServices retry loop: zero printing/allocations between GetMemoryMap and ExitBootServices. */
    EFI_STATUS exit_status = EFI_LOAD_ERROR;
    for (UINTN attempt = 0; attempt < 8; ++attempt) {
        map_size = buf_cap;
        status = bs->GetMemoryMap(&map_size,
                                  (EFI_MEMORY_DESCRIPTOR *)(UINTN)map_phys,
                                  &map_key,
                                  &desc_size,
                                  &desc_ver);
        if (status == EFI_BUFFER_TOO_SMALL) {
            bs->FreePages(map_phys, buf_pages);
            buf_cap = map_size + desc_size * 16 + SHIZUKU_UEFI_PAGE_SIZE;
            buf_pages = (buf_cap + SHIZUKU_UEFI_PAGE_SIZE - 1) / SHIZUKU_UEFI_PAGE_SIZE;
            buf_cap = buf_pages * SHIZUKU_UEFI_PAGE_SIZE;
            status = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, buf_pages, &map_phys);
            if (EFI_ERROR(status)) {
                return status;
            }
            continue;
        }
        if (EFI_ERROR(status)) {
            return status;
        }

        boot_info->memory_map_addr = (UINT64)map_phys;
        boot_info->memory_map_size = (UINT64)map_size;
        boot_info->descriptor_size = (UINT64)desc_size;
        boot_info->descriptor_version = desc_ver;

        exit_status = bs->ExitBootServices(ImageHandle, map_key);
        if (exit_status == EFI_SUCCESS) {
            JumpToKernelSysV(entry_addr, boot_info);
        }
    }

    return exit_status;
}
