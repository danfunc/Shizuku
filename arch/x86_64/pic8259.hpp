#ifndef SHIZUKU_ARCH_X86_64_PIC8259_HPP_
#define SHIZUKU_ARCH_X86_64_PIC8259_HPP_

#include <stdint.h>

#include "arch/x86_64/port_io.hpp"

namespace shizuku::arch::x86_64::pic8259 {

inline void io_wait() {
    outb(0x80, 0);
}

/* Remaps legacy 8259 PICs away from vectors 0..31 and LAPIC timer 0x20,
 * then masks all 16 IRQ lines. */
inline void disable_all() {
    constexpr uint16_t kPic1Cmd = 0x20;
    constexpr uint16_t kPic1Data = 0x21;
    constexpr uint16_t kPic2Cmd = 0xA0;
    constexpr uint16_t kPic2Data = 0xA1;

    outb(kPic1Cmd, 0x11);  // ICW1: edge-triggered, cascade, ICW4 needed
    io_wait();
    outb(kPic2Cmd, 0x11);
    io_wait();
    outb(kPic1Data, 0x28);  // ICW2: master vectors 0x28..0x2F
    io_wait();
    outb(kPic2Data, 0x30);  // ICW2: slave vectors 0x30..0x37
    io_wait();
    outb(kPic1Data, 0x04);  // ICW3: slave on IRQ2
    io_wait();
    outb(kPic2Data, 0x02);  // ICW3: slave cascade identity
    io_wait();
    outb(kPic1Data, 0x01);  // ICW4: 8086/88 mode
    io_wait();
    outb(kPic2Data, 0x01);
    io_wait();

    outb(kPic1Data, 0xFF);  // Mask all master IRQs
    io_wait();
    outb(kPic2Data, 0xFF);  // Mask all slave IRQs
    io_wait();
}

}  // namespace shizuku::arch::x86_64::pic8259

#endif  // SHIZUKU_ARCH_X86_64_PIC8259_HPP_
