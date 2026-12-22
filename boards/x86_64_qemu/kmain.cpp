#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/boot_info.h"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/serial_com1.hpp"
#include "boards/x86_64_qemu/isa_debug_exit.hpp"

extern "C" uint8_t _shizuku_boot_stack_top[];

namespace {

namespace com1 = shizuku::arch::x86_64::com1;
namespace gdt = shizuku::arch::x86_64::gdt;
namespace idt = shizuku::arch::x86_64::idt;
namespace qemu = shizuku::boards::x86_64_qemu;

[[noreturn]] void on_fatal_exception() {
    qemu::exit_qemu(qemu::kQemuExitFailureCode);
}

[[noreturn]] void fail_boot(const char* msg) {
    com1::write_str("SHIZUKU_STAGE_A_FAIL: ");
    com1::write_str(msg);
    com1::write_str("\n");
    qemu::exit_qemu(qemu::kQemuExitFailureCode);
}

bool validate_boot_info(const ShizukuX86_64BootInfo* info) {
    if (info == nullptr) {
        fail_boot("boot_info is null");
    }
    if (info->magic != SHIZUKU_X86_64_BOOT_INFO_MAGIC) {
        fail_boot("invalid boot_info magic");
    }
    if (info->version != SHIZUKU_X86_64_BOOT_INFO_VERSION) {
        fail_boot("unsupported boot_info version");
    }
    if (info->memory_map_addr == 0) {
        fail_boot("memory_map_addr is zero");
    }
    if (info->descriptor_size < sizeof(ShizukuUefiMemoryDescriptor)) {
        fail_boot("descriptor_size smaller than EFI_MEMORY_DESCRIPTOR");
    }
    if (info->memory_map_size < info->descriptor_size) {
        fail_boot("memory_map_size smaller than one descriptor");
    }
    return true;
}

}  // namespace

extern "C" [[noreturn]] void shizuku_x86_64_kmain(
    const ShizukuX86_64BootInfo* boot_info) {
    com1::init();
    com1::write_str("SHIZUKU x86_64 stage A booted\n");

    validate_boot_info(boot_info);

    const uint8_t* mmap_base =
        reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(boot_info->memory_map_addr));
    uint64_t entries = 0;
    uint64_t conventional_bytes = 0;
    uint64_t boot_services_bytes = 0;

    for (uint64_t offset = 0;
         offset + boot_info->descriptor_size <= boot_info->memory_map_size;
         offset += boot_info->descriptor_size) {
        const auto* desc =
            reinterpret_cast<const ShizukuUefiMemoryDescriptor*>(mmap_base + offset);
        ++entries;
        const uint64_t region_bytes = desc->number_of_pages * SHIZUKU_UEFI_PAGE_SIZE;
        if (desc->type == SHIZUKU_UEFI_CONVENTIONAL_MEMORY) {
            conventional_bytes += region_bytes;
        } else if (desc->type == SHIZUKU_UEFI_BOOT_SERVICES_CODE ||
                   desc->type == SHIZUKU_UEFI_BOOT_SERVICES_DATA) {
            boot_services_bytes += region_bytes;
        }
    }

    const uint64_t usable_ram_bytes = conventional_bytes + boot_services_bytes;

    com1::write_str("boot_info: magic=ok version=");
    com1::write_dec64(boot_info->version);
    com1::write_str(" mmap_addr=");
    com1::write_hex64(boot_info->memory_map_addr);
    com1::write_str(" mmap_size=");
    com1::write_dec64(boot_info->memory_map_size);
    com1::write_str(" desc_size=");
    com1::write_dec64(boot_info->descriptor_size);
    com1::write_str(" desc_ver=");
    com1::write_dec64(boot_info->descriptor_version);
    com1::write_str("\n");

    com1::write_str("memory_map: entries=");
    com1::write_dec64(entries);
    com1::write_str(" conventional_bytes=");
    com1::write_dec64(conventional_bytes);
    com1::write_str(" boot_services_bytes=");
    com1::write_dec64(boot_services_bytes);
    com1::write_str(" usable_ram_bytes=");
    com1::write_dec64(usable_ram_bytes);
    com1::write_str("\n");

    com1::write_str("acpi_rsdp: rev=");
    com1::write_dec64(boot_info->acpi_rsdp_revision);
    com1::write_str(" addr=");
    com1::write_hex64(boot_info->acpi_rsdp_addr);
    com1::write_str("\n");

    com1::write_str("kernel_phys: base=");
    com1::write_hex64(boot_info->kernel_phys_base);
    com1::write_str(" end=");
    com1::write_hex64(boot_info->kernel_phys_end);
    com1::write_str("\n");

    if (usable_ram_bytes == 0) {
        fail_boot("usable_ram_bytes is zero");
    }

    const uint64_t boot_rsp0 = reinterpret_cast<uint64_t>(_shizuku_boot_stack_top);
    gdt::init(boot_rsp0);
    const gdt::StackRange ist1 = gdt::ist_stack_range(gdt::kIstDoubleFault);
    com1::write_str("gdt: kcs=");
    com1::write_hex64(gdt::kKernelCs);
    com1::write_str(" kds=");
    com1::write_hex64(gdt::kKernelDs);
    com1::write_str(" uds=");
    com1::write_hex64(gdt::kUserDs);
    com1::write_str(" ucs=");
    com1::write_hex64(gdt::kUserCs);
    com1::write_str(" tss=");
    com1::write_hex64(gdt::kTssSelector);
    com1::write_str(" rsp0=");
    com1::write_hex64(gdt::rsp0());
    com1::write_str(" ist1_top=");
    com1::write_hex64(ist1.top);
    com1::write_str("\n");

    idt::set_fatal_handler(on_fatal_exception);
    idt::init();
    asm volatile("int3");
    com1::write_str("idt: ready bp_count=");
    com1::write_dec64(idt::breakpoint_count());
    com1::write_str("\n");

    com1::write_str("SHIZUKU_STAGE_A_PASS\n");
    qemu::exit_qemu(qemu::kQemuExitSuccessCode);
}
