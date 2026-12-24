#ifndef SHIZUKU_ARCH_X86_64_CPU_HPP_
#define SHIZUKU_ARCH_X86_64_CPU_HPP_

#include <stdint.h>

#include "arch/x86_64/trap_policy.hpp"

namespace shizuku::arch::x86_64::cpu {

inline constexpr uint32_t kMsrIa32ApicBase = 0x0000001BU;
inline constexpr uint32_t kMsrIa32Efer = 0xC0000080U;

inline constexpr uint64_t kApicBaseEnable = UINT64_C(1) << 11;
inline constexpr uint32_t kMsrIa32SysenterCs = 0x00000174U;
inline constexpr uint64_t kEferSce = UINT64_C(1) << 0;
inline constexpr uint64_t kEferNxe = UINT64_C(1) << 11;
inline constexpr uint64_t kCr0Wp = UINT64_C(1) << 16;
inline constexpr uint64_t kCr4Smep = UINT64_C(1) << 20;
inline constexpr uint64_t kCr4Smap = UINT64_C(1) << 21;

struct CpuidResult {
    uint32_t eax;
    uint32_t ebx;
    uint32_t ecx;
    uint32_t edx;
};

inline CpuidResult cpuid(uint32_t leaf, uint32_t subleaf = 0) {
    CpuidResult res{};
    asm volatile("cpuid"
                 : "=a"(res.eax), "=b"(res.ebx), "=c"(res.ecx), "=d"(res.edx)
                 : "a"(leaf), "c"(subleaf));
    return res;
}

inline uint64_t rdmsr(uint32_t msr) {
    uint32_t lo = 0;
    uint32_t hi = 0;
    asm volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

inline void wrmsr(uint32_t msr, uint64_t value) {
    const uint32_t lo = static_cast<uint32_t>(value & 0xFFFFFFFFULL);
    const uint32_t hi = static_cast<uint32_t>(value >> 32);
    asm volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi));
}

inline uint64_t read_cr0() {
    uint64_t v = 0;
    asm volatile("mov %%cr0, %0" : "=r"(v));
    return v;
}

inline void write_cr0(uint64_t v) {
    asm volatile("mov %0, %%cr0" : : "r"(v) : "memory");
}

inline uint64_t read_cr2() {
    uint64_t v = 0;
    asm volatile("mov %%cr2, %0" : "=r"(v));
    return v;
}

inline uint64_t read_cr3() {
    uint64_t v = 0;
    asm volatile("mov %%cr3, %0" : "=r"(v));
    return v;
}

inline void write_cr3(uint64_t v) {
    asm volatile("mov %0, %%cr3" : : "r"(v) : "memory");
}

inline uint64_t read_cr4() {
    uint64_t v = 0;
    asm volatile("mov %%cr4, %0" : "=r"(v));
    return v;
}

inline void write_cr4(uint64_t v) {
    asm volatile("mov %0, %%cr4" : : "r"(v) : "memory");
}

inline void invlpg(uint64_t vaddr) {
    asm volatile("invlpg (%0)" : : "r"(vaddr) : "memory");
}

inline void sti() {
    asm volatile("sti" : : : "memory");
}

inline void cli() {
    asm volatile("cli" : : : "memory");
}

inline uint64_t read_rflags() {
    uint64_t v = 0;
    asm volatile("pushfq; popq %0" : "=r"(v) : : "memory");
    return v;
}

inline void hlt() {
    asm volatile("hlt" : : : "memory");
}

inline void pause() {
    asm volatile("pause");
}

inline uint64_t rdtsc() {
    uint32_t lo = 0;
    uint32_t hi = 0;
    asm volatile("lfence; rdtsc" : "=a"(lo), "=d"(hi));
    return (static_cast<uint64_t>(hi) << 32) | lo;
}

inline bool umip_supported() {
    const uint32_t max_leaf = cpuid(0).eax;
    const uint32_t leaf7_ecx = max_leaf >= 7U ? cpuid(7).ecx : 0U;
    return policy::cpuid_has_umip(max_leaf, leaf7_ecx);
}

/* No FPU/SSE for anyone, RDPMC and (with UMIP) SGDT/SIDT/SMSW/... ring0 only. */
inline void apply_user_isolation_controls() {
    write_cr0(policy::isolate_cr0(read_cr0()));
    write_cr4(policy::isolate_cr4(read_cr4(), umip_supported()));
    /* Firmware may leave SYSCALL/SYSENTER armed; either would enter CPL0 at an
     * address the kernel never set. */
    wrmsr(kMsrIa32Efer, rdmsr(kMsrIa32Efer) & ~kEferSce);
    wrmsr(kMsrIa32SysenterCs, 0);
}

}  // namespace shizuku::arch::x86_64::cpu

#endif  // SHIZUKU_ARCH_X86_64_CPU_HPP_
