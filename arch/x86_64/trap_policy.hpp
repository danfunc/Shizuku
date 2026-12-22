#ifndef SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_
#define SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_

#include <stdint.h>

/* Pure decisions of the x86_64 trap path (no asm, no globals) so that they can
 * be tested on any host. */
namespace shizuku::arch::x86_64::policy {

/* CF PF AF ZF SF OF: the only caller bits carried across an entry/resume. */
inline constexpr uint64_t kRflagsStatusMask = 0x8D5;
/* Reserved bit 1 and IF. IOPL=0, TF=DF=NT=AC=0. */
inline constexpr uint64_t kRflagsEntryBits = 0x202;

constexpr uint64_t normalize_rflags(uint64_t rflags) {
    return (rflags & kRflagsStatusMask) | kRflagsEntryBits;
}

/* The kernel writes `record_bytes` at [sp, sp + record_bytes) and needs
 * `reserve_below` bytes of the same stack under sp. All comparisons are written
 * as subtractions of ordered values so that no sp can wrap them. A stack with
 * unknown bounds is refused. */
constexpr bool call_record_fits(uintptr_t sp,
                                uintptr_t limit,
                                uintptr_t ceiling,
                                uintptr_t record_bytes,
                                uintptr_t reserve_below) {
    if (limit == 0 || ceiling == 0) {
        return false;
    }
    if (sp > ceiling || ceiling - sp < record_bytes) {
        return false;
    }
    return sp >= limit && sp - limit >= reserve_below;
}

/* Tracks the privilege of the code that entered the outermost trap. */
struct TrapPrivilege {
    uint32_t depth = 0;
    bool entry_privileged = true;

    /* Returns true for the outermost entry. A nested entry keeps the answer. */
    constexpr bool enter(uint64_t entry_cs) {
        if (depth++ != 0) {
            return false;
        }
        entry_privileged = (entry_cs & 3U) == 0;
        return true;
    }

    constexpr void leave() {
        if (depth != 0) {
            --depth;
        }
    }

    /* Answer for code already known to run at CPL0. */
    constexpr bool privileged_at_cpl0() const {
        return depth == 0 || entry_privileged;
    }
};

/* bit0 = running at CPL3 (same meaning as ARM CONTROL.nPRIV). */
constexpr uint32_t control_register_from_cs(uint16_t cs) {
    return (cs & 3U) == 3U ? 1U : 0U;
}

inline constexpr uint64_t kCr0Mp = UINT64_C(1) << 1;
inline constexpr uint64_t kCr0Em = UINT64_C(1) << 2;
inline constexpr uint64_t kCr0Ts = UINT64_C(1) << 3;
inline constexpr uint64_t kCr4Pce = UINT64_C(1) << 8;
inline constexpr uint64_t kCr4Umip = UINT64_C(1) << 11;

/* x87 raises #NM and SSE/MMX raise #UD: FPU state is never saved or cleared,
 * so no code may use it. */
constexpr uint64_t isolate_cr0(uint64_t cr0) {
    return cr0 | kCr0Mp | kCr0Em | kCr0Ts;
}

constexpr uint64_t isolate_cr4(uint64_t cr4, bool umip_supported) {
    cr4 &= ~kCr4Pce;
    if (umip_supported) {
        cr4 |= kCr4Umip;
    }
    return cr4;
}

/* CPUID.(EAX=7,ECX=0):ECX[2]. */
constexpr bool cpuid_has_umip(uint32_t max_basic_leaf, uint32_t leaf7_ecx) {
    return max_basic_leaf >= 7U && (leaf7_ecx & (1U << 2)) != 0;
}

}  // namespace shizuku::arch::x86_64::policy

#endif  // SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_
