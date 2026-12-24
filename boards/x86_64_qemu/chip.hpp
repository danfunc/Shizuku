#ifndef SHIZUKU_BOARDS_X86_64_QEMU_CHIP_HPP_
#define SHIZUKU_BOARDS_X86_64_QEMU_CHIP_HPP_

#include <cstdint>

namespace shizuku::chips::x86_64_qemu {

struct chip {
  static constexpr uint32_t kCoreCount = 1;
};

}  // namespace shizuku::chips::x86_64_qemu

#endif  // SHIZUKU_BOARDS_X86_64_QEMU_CHIP_HPP_
