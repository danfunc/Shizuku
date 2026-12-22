#include "arch/x86_64/idt.hpp"

#include <stdint.h>

#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/serial_com1.hpp"

extern "C" {
extern void (*const shizuku_x86_64_isr_table[32])();
extern void (*const shizuku_x86_64_irq_table[16])();
extern void (*const shizuku_x86_64_irq_255)();
void shizuku_x86_64_isr_unhandled_irq();
}

namespace shizuku::arch::x86_64::idt {
namespace {

struct [[gnu::packed]] IdtEntry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
};

struct [[gnu::packed]] Idtr {
    uint16_t limit;
    uint64_t base;
};

static_assert(sizeof(IdtEntry) == 16, "64-bit IDT gate must be 16 bytes");
static_assert(sizeof(Idtr) == 10, "64-bit IDTR must be 10 bytes");

constexpr uint8_t kInterruptGateDpl0 = 0x8E;
constexpr uint8_t kPresentBit = 0x80;

[[gnu::section(".bss.supervisor")]] alignas(16) IdtEntry g_idt[256];
[[gnu::section(".bss.supervisor")]] Idtr g_idtr{};
[[gnu::section(".bss.supervisor")]] IrqHandler g_irq_handlers[256];
[[gnu::section(".bss.supervisor")]] FatalHandler g_fatal_handler = nullptr;
[[gnu::section(".bss.supervisor")]] ExceptionExpectation g_expectation{};
/* Second accepted vector of the armed expectation; no vector when 0x100. It is
 * kept outside the struct whose layout the asm probes write. */
constexpr uint64_t kNoAlternateVector = 0x100;
uint64_t g_alternate_vector = kNoAlternateVector;
volatile uint64_t g_bp_count = 0;
[[gnu::section(".bss.supervisor")]] UserFaultHandler g_user_fault_handler = nullptr;

uint64_t read_cr2_local() {
    uint64_t value = 0;
    asm volatile("mov %%cr2, %0" : "=r"(value));
    return value;
}

void set_gate(uint8_t vector, uint64_t handler, uint8_t ist, uint8_t type_attr) {
    IdtEntry& e = g_idt[vector];
    e.offset_low = static_cast<uint16_t>(handler & 0xFFFFU);
    e.selector = gdt::kKernelCs;
    e.ist = ist & 0x07U;
    e.type_attr = type_attr;
    e.offset_mid = static_cast<uint16_t>((handler >> 16) & 0xFFFFU);
    e.offset_high = static_cast<uint32_t>((handler >> 32) & 0xFFFFFFFFU);
    e.reserved = 0;
}

[[noreturn]] void halt_or_fatal() {
    if (g_fatal_handler != nullptr) {
        g_fatal_handler();
    }
    for (;;) {
        asm volatile("cli; hlt");
    }
}

void log_unhandled(const char* tag, const TrapFrame* tf, uint64_t cr2) {
    com1::write_str(tag);
    com1::write_str(": vec=");
    com1::write_dec64(tf->vector);
    com1::write_str(" err=");
    com1::write_hex64(tf->error_code);
    com1::write_str(" rip=");
    com1::write_hex64(tf->rip);
    com1::write_str(" cr2=");
    com1::write_hex64(cr2);
    com1::write_str(" rsp=");
    com1::write_hex64(tf->rsp);
    com1::write_str("\n");
}

}  // namespace

extern "C" void shizuku_x86_64_trap_dispatch(TrapFrame* tf) {
    if (tf->vector >= 32) {
        if (tf->vector < 256 && g_irq_handlers[tf->vector] != nullptr) {
            g_irq_handlers[tf->vector](tf);
            return;
        }
        log_unhandled("UNHANDLED_IRQ", tf, read_cr2_local());
        halt_or_fatal();
    }

    const uint64_t cr2 = read_cr2_local();
    const uint64_t handler_rsp = reinterpret_cast<uint64_t>(tf);

    if (g_expectation.active != 0 &&
        (tf->vector == g_expectation.expected_vector || tf->vector == g_alternate_vector)) {
        if (g_expectation.record != nullptr) {
            g_expectation.record->caught = 1;
            g_expectation.record->vector = tf->vector;
            g_expectation.record->error_code = tf->error_code;
            g_expectation.record->rip = tf->rip;
            g_expectation.record->cr2 = cr2;
            g_expectation.record->handler_rsp = handler_rsp;
            g_expectation.record->saved_rsp = tf->rsp;
        }
        g_expectation.active = 0;
        g_alternate_vector = kNoAlternateVector;
        if (tf->vector == 3) {
            g_bp_count = g_bp_count + 1;
        }
        if (g_expectation.recovery_rip != 0) {
            tf->rip = g_expectation.recovery_rip;
        }
        if (g_expectation.recovery_rsp != 0) {
            tf->rsp = g_expectation.recovery_rsp;
        }
        return;
    }

    /* NMI, #DF and #MC are not the interrupted code's fault. */
    if ((tf->cs & 3U) == 3U && g_user_fault_handler != nullptr && tf->vector != 2 &&
        tf->vector != 8 && tf->vector != 18) {
        g_user_fault_handler(tf, cr2);
    }

    if (tf->vector == 3) {
        g_bp_count = g_bp_count + 1;
        return;
    }

    g_expectation.active = 0;
    log_unhandled("UNHANDLED_EXCEPTION", tf, cr2);
    halt_or_fatal();
}

void init() {
    for (uint32_t i = 0; i < 256; ++i) {
        g_irq_handlers[i] = nullptr;
        set_gate(static_cast<uint8_t>(i),
                 reinterpret_cast<uint64_t>(&shizuku_x86_64_isr_unhandled_irq),
                 0,
                 0);
    }

    for (uint32_t vec = 0; vec < 32; ++vec) {
        uint8_t ist = 0;
        if (vec == 8) {
            ist = gdt::kIstDoubleFault;
        } else if (vec == 2) {
            ist = gdt::kIstNmi;
        } else if (vec == 18) {
            ist = gdt::kIstMachineCheck;
        }
        set_gate(static_cast<uint8_t>(vec),
                 reinterpret_cast<uint64_t>(shizuku_x86_64_isr_table[vec]),
                 ist,
                 kInterruptGateDpl0);
    }

    for (uint32_t i = 0; i < 16; ++i) {
        set_gate(static_cast<uint8_t>(32 + i),
                 reinterpret_cast<uint64_t>(shizuku_x86_64_irq_table[i]),
                 0,
                 kInterruptGateDpl0);
    }
    set_gate(255,
             reinterpret_cast<uint64_t>(shizuku_x86_64_irq_255),
             0,
             kInterruptGateDpl0);

    g_expectation.active = 0;
    g_expectation.expected_vector = 0;
    g_expectation.recovery_rip = 0;
    g_expectation.recovery_rsp = 0;
    g_expectation.record = nullptr;
    g_bp_count = 0;

    g_idtr.limit = static_cast<uint16_t>(sizeof(g_idt) - 1);
    g_idtr.base = reinterpret_cast<uint64_t>(g_idt);
    asm volatile("lidt %0" : : "m"(g_idtr));
}

void set_user_fault_handler(UserFaultHandler fn) {
    g_user_fault_handler = fn;
}

uint64_t table_address() {
    return reinterpret_cast<uint64_t>(g_idt);
}

void set_fatal_handler(FatalHandler fn) {
    g_fatal_handler = fn;
}

void register_irq_handler(uint8_t vector, IrqHandler fn) {
    g_irq_handlers[vector] = fn;
}

void set_raw_gate(uint8_t vector, uint64_t handler, uint8_t ist, uint8_t dpl) {
    const uint8_t type_attr =
        static_cast<uint8_t>(kInterruptGateDpl0 | ((dpl & 0x03U) << 5));
    set_gate(vector, handler, ist, type_attr);
}

void set_present(uint8_t vector, bool present) {
    if (present) {
        g_idt[vector].type_attr |= kPresentBit;
    } else {
        g_idt[vector].type_attr &= static_cast<uint8_t>(~kPresentBit);
    }
}

void arm_expected_exception(uint8_t expected_vector,
                            uint64_t recovery_rip,
                            uint64_t recovery_rsp,
                            ExceptionRecord* out_record) {
    if (out_record != nullptr) {
        out_record->caught = 0;
        out_record->vector = 0;
        out_record->error_code = 0;
        out_record->rip = 0;
        out_record->cr2 = 0;
        out_record->handler_rsp = 0;
        out_record->saved_rsp = 0;
    }
    g_expectation.expected_vector = expected_vector;
    g_expectation.recovery_rip = recovery_rip;
    g_expectation.recovery_rsp = recovery_rsp;
    g_expectation.record = out_record;
    g_alternate_vector = kNoAlternateVector;
    g_expectation.active = 1;
}

void arm_expected_exception_either(uint8_t expected_vector,
                                   uint8_t alternate_vector,
                                   uint64_t recovery_rip,
                                   uint64_t recovery_rsp,
                                   ExceptionRecord* out_record) {
    arm_expected_exception(expected_vector, recovery_rip, recovery_rsp, out_record);
    g_alternate_vector = alternate_vector;
}

void disarm_expected_exception() {
    g_expectation.active = 0;
    g_alternate_vector = kNoAlternateVector;
}

ExceptionExpectation* expectation_slot() {
    return &g_expectation;
}

uint64_t breakpoint_count() {
    return g_bp_count;
}

}  // namespace shizuku::arch::x86_64::idt
