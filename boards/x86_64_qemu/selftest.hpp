#ifndef SHIZUKU_BOARDS_X86_64_QEMU_SELFTEST_HPP_
#define SHIZUKU_BOARDS_X86_64_QEMU_SELFTEST_HPP_

#include <stdint.h>

namespace shizuku::boards::x86_64_qemu::selftest {

/* Runs all Stage B kernel self-tests, emitting "[ST] PASS/FAIL" lines and
 * "[ST] total=N passed=P failed=F". Returns true iff failed == 0. */
bool run_all(uint32_t lapic_ticks_per_10ms);

}  // namespace shizuku::boards::x86_64_qemu::selftest

#endif  // SHIZUKU_BOARDS_X86_64_QEMU_SELFTEST_HPP_
