#include "arch/x86_64/serial_com1.hpp"

#include "arch/x86_64/port_io.hpp"

namespace shizuku::arch::x86_64::com1 {
namespace {

constexpr uint16_t kRegData = 0;
constexpr uint16_t kRegIntEnable = 1;
constexpr uint16_t kRegDivLow = 0;
constexpr uint16_t kRegDivHigh = 1;
constexpr uint16_t kRegFifoCtrl = 2;
constexpr uint16_t kRegLineCtrl = 3;
constexpr uint16_t kRegModemCtrl = 4;
constexpr uint16_t kRegLineStatus = 5;

constexpr uint8_t kLsrTxEmpty = 0x20;

void write_raw_byte(uint8_t value) {
    while ((inb(kBasePort + kRegLineStatus) & kLsrTxEmpty) == 0) {
    }
    outb(kBasePort + kRegData, value);
}

}  // namespace

void init() {
    outb(kBasePort + kRegIntEnable, 0x00);
    outb(kBasePort + kRegLineCtrl, 0x80);   // Enable DLAB
    outb(kBasePort + kRegDivLow, 0x01);     // 115200 baud divisor (1)
    outb(kBasePort + kRegDivHigh, 0x00);
    outb(kBasePort + kRegLineCtrl, 0x03);   // 8N1
    outb(kBasePort + kRegFifoCtrl, 0xC7);   // Enable FIFO, clear RX/TX, 14-byte threshold
    outb(kBasePort + kRegModemCtrl, 0x0B);  // DTR | RTS | OUT2
}

void write_byte(char c) {
    if (c == '\n') {
        write_raw_byte('\r');
    }
    write_raw_byte(static_cast<uint8_t>(c));
}

void write_str(const char* s) {
    if (s == nullptr) {
        return;
    }
    while (*s != '\0') {
        write_byte(*s);
        ++s;
    }
}

void write_hex64(uint64_t value) {
    static constexpr char kHex[] = "0123456789abcdef";
    write_str("0x");
    bool started = false;
    for (int shift = 60; shift >= 0; shift -= 4) {
        const uint8_t nibble = static_cast<uint8_t>((value >> shift) & 0x0F);
        if (nibble != 0 || started || shift == 0) {
            write_byte(kHex[nibble]);
            started = true;
        }
    }
}

void write_dec64(uint64_t value) {
    char buf[20];
    int len = 0;
    if (value == 0) {
        write_byte('0');
        return;
    }
    while (value > 0) {
        buf[len++] = static_cast<char>('0' + (value % 10));
        value /= 10;
    }
    for (int i = len - 1; i >= 0; --i) {
        write_byte(buf[i]);
    }
}

}  // namespace shizuku::arch::x86_64::com1
