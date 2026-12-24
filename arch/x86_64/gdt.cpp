#include "arch/x86_64/gdt.hpp"

#include <stdint.h>

namespace shizuku::arch::x86_64::gdt {
namespace {

struct [[gnu::packed]] Tss64 {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iomap_base;
};

struct [[gnu::packed]] Gdtr {
    uint16_t limit;
    uint64_t base;
};

static_assert(sizeof(Tss64) == 104, "64-bit TSS must be 104 bytes");
static_assert(sizeof(Gdtr) == 10, "64-bit GDTR must be 10 bytes");

[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_ist1_stack[kIstStackSize];  // #DF
[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_ist2_stack[kIstStackSize];  // NMI
[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_ist3_stack[kIstStackSize];  // #MC
[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_ist4_stack[kIstStackSize];  // int 0x80 syscall
[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_ist5_stack[kIstStackSize];  // LAPIC timer preemption
[[gnu::section(".bss.supervisor")]] alignas(16) uint8_t g_rsp0_stack[kIstStackSize];  // RSP0: non-IST entry from CPL3

[[gnu::section(".bss.supervisor")]] alignas(16) Tss64 g_tss{};
[[gnu::section(".bss.supervisor")]] alignas(16) uint64_t g_gdt[7]{};
[[gnu::section(".bss.supervisor")]] Gdtr g_gdtr{};

uint64_t stack_top(const uint8_t (&buf)[kIstStackSize]) {
    return (reinterpret_cast<uint64_t>(buf) + kIstStackSize) & ~UINT64_C(0xF);
}

void write_tss_descriptor(uint64_t base, uint32_t limit) {
    /* 64-bit Available TSS (type = 0x9, S = 0, DPL = 0, P = 1 -> access 0x89). */
    const uint64_t low =
        (static_cast<uint64_t>(limit & 0xFFFFU)) |
        ((base & 0xFFFFFFULL) << 16) |
        (UINT64_C(0x89) << 40) |
        (static_cast<uint64_t>((limit >> 16) & 0x0FU) << 48) |
        (((base >> 24) & 0xFFULL) << 56);
    const uint64_t high = (base >> 32) & 0xFFFFFFFFULL;
    g_gdt[5] = low;
    g_gdt[6] = high;
}

}  // namespace

extern "C" void shizuku_x86_64_load_gdt_tss(const Gdtr* gdtr, uint16_t tss_selector);

void init() {
    g_tss = Tss64{};
    g_tss.rsp[0] = stack_top(g_rsp0_stack);
    g_tss.ist[kIstDoubleFault - 1] = stack_top(g_ist1_stack);
    g_tss.ist[kIstNmi - 1] = stack_top(g_ist2_stack);
    g_tss.ist[kIstMachineCheck - 1] = stack_top(g_ist3_stack);
    g_tss.ist[kIstSyscall - 1] = stack_top(g_ist4_stack);
    g_tss.ist[kIstTimer - 1] = stack_top(g_ist5_stack);
    g_tss.iomap_base = static_cast<uint16_t>(sizeof(Tss64));

    g_gdt[0] = 0x0000000000000000ULL;  // Null
    g_gdt[1] = 0x00AF9A000000FFFFULL;  // Kernel CS (64-bit, DPL=0)
    g_gdt[2] = 0x00CF92000000FFFFULL;  // Kernel DS (DPL=0)
    g_gdt[3] = 0x00CFF2000000FFFFULL;  // User DS   (DPL=3)
    g_gdt[4] = 0x00AFFA000000FFFFULL;  // User CS   (64-bit, DPL=3)
    write_tss_descriptor(reinterpret_cast<uint64_t>(&g_tss),
                         static_cast<uint32_t>(sizeof(Tss64) - 1));

    g_gdtr.limit = static_cast<uint16_t>(sizeof(g_gdt) - 1);
    g_gdtr.base = reinterpret_cast<uint64_t>(g_gdt);

    shizuku_x86_64_load_gdt_tss(&g_gdtr, kTssSelector);
}

void set_rsp0(uint64_t new_rsp0) {
    g_tss.rsp[0] = new_rsp0;
}

uint64_t rsp0() {
    return g_tss.rsp[0];
}

uint64_t supervisor_probe_address() {
    return reinterpret_cast<uint64_t>(g_gdt);
}

StackRange exception_stack_range() {
    return {reinterpret_cast<uint64_t>(g_rsp0_stack), stack_top(g_rsp0_stack)};
}

StackRange ist_stack_range(uint8_t ist_index) {
    switch (ist_index) {
        case kIstDoubleFault:
            return {reinterpret_cast<uint64_t>(g_ist1_stack), stack_top(g_ist1_stack)};
        case kIstNmi:
            return {reinterpret_cast<uint64_t>(g_ist2_stack), stack_top(g_ist2_stack)};
        case kIstMachineCheck:
            return {reinterpret_cast<uint64_t>(g_ist3_stack), stack_top(g_ist3_stack)};
        case kIstSyscall:
            return {reinterpret_cast<uint64_t>(g_ist4_stack), stack_top(g_ist4_stack)};
        case kIstTimer:
            return {reinterpret_cast<uint64_t>(g_ist5_stack), stack_top(g_ist5_stack)};
        default:
            return {0, 0};
    }
}

}  // namespace shizuku::arch::x86_64::gdt
