#ifndef SHIZUKU_ARCH_X86_64_IDT_HPP_
#define SHIZUKU_ARCH_X86_64_IDT_HPP_

#include <stdint.h>

#include "arch/x86_64/trap_frame.hpp"

namespace shizuku::arch::x86_64::idt {

using IrqHandler = void (*)(TrapFrame*);
using FatalHandler = void (*)();
/* Takes an exception raised at CPL3; must not return. */
using UserFaultHandler = void (*)(TrapFrame*, uint64_t cr2);

struct ExceptionRecord {
    uint64_t caught;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cr2;
    uint64_t handler_rsp;
    uint64_t saved_rsp;
};

struct ExceptionExpectation {
    uint64_t active;
    uint64_t expected_vector;
    uint64_t recovery_rip;
    uint64_t recovery_rsp;
    ExceptionRecord* record;
};

void init();
void set_fatal_handler(FatalHandler fn);
void set_user_fault_handler(UserFaultHandler fn);
uint64_t table_address();
void register_irq_handler(uint8_t vector, IrqHandler fn);
void set_raw_gate(uint8_t vector, uint64_t handler, uint8_t ist, uint8_t dpl);
void set_present(uint8_t vector, bool present);

void arm_expected_exception(uint8_t expected_vector,
                            uint64_t recovery_rip,
                            uint64_t recovery_rsp,
                            ExceptionRecord* out_record);
/* Like arm_expected_exception, but either vector is accepted. */
void arm_expected_exception_either(uint8_t expected_vector,
                                   uint8_t alternate_vector,
                                   uint64_t recovery_rip,
                                   uint64_t recovery_rsp,
                                   ExceptionRecord* out_record);
void disarm_expected_exception();
ExceptionExpectation* expectation_slot();
uint64_t breakpoint_count();

}  // namespace shizuku::arch::x86_64::idt

#endif  // SHIZUKU_ARCH_X86_64_IDT_HPP_
