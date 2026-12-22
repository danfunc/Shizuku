// ===========================================================================
//  ESP32-C5 board (esp32_c5) の stub。modules/esp_idf_support/c5/link_stubs.cpp と同じ構成 (C6 の board stub と同形)。
// ===========================================================================
//  ★実装ではない。呼ばれたら即トラップ (成功を返す no-op は置かない)。
#include "shizuku/config.hpp"
#include "boards/esp32_rv32/rv32_board.hpp"
#include <cstdarg>
#include <cstddef>
#include <cstdint>

extern "C" int vsnprintf(char *str, size_t size, const char *format, va_list ap);

namespace shizuku {
namespace boards {

void esp32_c5::launch_core(void (*)()) { rv32_board::unimplemented(); }
void esp32_c5::park_other_cores() { rv32_board::unimplemented(); }
void esp32_c5::resume_other_cores() { rv32_board::unimplemented(); }
void esp32_c5::diag_mute(bool) { rv32_board::unimplemented(); }
int esp32_c5::dma_claim() { rv32_board::unimplemented(); }
void esp32_c5::dma_copy(int, const void *, void *, uint32_t) { rv32_board::unimplemented(); }
bool esp32_c5::dma_busy(int) { rv32_board::unimplemented(); }
void esp32_c5::dma_release(int) { rv32_board::unimplemented(); }

// 記号名は JTAG からの読み出しが参照する。中身は boards/esp32_rv32 を見る。
extern "C" {
volatile rv32_board::diag_ring<4096> shizuku_c5_diag_ring = {
  rv32_board::kDiagMagic, 0, 0, 0, {}
};
}

void esp32_c5::diag_printf(const char *format, ...) {
  if (format == nullptr) return;
  va_list args;
  va_start(args, format);
  rv32_board::ring_vprintf(shizuku_c5_diag_ring, vsnprintf, format, args);
  va_end(args);
}

} // namespace boards
} // namespace shizuku
