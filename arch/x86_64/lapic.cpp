#include "arch/x86_64/lapic.hpp"

#include <stdint.h>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/port_io.hpp"

namespace shizuku::arch::x86_64::lapic {
namespace {

constexpr uint32_t kRegTpr = 0x080;
constexpr uint32_t kRegEoi = 0x0B0;
constexpr uint32_t kRegSvr = 0x0F0;
constexpr uint32_t kRegLvtTimer = 0x320;
constexpr uint32_t kRegInitCount = 0x380;
constexpr uint32_t kRegCurrCount = 0x390;
constexpr uint32_t kRegDivConfig = 0x3E0;

constexpr uint32_t kSvrEnable = 1U << 8;
constexpr uint32_t kLvtMasked = 1U << 16;
constexpr uint32_t kLvtPeriodic = 1U << 17;
constexpr uint32_t kDivBy1 = 0x0BU;  // Intel SDM Vol 3A 10.5.4: bits [3,1,0]=1,1,1

/* 8254 PIT Channel 2 constants for calibration and bounded IRQ-independent waits. */
constexpr uint16_t kPitCmd = 0x43;
constexpr uint16_t kPitCh2Data = 0x42;
constexpr uint16_t kPitGatePort = 0x61;
constexpr uint16_t kPitReload10ms = 11932U;  // 1,193,182 Hz * 0.010 s

uint64_t g_lapic_base = 0;
volatile uint64_t g_ticks = 0;
TickCallback g_tick_cb = nullptr;
bool g_oneshot_armed = false;
uint32_t g_oneshot_initial = 0;

inline void write_reg(uint32_t offset, uint32_t value) {
    *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_lapic_base + offset)) = value;
}

inline uint32_t read_reg(uint32_t offset) {
    return *reinterpret_cast<volatile uint32_t*>(static_cast<uintptr_t>(g_lapic_base + offset));
}

void on_timer_irq(TrapFrame*) {
    const uint64_t next = g_ticks + 1;
    g_ticks = next;
    if (g_tick_cb != nullptr) {
        g_tick_cb(next);
    }
    eoi();
}

void on_spurious_irq(TrapFrame*) {
    /* Spurious interrupt vector must not send EOI. */
}

}  // namespace

uint64_t base_phys_addr() {
    return cpu::rdmsr(cpu::kMsrIa32ApicBase) & UINT64_C(0xFFFFF000);
}

bool init() {
    const cpu::CpuidResult feat = cpu::cpuid(1U);
    if ((feat.edx & (1U << 9)) == 0) {
        return false;
    }

    uint64_t apic_msr = cpu::rdmsr(cpu::kMsrIa32ApicBase);
    apic_msr |= cpu::kApicBaseEnable;
    cpu::wrmsr(cpu::kMsrIa32ApicBase, apic_msr);
    g_lapic_base = apic_msr & UINT64_C(0xFFFFF000);
    if (g_lapic_base == 0) {
        return false;
    }

    g_ticks = 0;
    idt::register_irq_handler(kTimerVector, on_timer_irq);
    idt::register_irq_handler(kSpuriousVector, on_spurious_irq);

    write_reg(kRegTpr, 0);
    write_reg(kRegLvtTimer, kLvtMasked);
    write_reg(kRegInitCount, 0);
    write_reg(kRegDivConfig, kDivBy1);
    write_reg(kRegSvr, kSvrEnable | kSpuriousVector);
    return true;
}

bool wait_pit_10ms() {
    /* Calibration/wait clock source: legacy 8254 PIT Channel 2 (1,193,182 Hz),
     * mode 0 (interrupt on terminal count), speaker disabled (bit 1 = 0). */
    const uint8_t gate_off = static_cast<uint8_t>(inb(kPitGatePort) & ~0x03U);
    outb(kPitGatePort, gate_off);
    outb(kPitCmd, 0xB0U);  // Channel 2, lobyte/hibyte, mode 0, binary
    outb(kPitCh2Data, static_cast<uint8_t>(kPitReload10ms & 0xFFU));
    outb(kPitCh2Data, static_cast<uint8_t>((kPitReload10ms >> 8) & 0xFFU));
    outb(kPitGatePort, static_cast<uint8_t>(gate_off | 0x01U));  // Enable GATE2

    for (uint32_t i = 0; i < 100000000U; ++i) {
        if ((inb(kPitGatePort) & 0x20U) != 0) {
            outb(kPitGatePort, gate_off);
            return true;
        }
        cpu::pause();
    }
    outb(kPitGatePort, gate_off);
    return false;
}

uint32_t calibrate_pit_10ms(uint64_t* out_tsc_ticks) {
    if (g_lapic_base == 0) {
        if (out_tsc_ticks != nullptr) {
            *out_tsc_ticks = 0;
        }
        return 0;
    }
    g_oneshot_armed = false;
    g_oneshot_initial = 0;
    write_reg(kRegLvtTimer, kLvtMasked);
    write_reg(kRegDivConfig, kDivBy1);
    write_reg(kRegInitCount, 0xFFFFFFFFU);
    const uint64_t tsc_start = out_tsc_ticks != nullptr ? cpu::rdtsc() : 0;
    const bool waited = wait_pit_10ms();
    const uint32_t remaining = read_reg(kRegCurrCount);
    const uint64_t tsc_end = out_tsc_ticks != nullptr ? cpu::rdtsc() : 0;
    write_reg(kRegInitCount, 0);
    if (!waited) {
        if (out_tsc_ticks != nullptr) {
            *out_tsc_ticks = 0;
        }
        return 0;
    }
    if (out_tsc_ticks != nullptr) {
        *out_tsc_ticks = tsc_end >= tsc_start ? (tsc_end - tsc_start) : 0;
    }
    return 0xFFFFFFFFU - remaining;
}

bool start_periodic(uint32_t initial_count) {
    if (g_lapic_base == 0 || initial_count == 0) {
        return false;
    }
    g_oneshot_armed = false;
    g_oneshot_initial = 0;
    write_reg(kRegDivConfig, kDivBy1);
    write_reg(kRegLvtTimer, kLvtPeriodic | kTimerVector);
    write_reg(kRegInitCount, initial_count);
    return true;
}

bool start_oneshot(uint32_t initial_count) {
    if (g_lapic_base == 0 || initial_count == 0) {
        return false;
    }
    g_oneshot_initial = initial_count;
    g_oneshot_armed = true;
    write_reg(kRegDivConfig, kDivBy1);
    write_reg(kRegLvtTimer, kTimerVector);
    write_reg(kRegInitCount, initial_count);
    return true;
}

uint32_t current_count() {
    if (g_lapic_base == 0) {
        return 0;
    }
    return read_reg(kRegCurrCount);
}

bool is_oneshot_armed() {
    return g_oneshot_armed;
}

uint32_t oneshot_initial_count() {
    return g_oneshot_initial;
}

void stop_timer() {
    if (g_lapic_base == 0) {
        return;
    }
    g_oneshot_armed = false;
    g_oneshot_initial = 0;
    write_reg(kRegLvtTimer, kLvtMasked);
    write_reg(kRegInitCount, 0);
}

void eoi() {
    if (g_lapic_base != 0) {
        write_reg(kRegEoi, 0);
    }
}

uint64_t ticks() {
    return g_ticks;
}

void reset_ticks() {
    g_ticks = 0;
}

void set_tick_callback(TickCallback cb) {
    g_tick_cb = cb;
}

}  // namespace shizuku::arch::x86_64::lapic
