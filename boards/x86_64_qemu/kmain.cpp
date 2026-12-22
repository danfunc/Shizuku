#include <stddef.h>
#include <stdint.h>

#include "arch/x86_64/boot_info.h"
#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/frame_allocator.hpp"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/lapic.hpp"
#include "arch/x86_64/paging.hpp"
#include "arch/x86_64/pic8259.hpp"
#include "arch/x86_64/serial_com1.hpp"
#include "boards/x86_64_qemu/isa_debug_exit.hpp"
#include "boards/x86_64_qemu/selftest.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"

extern "C" {
extern uint8_t __text_start[];
extern uint8_t __text_end[];
extern uint8_t __rodata_start[];
extern uint8_t __rodata_end[];
extern uint8_t __data_start[];
extern uint8_t __data_end[];
extern uint8_t __bss_start[];
extern uint8_t __bss_end[];
extern uint8_t __supervisor_start[];
extern uint8_t __supervisor_end[];
[[noreturn]] void shizuku_x86_64_early_boot();
}

namespace {

namespace com1 = shizuku::arch::x86_64::com1;
namespace cpu = shizuku::arch::x86_64::cpu;
namespace frames = shizuku::arch::x86_64::frames;
namespace gdt = shizuku::arch::x86_64::gdt;
namespace idt = shizuku::arch::x86_64::idt;
namespace lapic = shizuku::arch::x86_64::lapic;
namespace paging = shizuku::arch::x86_64::paging;
namespace pic8259 = shizuku::arch::x86_64::pic8259;
namespace qemu = shizuku::boards::qemu_exit;
namespace selftest = shizuku::boards::qemu_selftest;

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

    gdt::init();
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

    uint64_t current_rsp = 0;
    asm volatile("mov %%rsp, %0" : "=r"(current_rsp));
    if (!frames::init(boot_info, current_rsp)) {
        fail_boot("frame allocator init failed");
    }

    const paging::KernelSections sections{
        .text_start = reinterpret_cast<uint64_t>(__text_start),
        .text_end = reinterpret_cast<uint64_t>(__text_end),
        .rodata_start = reinterpret_cast<uint64_t>(__rodata_start),
        .rodata_end = reinterpret_cast<uint64_t>(__rodata_end),
        .data_start = reinterpret_cast<uint64_t>(__data_start),
        .data_end = reinterpret_cast<uint64_t>(__data_end),
        .bss_start = reinterpret_cast<uint64_t>(__bss_start),
        .bss_end = reinterpret_cast<uint64_t>(__bss_end),
        .supervisor_start = reinterpret_cast<uint64_t>(__supervisor_start),
        .supervisor_end = reinterpret_cast<uint64_t>(__supervisor_end),
    };
    const uint64_t lapic_base = lapic::base_phys_addr();
    const paging::InitResult pg = paging::init_identity(boot_info, sections, lapic_base);
    if (!pg.nx_supported) {
        fail_boot("CPUID NX bit not supported");
    }
    if (!pg.ok) {
        fail_boot("paging init_identity failed");
    }

    com1::write_str("paging: cr3=");
    com1::write_hex64(pg.cr3);
    com1::write_str(" mapped_pages=");
    com1::write_dec64(pg.mapped_pages);
    com1::write_str(" wx_pages=");
    com1::write_dec64(pg.wx_pages);
    com1::write_str(" nx=1 wp=1 smep=");
    com1::write_dec64(pg.smep_enabled ? 1 : 0);
    com1::write_str(" smap=");
    com1::write_dec64(pg.smap_enabled ? 1 : 0);
    com1::write_str(" free_frames=");
    com1::write_dec64(frames::free_count());
    com1::write_str("\n");
    com1::write_str("paging: SMEP/SMAP disabled by Stage C/D policy\n");

    /* Boot services are gone (ExitBootServices ran in the loader): from here on
     * no firmware code needs the FPU. */
    cpu::apply_user_isolation_controls();
    com1::write_str("cpu: cr0=");
    com1::write_hex64(cpu::read_cr0());
    com1::write_str(" cr4=");
    com1::write_hex64(cpu::read_cr4());
    com1::write_str("\n");

    pic8259::disable_all();
    if (!lapic::init()) {
        fail_boot("LAPIC init failed");
    }
    uint64_t tsc_per_10ms = 0;
    const uint32_t ticks_per_10ms = lapic::calibrate_pit_10ms(&tsc_per_10ms);
    if (ticks_per_10ms == 0 || tsc_per_10ms == 0) {
        fail_boot("LAPIC/TSC PIT calibration returned zero");
    }
    shizuku::boards::x86_64_qemu::init_clock(ticks_per_10ms, tsc_per_10ms);

    com1::write_str("lapic: base=");
    com1::write_hex64(lapic_base);
    com1::write_str(" ticks_per_10ms=");
    com1::write_dec64(ticks_per_10ms);
    com1::write_str(" timer_vec=");
    com1::write_hex64(lapic::kTimerVector);
    com1::write_str("\n");

    uint64_t t0 = 0;
    uint64_t t1 = 0;
    const bool t0_ok = shizuku::boards::x86_64_qemu::try_time_us(t0);
    (void)lapic::wait_pit_10ms();
    const bool t1_ok = shizuku::boards::x86_64_qemu::try_time_us(t1);
    const uintptr_t floor = shizuku::boards::x86_64_qemu::unprivileged_floor();
    shizuku::boards::x86_64_qemu::diag_printf(
        "board: %-6s d=%d u=%lu hex=%08lx w=%5lu pct=%% floor=0x%lx tsc_10ms=%lu lapic_us=%u\n",
        "ok",
        -7,
        42UL,
        0x1a2bUL,
        9UL,
        static_cast<unsigned long>(floor),
        static_cast<unsigned long>(tsc_per_10ms),
        static_cast<unsigned>(shizuku::boards::x86_64_qemu::cycles_per_us()));
    if (!t0_ok || !t1_ok || t1 <= t0 || floor == 0) {
        fail_boot("board clock or unprivileged_floor check failed");
    }

    const bool st_ok = selftest::run_all(ticks_per_10ms);
    if (!st_ok) {
        com1::write_str("SHIZUKU_STAGE_B_FAIL\n");
        qemu::exit_qemu(qemu::kQemuExitFailureCode);
    }

    com1::write_str("SHIZUKU_STAGE_A_PASS\n");
    com1::write_str("SHIZUKU_STAGE_B_PASS\n");
    shizuku_x86_64_early_boot();
}
