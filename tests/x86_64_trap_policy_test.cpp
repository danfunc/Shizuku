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

  // Exit frame: rip below 4 GiB for both rings, rsp only for CPL3.
  CHECK(policy::exit_frame_ok(0x23, 0x200000, 0x300000));
  CHECK(policy::exit_frame_ok(0x23, 0xFFFFFFFF, 0xFFFFFFFF));
  CHECK(!policy::exit_frame_ok(0x23, 0x100000000, 0x300000));
  CHECK(!policy::exit_frame_ok(0x08, 0x0000800000000000, 0x300000));
  CHECK(!policy::exit_frame_ok(0x23, 0x200000, 0x100000000));
  CHECK(policy::exit_frame_ok(0x08, 0x200000, 0x100000000));

  // User range: pages [0x1000, 0x3000) are allowed.
  {
    const auto ok = [](uint64_t page) { return page == 0x1000 || page == 0x2000; };
    CHECK(policy::user_range_ok(0x1000, 0x2000, ok));
    CHECK(policy::user_range_ok(0x1FFC, 8, ok));
    CHECK(policy::user_range_ok(0x2FFF, 1, ok));
    CHECK(!policy::user_range_ok(0x2FFF, 2, ok));  // ends in a refused page
    CHECK(!policy::user_range_ok(0x0FFF, 2, ok));  // starts in a refused page
    CHECK(!policy::user_range_ok(0x1000, ~uint64_t{0}, ok));
    CHECK(!policy::user_range_ok(~uint64_t{0} - 7, 16, ok));
    const auto all = [](uint64_t) { return true; };
    CHECK(!policy::user_range_ok(0x0000800000000000, 1, all));
    CHECK(!policy::user_range_ok(0x100000000, 0, all));
    CHECK(!policy::user_range_ok(0xFFFFFFFF, 2, all));
    CHECK(policy::user_range_ok(0xFFFFFFFF, 1, all));
  }

  // User string: NUL within the limit and in allowed pages.
  {
    const auto ok = [](uint64_t page) { return page == 0x1000; };
    const auto nul_at = [](uint64_t end) {
      return [end](uint64_t at) { return at == end ? '\0' : 'a'; };
    };
    CHECK(policy::user_string_ok(0x1000, 16, ok, nul_at(0x1003)));
    CHECK(policy::user_string_ok(0x1FFC, 16, ok, nul_at(0x1FFF)));
    CHECK(!policy::user_string_ok(0x1FFC, 16, ok, nul_at(0x2000)));
    CHECK(!policy::user_string_ok(0x1000, 4, ok, nul_at(0x1004)));
    CHECK(!policy::user_string_ok(0x5000, 16, ok, nul_at(0x5000)));
    const auto all = [](uint64_t) { return true; };
    CHECK(!policy::user_string_ok(~uint64_t{0} - 1, 16, all, nul_at(0)));
  }

  // U entry scrub: only marked CPL3 frames, only non-argument registers.
  {
    shizuku::arch::x86_64::TrapFrame f{};
    const auto fill = [&f](uint64_t cs, uint64_t vector) {
      f = {};
      f.rax = f.rbx = f.rcx = f.rdx = f.rsi = f.rdi = f.rbp = 1;
      f.r8 = f.r9 = f.r10 = f.r11 = f.r12 = f.r13 = f.r14 = f.r15 = 1;
      f.cs = cs;
      f.vector = vector;
    };
    fill(0x23, policy::kEntryMark | policy::kKeepRdi | policy::kKeepR8);
    policy::scrub_user_entry(f);
    CHECK(f.rdi == 1 && f.r8 == 1);
    CHECK((f.rax | f.rbx | f.rcx | f.rdx | f.rsi | f.rbp | f.r9 | f.r10 | f.r11 |
           f.r12 | f.r13 | f.r14 | f.r15) == 0);
    CHECK(f.vector == 0);
    fill(0x08, policy::kEntryMark);
    policy::scrub_user_entry(f);
    CHECK(f.rbx == 1 && f.r15 == 1);
    fill(0x23, 0x80);  // an ordinary syscall return
    policy::scrub_user_entry(f);
    CHECK(f.rbx == 1 && f.r15 == 1);
  }

  {  // object windows: whole pages inside the data sections, never rounded
    constexpr uint64_t lo = 0x200000, hi = 0x300000, deny_lo = 0x210000,
                       deny_hi = 0x212000;
    const auto ok = [](uint64_t base, uint64_t limit) {
      return policy::window_ok(base, limit, lo, hi, deny_lo, deny_hi);
    };
    CHECK(ok(0x200000, 0x201000));
    CHECK(ok(0x2FF000, 0x300000));
    CHECK(!ok(0x200010, 0x202000));  // unaligned base
    CHECK(!ok(0x200000, 0x201008));  // unaligned limit
    CHECK(!ok(0x201000, 0x201000));  // empty
    CHECK(!ok(0x202000, 0x201000));  // inverted
    CHECK(!ok(0x1FF000, 0x201000));  // starts below the sections
    CHECK(!ok(0x2FF000, 0x301000));  // ends above them
    CHECK(ok(0x20F000, 0x210000));   // touches the denied range
    CHECK(ok(0x212000, 0x213000));
    CHECK(!ok(0x20F000, 0x211000));  // overlaps its start
    CHECK(!ok(0x211000, 0x213000));  // overlaps its end
    CHECK(!ok(0x200000, 0x220000));  // contains it
    CHECK(!policy::window_ok(0xFFFFF000u, UINT64_C(0x100001000), 0, ~uint64_t{0}, 0, 0));
    CHECK(!policy::window_ok(~uint64_t{0xFFF}, 0, 0, ~uint64_t{0}, 0, 0));  // wraps
  }
  {  // GRANT_REGION passes an inclusive limit
    CHECK(policy::grant_representable(0x1000, 0x1FFF));
    CHECK(policy::grant_representable(0x1234, 0));  // revoke
    CHECK(!policy::grant_representable(0x1000, 0x1FFE));
    CHECK(!policy::grant_representable(0x1008, 0x1FFF));
    CHECK(!policy::grant_representable(0x2000, 0x1FFF));
    CHECK(!policy::grant_representable(0x1000, UINT64_MAX));
    constexpr policy::Window stack{0x400000, 0x410000, true};
    CHECK((policy::grant_window(0x3FF000, 0x3FFFFF, stack) ==
           policy::Window{0x3FF000, 0x400000, false}));
    CHECK(policy::grant_window(0x3FF000, 0x400FFF, stack) == policy::Window{});  // over the stack
    CHECK(policy::grant_window(0x40F000, 0x40FFFF, stack) == policy::Window{});
    CHECK(policy::grant_window(0x1000, 0, stack) == policy::Window{});
  }
  {  // an unprivileged callee stack ends on the page below the caller's sp
    CHECK(policy::stack_window_top(0x405000) == 0x405000);
    CHECK(policy::stack_window_top(0x405001) == 0x405000);
    CHECK(policy::stack_window_top(0x405FF8) == 0x405000);
    CHECK(policy::stack_window_top(0x404FFF) == 0x404000);
  }
  {  // what the kernel may touch for CPL3
    constexpr policy::Window shared{0x200000, 0x220000, false};
    policy::WindowSet set;
    set.stack = {0x400000, 0x401000, true};
    set.data = {0x300000, 0x301000, true};
    set.grant = {0x500000, 0x501000, false};
    CHECK(policy::caller_page_ok(set, shared, 0x200000, false));
    CHECK(!policy::caller_page_ok(set, shared, 0x200000, true));
    CHECK(policy::caller_page_ok(set, shared, 0x300000, true));
    CHECK(policy::caller_page_ok(set, shared, 0x400000, true));
    CHECK(!policy::caller_page_ok(set, shared, 0x301000, false));  // one past data
    CHECK(!policy::caller_page_ok(set, shared, 0x2FF000, false));
    CHECK(!policy::caller_page_ok(set, shared, 0x500000, false));  // grant is left out
    CHECK(!policy::caller_page_ok(policy::WindowSet{}, shared, 0x300000, false));
  }

  std::printf("x86_64_trap_policy_test failures=%d\n", failures);
  return failures == 0 ? 0 : 1;
}
