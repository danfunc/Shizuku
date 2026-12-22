// Host test of the pure decisions of the x86_64 trap path.
#include <cstdint>
#include <cstdio>

#include "arch/x86_64/trap_policy.hpp"

namespace policy = shizuku::arch::x86_64::policy;

static int failures = 0;

#define CHECK(expr)                                            \
  do {                                                         \
    if (!(expr)) {                                             \
      std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #expr); \
      ++failures;                                              \
    }                                                          \
  } while (0)

int main() {
  constexpr uintptr_t limit = 0x10000;
  constexpr uintptr_t ceiling = 0x20000;
  constexpr uintptr_t record = 64;
  constexpr uintptr_t reserve = 0x800;
  const auto fits = [](uintptr_t sp) {
    return policy::call_record_fits(sp, limit, ceiling, record, reserve);
  };

  CHECK(fits(limit + reserve));
  CHECK(fits(ceiling - record));
  // ceiling
  CHECK(!fits(ceiling - record + 1));
  CHECK(!fits(ceiling));
  CHECK(!fits(ceiling + 0x1000));
  // limit
  CHECK(!fits(limit + reserve - 1));
  CHECK(!fits(limit - 16));
  CHECK(!fits(0x1000));
  // values that would wrap an addition or a subtraction
  CHECK(!fits(0));
  CHECK(!fits(16));
  CHECK(!fits(UINTPTR_MAX));
  CHECK(!fits(UINTPTR_MAX - 63));
  CHECK(!fits(static_cast<uintptr_t>(UINT64_C(0x0000800000000000))));
  CHECK(!fits(static_cast<uintptr_t>(UINT64_C(0xFFFF800000000000))));
  // unknown bounds
  CHECK(!policy::call_record_fits(limit + reserve, 0, ceiling, record, reserve));
  CHECK(!policy::call_record_fits(limit + reserve, limit, 0, record, reserve));
  // zero-byte record (entry/return room): the ceiling itself is allowed
  CHECK(policy::call_record_fits(ceiling, limit, ceiling, 0, reserve));
  CHECK(!policy::call_record_fits(ceiling + 8, limit, ceiling, 0, reserve));

  // RFLAGS: IOPL, TF, DF, NT, AC (and VM/VIF/VIP/ID) dropped, IF forced.
  CHECK(policy::normalize_rflags(0) == 0x202);
  CHECK(policy::normalize_rflags(~UINT64_C(0)) == 0xAD7);
  CHECK(policy::normalize_rflags(0x47500) == 0x202);
  CHECK(policy::normalize_rflags(0x41) == 0x243);

  // control_register: bit0 = CPL3
  CHECK(policy::control_register_from_cs(0x08) == 0);
  CHECK(policy::control_register_from_cs(0x23) == 1);

  // Entry privilege survives a nested entry from the kernel.
  {
    policy::TrapPrivilege trap;
    CHECK(trap.privileged_at_cpl0());
    CHECK(trap.enter(0x23));
    CHECK(!trap.privileged_at_cpl0());
    CHECK(!trap.enter(0x08));  // timer on top of the syscall
    CHECK(!trap.privileged_at_cpl0());
    trap.leave();
    CHECK(!trap.privileged_at_cpl0());
    trap.leave();
    CHECK(trap.depth == 0);
    CHECK(trap.privileged_at_cpl0());
    CHECK(trap.enter(0x08));
    CHECK(trap.privileged_at_cpl0());
    trap.leave();
  }

  // CR0/CR4: MP|EM|TS set, PCE cleared, UMIP only with CPUID support.
  CHECK(policy::isolate_cr0(0x80010001) == 0x8001000F);
  CHECK(policy::isolate_cr4(0x120, false) == 0x20);
  CHECK(policy::isolate_cr4(0x120, true) == 0x820);
  CHECK(policy::cpuid_has_umip(7, 1U << 2));
  CHECK(!policy::cpuid_has_umip(6, 1U << 2));
  CHECK(!policy::cpuid_has_umip(7, 0));

  std::printf("x86_64_trap_policy_test failures=%d\n", failures);
  return failures == 0 ? 0 : 1;
}
