#ifndef SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_
#define SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_

#include <stdint.h>

#include "arch/x86_64/trap_frame.hpp"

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

/* Everything is identity mapped below this; a smaller address is canonical. */
inline constexpr uint64_t kIdentityLimit = UINT64_C(0x100000000);
inline constexpr uint64_t kUserPageBytes = 4096;

/* May iretq take this frame? rip is checked for both rings. rsp only for CPL3:
 * a CPL0 resume does not fault on it, and a refused CALL keeps the bad rsp. */
constexpr bool exit_frame_ok(uint64_t cs, uint64_t rip, uint64_t rsp) {
    if (rip >= kIdentityLimit) {
        return false;
    }
    return (cs & 3U) == 0 || rsp < kIdentityLimit;
}

/* True when every page of [address, address + bytes) satisfies page_ok. */
template <class PageOk>
constexpr bool user_range_ok(uint64_t address, uint64_t bytes, PageOk page_ok) {
    if (address >= kIdentityLimit || bytes > kIdentityLimit - address) {
        return false;
    }
    const uint64_t end = address + bytes;
    for (uint64_t page = address & ~(kUserPageBytes - 1); bytes != 0 && page < end;
         page += kUserPageBytes) {
        if (!page_ok(page)) {
            return false;
        }
    }
    return true;
}

/* True when a NUL ends the string within max_bytes and every byte up to it is
 * in a page that satisfies page_ok. load is only called on accepted pages. */
template <class PageOk, class Load>
constexpr bool user_string_ok(uint64_t address, uint64_t max_bytes, PageOk page_ok, Load load) {
    for (uint64_t i = 0; i < max_bytes; ++i) {
        const uint64_t at = address + i;
        if (address >= kIdentityLimit || at >= kIdentityLimit) {
            return false;
        }
        if ((i == 0 || (at & (kUserPageBytes - 1)) == 0) &&
            !page_ok(at & ~(kUserPageBytes - 1))) {
            return false;
        }
        if (load(at) == 0) {
            return true;
        }
    }
    return false;
}

/* A call entry is marked in TrapFrame::vector (never read by the exit path and
 * rewritten by every trap entry) with the set of registers holding arguments. */
inline constexpr uint64_t kEntryMark = UINT64_C(1) << 63;
inline constexpr uint64_t kKeepRdi = 1U << 0;
inline constexpr uint64_t kKeepRsi = 1U << 1;
inline constexpr uint64_t kKeepRdx = 1U << 2;
inline constexpr uint64_t kKeepRcx = 1U << 3;
inline constexpr uint64_t kKeepR8 = 1U << 4;
inline constexpr uint64_t kKeepR9 = 1U << 5;

/* Zeroes every GPR that is not an argument when a marked frame enters CPL3. */
constexpr void scrub_user_entry(TrapFrame& f) {
    if ((f.vector & kEntryMark) == 0 || (f.cs & 3U) == 0) {
        return;
    }
    const uint64_t keep = f.vector;
    f.vector = 0;
    f.rax = 0;
    f.rbx = 0;
    f.rbp = 0;
    f.r10 = 0;
    f.r11 = 0;
    f.r12 = 0;
    f.r13 = 0;
    f.r14 = 0;
    f.r15 = 0;
    if ((keep & kKeepRdi) == 0) f.rdi = 0;
    if ((keep & kKeepRsi) == 0) f.rsi = 0;
    if ((keep & kKeepRdx) == 0) f.rdx = 0;
    if ((keep & kKeepRcx) == 0) f.rcx = 0;
    if ((keep & kKeepR8) == 0) f.r8 = 0;
    if ((keep & kKeepR9) == 0) f.r9 = 0;
}

}  // namespace shizuku::arch::x86_64::policy

#endif  // SHIZUKU_ARCH_X86_64_TRAP_POLICY_HPP_
