#include "boards/x86_64_qemu/x86_64_qemu.hpp"

#include <cstdarg>
#include <cstddef>
#include <cstdint>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/serial_com1.hpp"
#include "arch/x86_64/x86_64.hpp"
#include "boards/x86_64_qemu/isa_debug_exit.hpp"

extern "C" {
extern uint8_t __unprivileged_floor[];
}

namespace shizuku::boards {
namespace {

namespace com1 = shizuku::arch::x86_64::com1;
namespace cpu = shizuku::arch::x86_64::cpu;

bool g_diag_muted = false;
bool g_clock_ready = false;
uint64_t g_tsc_base = 0;
uint64_t g_tsc_per_us = 1;
uint32_t g_lapic_per_us = 1;

void emit_char(char c) {
  if (!g_diag_muted) {
    com1::write_byte(c);
  }
}

void emit_padded(const char* str,
                 size_t len,
                 size_t width,
                 bool left_align,
                 char pad_char) {
  if (!left_align && width > len) {
    for (size_t i = 0; i < width - len; ++i) {
      emit_char(pad_char);
    }
  }
  for (size_t i = 0; i < len; ++i) {
    emit_char(str[i]);
  }
  if (left_align && width > len) {
    for (size_t i = 0; i < width - len; ++i) {
      emit_char(' ');
    }
  }
}

size_t format_uint(uint64_t value,
                   uint32_t base,
                   bool uppercase,
                   char* out_buf,
                   size_t cap) {
  static constexpr char kLower[] = "0123456789abcdef";
  static constexpr char kUpper[] = "0123456789ABCDEF";
  const char* digits = uppercase ? kUpper : kLower;
  if (cap == 0) {
    return 0;
  }
  if (value == 0) {
    out_buf[0] = '0';
    return 1;
  }
  char rev[24];
  size_t len = 0;
  while (value > 0 && len < sizeof(rev)) {
    rev[len++] = digits[value % base];
    value /= base;
  }
  if (len > cap) {
    len = cap;
  }
  for (size_t i = 0; i < len; ++i) {
    out_buf[i] = rev[len - 1 - i];
  }
  return len;
}

void format_and_emit(const char* fmt, va_list ap) {
  if (fmt == nullptr) {
    return;
  }
  while (*fmt != '\0') {
    if (*fmt != '%') {
      emit_char(*fmt++);
      continue;
    }
    ++fmt;
    if (*fmt == '\0') {
      break;
    }
    if (*fmt == '%') {
      emit_char('%');
      ++fmt;
      continue;
    }

    bool left_align = false;
    bool zero_pad = false;
    for (;;) {
      if (*fmt == '-') {
        left_align = true;
        ++fmt;
      } else if (*fmt == '0') {
        zero_pad = true;
        ++fmt;
      } else {
        break;
      }
    }
    if (left_align) {
      zero_pad = false;
    }

    size_t width = 0;
    while (*fmt >= '0' && *fmt <= '9') {
      width = width * 10u + static_cast<size_t>(*fmt - '0');
      ++fmt;
    }

    /* Length modifier: none (0), l (1), ll (2), z (1 on LP64). */
    int length = 0;
    if (*fmt == 'l') {
      length = 1;
      ++fmt;
      if (*fmt == 'l') {
        length = 2;
        ++fmt;
      }
    } else if (*fmt == 'z') {
      length = 1;
      ++fmt;
    }

    const char spec = *fmt;
    if (spec == '\0') {
      break;
    }
    ++fmt;

    char num_buf[32];
    switch (spec) {
      case 'c': {
        const char ch = static_cast<char>(va_arg(ap, int));
        emit_padded(&ch, 1, width, left_align, ' ');
        break;
      }
      case 's': {
        const char* s = va_arg(ap, const char*);
        if (s == nullptr) {
          s = "(null)";
        }
        size_t len = 0;
        while (s[len] != '\0') {
          ++len;
        }
        emit_padded(s, len, width, left_align, ' ');
        break;
      }
      case 'd':
      case 'i': {
        int64_t val = 0;
        if (length == 2) {
          val = va_arg(ap, long long);
        } else if (length == 1) {
          val = va_arg(ap, long);
        } else {
          val = va_arg(ap, int);
        }
        const bool neg = val < 0;
        const uint64_t mag =
            neg ? (static_cast<uint64_t>(-(val + 1)) + 1u)
                : static_cast<uint64_t>(val);
        char digits[24];
        const size_t dlen = format_uint(mag, 10, false, digits, sizeof(digits));
        if (neg && zero_pad && !left_align) {
          emit_char('-');
          const size_t rem = width > 0 ? width - 1 : 0;
          emit_padded(digits, dlen, rem, false, '0');
        } else {
          size_t pos = 0;
          if (neg) {
            num_buf[pos++] = '-';
          }
          for (size_t i = 0; i < dlen; ++i) {
            num_buf[pos++] = digits[i];
          }
          emit_padded(num_buf, pos, width, left_align, zero_pad ? '0' : ' ');
        }
        break;
      }
      case 'u':
      case 'x':
      case 'X': {
        uint64_t val = 0;
        if (length == 2) {
          val = va_arg(ap, unsigned long long);
        } else if (length == 1) {
          val = va_arg(ap, unsigned long);
        } else {
          val = va_arg(ap, unsigned int);
        }
        const uint32_t base = (spec == 'u') ? 10u : 16u;
        const size_t len =
            format_uint(val, base, spec == 'X', num_buf, sizeof(num_buf));
        emit_padded(num_buf, len, width, left_align, zero_pad ? '0' : ' ');
        break;
      }
      case 'p': {
        const auto ptr = reinterpret_cast<uintptr_t>(va_arg(ap, void*));
        num_buf[0] = '0';
        num_buf[1] = 'x';
        const size_t len =
            format_uint(static_cast<uint64_t>(ptr), 16, false, num_buf + 2,
                        sizeof(num_buf) - 2);
        emit_padded(num_buf, len + 2, width, left_align, ' ');
        break;
      }
      default:
        emit_char('%');
        emit_char(spec);
        break;
    }
  }
}

}  // namespace

void x86_64_qemu::init(uint32_t core) {
  if (core != 0) {
    panic("x86_64_qemu supports only core 0");
  }
  shizuku::archs::x86_64::install_syscall_gate();
  shizuku::archs::x86_64::install_timer_gate();
}

void x86_64_qemu::init_clock(uint32_t lapic_ticks_per_10ms,
                             uint64_t tsc_ticks_per_10ms) {
  g_tsc_base = cpu::rdtsc();
  const uint64_t tsc_per_us = tsc_ticks_per_10ms / 10000u;
  g_tsc_per_us = tsc_per_us > 0 ? tsc_per_us : 1u;
  const uint32_t lapic_per_us = lapic_ticks_per_10ms / 10000u;
  g_lapic_per_us = lapic_per_us > 0 ? lapic_per_us : 1u;
  g_clock_ready = true;
}

void x86_64_qemu::launch_core(void (*)()) {
  panic("launch_core is unsupported on single-core x86_64_qemu");
}

void x86_64_qemu::park_other_cores() {
  panic("park_other_cores is unsupported on single-core x86_64_qemu");
}

void x86_64_qemu::resume_other_cores() {
  panic("resume_other_cores is unsupported on single-core x86_64_qemu");
}

void x86_64_qemu::diag_mute(bool quiet) {
  g_diag_muted = quiet;
}

int x86_64_qemu::dma_claim() {
  panic("dma_claim is not implemented on x86_64_qemu");
}

void x86_64_qemu::dma_copy(int, const void*, void*, uint32_t) {
  panic("dma_copy is not implemented on x86_64_qemu");
}

bool x86_64_qemu::dma_busy(int) {
  panic("dma_busy is not implemented on x86_64_qemu");
}

void x86_64_qemu::dma_release(int) {
  panic("dma_release is not implemented on x86_64_qemu");
}

uint64_t x86_64_qemu::time_us() {
  if (!g_clock_ready) {
    return 0;
  }
  const uint64_t now = cpu::rdtsc();
  const uint64_t delta = now >= g_tsc_base ? (now - g_tsc_base) : 0u;
  return delta / g_tsc_per_us;
}

bool x86_64_qemu::try_time_us(uint64_t& out) {
  if (!g_clock_ready) {
    out = 0;
    return false;
  }
  out = time_us();
  return true;
}

uint32_t x86_64_qemu::cycles_per_us() {
  return g_lapic_per_us;
}

uintptr_t x86_64_qemu::unprivileged_floor() {
  return reinterpret_cast<uintptr_t>(__unprivileged_floor);
}

void x86_64_qemu::diag_printf(const char* format, ...) {
  if (g_diag_muted || format == nullptr) {
    return;
  }
  va_list ap;
  va_start(ap, format);
  format_and_emit(format, ap);
  va_end(ap);
}

[[noreturn]] void x86_64_qemu::panic(const char* message) {
  cpu::cli();
  com1::write_str("[PANIC] ");
  com1::write_str(message != nullptr ? message : "(null)");
  com1::write_str("\n");
  shizuku::boards::qemu_exit::exit_qemu(
      shizuku::boards::qemu_exit::kQemuExitFailureCode);
}

}  // namespace shizuku::boards
