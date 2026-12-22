#ifndef SHIZUKU_ARCH_X86_64_ABI_HPP_
#define SHIZUKU_ARCH_X86_64_ABI_HPP_

#include <cstdint>

namespace shizuku::x86_64_abi {

/* Space reserved on caller stack below %rsp before int $0x80:
 *   [rsp + 0,  rsp + 64): kernel call record slot (>= sizeof(stack_call_record) = 48)
 *   [rsp + 64, rsp + 72): saved caller %rbp
 *   [rsp + 72, rsp + 80): saved original caller %rsp */
inline constexpr unsigned CALL_RECORD_BYTES = 64;
inline constexpr unsigned ECALL_RESERVE_BYTES = 80;

struct call_result {
  uintptr_t error;
  uintptr_t value;
};

struct time_result {
  uintptr_t error;
  uintptr_t value;
  uintptr_t value_high;
};

/* Syscall ABI (leaves rcx/r11 free for future SYSCALL/SYSRET swap):
 *   Inputs:  rdi=a0, rsi=a1, rdx=a2, r10=a3, r8=a4 (8-arg adds r9=a5, r12=a6, r13=a7)
 *   Outputs: rax=error, rdx=value (GET_TIME_US: rdx=low32, rsi=high32) */
[[gnu::always_inline]] inline call_result syscall5(uintptr_t a0,
                                                   uintptr_t a1,
                                                   uintptr_t a2,
                                                   uintptr_t a3,
                                                   uintptr_t a4) {
  register uintptr_t r_rdi asm("rdi") = a0;
  register uintptr_t r_rsi asm("rsi") = a1;
  register uintptr_t r_rdx asm("rdx") = a2;
  register uintptr_t r_r10 asm("r10") = a3;
  register uintptr_t r_r8 asm("r8") = a4;
  register uintptr_t r_rax asm("rax");
  asm volatile(
      "movq %%rsp, %%rcx\n"
      "subq $80, %%rsp\n"
      "andq $-16, %%rsp\n"
      "movq %%rbp, 64(%%rsp)\n"
      "movq %%rcx, 72(%%rsp)\n"
      "int $0x80\n"
      "movq 64(%%rsp), %%rbp\n"
      "movq 72(%%rsp), %%rsp\n"
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10), "+r"(r_r8)
      :
      : "rcx", "rbx", "r9", "r11", "r12", "r13", "r14", "r15", "cc", "memory");
  return {r_rax, r_rdx};
}

[[gnu::always_inline]] inline call_result syscall8(uintptr_t a0,
                                                   uintptr_t a1,
                                                   uintptr_t a2,
                                                   uintptr_t a3,
                                                   uintptr_t a4,
                                                   uintptr_t a5,
                                                   uintptr_t a6,
                                                   uintptr_t a7) {
  register uintptr_t r_rdi asm("rdi") = a0;
  register uintptr_t r_rsi asm("rsi") = a1;
  register uintptr_t r_rdx asm("rdx") = a2;
  register uintptr_t r_r10 asm("r10") = a3;
  register uintptr_t r_r8 asm("r8") = a4;
  register uintptr_t r_r9 asm("r9") = a5;
  register uintptr_t r_r12 asm("r12") = a6;
  register uintptr_t r_r13 asm("r13") = a7;
  register uintptr_t r_rax asm("rax");
  asm volatile(
      "movq %%rsp, %%rcx\n"
      "subq $80, %%rsp\n"
      "andq $-16, %%rsp\n"
      "movq %%rbp, 64(%%rsp)\n"
      "movq %%rcx, 72(%%rsp)\n"
      "int $0x80\n"
      "movq 64(%%rsp), %%rbp\n"
      "movq 72(%%rsp), %%rsp\n"
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10),
        "+r"(r_r8), "+r"(r_r9), "+r"(r_r12), "+r"(r_r13)
      :
      : "rcx", "rbx", "r11", "r14", "r15", "cc", "memory");
  return {r_rax, r_rdx};
}

[[gnu::always_inline]] inline time_result syscall_time(uintptr_t a0) {
  register uintptr_t r_rdi asm("rdi") = a0;
  register uintptr_t r_rsi asm("rsi") = 0;
  register uintptr_t r_rdx asm("rdx") = 0;
  register uintptr_t r_r10 asm("r10") = 0;
  register uintptr_t r_r8 asm("r8") = 0;
  register uintptr_t r_rax asm("rax");
  asm volatile(
      "movq %%rsp, %%rcx\n"
      "subq $80, %%rsp\n"
      "andq $-16, %%rsp\n"
      "movq %%rbp, 64(%%rsp)\n"
      "movq %%rcx, 72(%%rsp)\n"
      "int $0x80\n"
      "movq 64(%%rsp), %%rbp\n"
      "movq 72(%%rsp), %%rsp\n"
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10), "+r"(r_r8)
      :
      : "rcx", "rbx", "r9", "r11", "r12", "r13", "r14", "r15", "cc", "memory");
  return {r_rax, r_rdx, r_rsi};
}

}  // namespace shizuku::x86_64_abi

#endif  // SHIZUKU_ARCH_X86_64_ABI_HPP_
