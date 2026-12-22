/* Stage D2: Ring 3 can trap in, faults stop only the thread, and the kernel
 * refuses user pointers it must not touch. Isolation itself is tested in D3. */
#include <cstdint>

#include "arch/x86_64/idt.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

extern "C" uintptr_t shizuku_x86_64_d2_regs_entry(uintptr_t, uintptr_t, uintptr_t,
                                                  uintptr_t, uintptr_t);
/* ORs every GPR except rdi (the argument) and rsp, as they are on method entry. */
asm(".pushsection .text.d2_regs_entry,\"ax\",@progbits\n"
    ".global shizuku_x86_64_d2_regs_entry\n"
    "shizuku_x86_64_d2_regs_entry:\n"
    "orq %rbx, %rax\n orq %rcx, %rax\n orq %rdx, %rax\n orq %rsi, %rax\n"
    "orq %rbp, %rax\n orq %r8, %rax\n orq %r9, %rax\n orq %r10, %rax\n"
    "orq %r11, %rax\n orq %r12, %rax\n orq %r13, %rax\n orq %r14, %rax\n"
    "orq %r15, %rax\n"
    "ret\n"
    ".popsection\n");

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
using shizuku::object_api;
using shizuku::object_error;

constexpr uintptr_t kWorker = shizuku::object_id::worker;

enum probe : uintptr_t {
  kTrapIn = 1,
  kCli,
  kIn,
  kMovCr,
  kHlt,
  kLgdt,
  kIntTimer,
  kIntPageFault,
  kReadTable,
  kSpin,
  kDeclareName,
  kPushStream,
};

/* What the U worker reads and writes: its registered data window. */
struct alignas(4096) Shared {
  volatile uintptr_t target;
  volatile uint32_t spin[2];
  uint16_t fake_gdtr[5];
};
Shared g_shared{};
bool g_ok = true;

uintptr_t call(object_api api, uintptr_t a1 = 0, uintptr_t a2 = 0, uintptr_t a3 = 0) {
  return ARCH::syscall(static_cast<uintptr_t>(api), a1, a2, a3).error;
}

void report(const char* name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    BOARD::diag_printf("[D2] PASS %s\n", name);
  } else {
    g_ok = false;
    BOARD::diag_printf("[D2] FAIL %s got=0x%lx want=0x%lx\n", name, got, want);
  }
}

uintptr_t d2_probe(uintptr_t selector, uintptr_t, uintptr_t, uintptr_t) {
  switch (selector) {
    case kTrapIn:
      call(object_api::YIELD);
      return ARCH::control_register();
    case kCli:
      asm volatile("cli");
      break;
    case kIn: {
      uint8_t value;
      asm volatile("inb $0x80, %0" : "=a"(value));
      break;
    }
    case kMovCr: {
      uint64_t value;
      asm volatile("movq %%cr0, %0" : "=r"(value));
      break;
    }
    case kHlt:
      asm volatile("hlt");
      break;
    case kLgdt:
      asm volatile("lgdt %0" : : "m"(g_shared.fake_gdtr));
      break;
    case kIntTimer:
      asm volatile("int $0x20");
      break;
    case kIntPageFault:
      asm volatile("int $0x0e");
      break;
    case kReadTable:
      return *reinterpret_cast<const volatile uint32_t*>(g_shared.target);
    case kSpin:
      g_shared.spin[0] = 1;
      while (g_shared.spin[1] == 0) {
      }
      return 0;
    case kDeclareName:
      return call(object_api::DECLARE_NAME, g_shared.target);
    case kPushStream:
      return call(object_api::STREAM_PUSH_N, 0, g_shared.target);
    default:
      break;
  }
  return 0;
}

bool create_worker(uintptr_t entry, uintptr_t flags) {
  const uintptr_t error = call(object_api::CREATE_OBJECT, kWorker, entry,
                               flags | shizuku::OBJECT_REPLACE);
  if (error != static_cast<uintptr_t>(object_error::OK)) {
    report("create worker", false, error, 0);
    return false;
  }
  return true;
}

/* Spawns the worker and yields until it is stopped with `status`. An address of
 * 0 in `want_address` means the address is not checked. */
void expect_fault(const char* name, uintptr_t selector, uint32_t status,
                  uintptr_t want_address) {
  const uint32_t before = shizuku::kernel_instance.faults().count;
  const auto spawned = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN),
                                     kWorker, 0, selector);
  if (spawned.error != static_cast<uintptr_t>(object_error::OK)) {
    report(name, false, spawned.error, 0);
    return;
  }
  for (uint32_t guard = 0;
       guard < 200 && shizuku::kernel_instance.faults().count == before; ++guard)
    call(object_api::YIELD);
  const auto& record = shizuku::kernel_instance.faults();
  const bool stopped = record.count == before + 1 && record.thread == spawned.value;
  const bool address_ok = want_address == 0 || record.address == want_address;
  report(name, stopped && record.status == status && address_ok,
         address_ok ? static_cast<unsigned long>(record.status)
                    : static_cast<unsigned long>(record.address),
         address_ok ? status : static_cast<unsigned long>(want_address));
}

void check_preempt() {
  g_shared.spin[0] = 0;
  g_shared.spin[1] = 0;
  const auto spawned = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN),
                                     kWorker, 0, kSpin);
  const auto g1 = ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR),
                                spawned.value, 2000u * BOARD::cycles_per_us());
  const bool expired = spawned.error == 0 && g1.error == 0 && g1.value == 0 &&
                       g_shared.spin[0] == 1;
  g_shared.spin[1] = 1;
  const auto g2 = ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR),
                                spawned.value, 10000u * BOARD::cycles_per_us());
  report("timer takes the CPU from a U loop",
         expired && g2.error == 0 && g2.value == 1, g1.value, 0);
}

/* CALL_METHOD with junk in every register that is not an ABI input. */
uintptr_t call_with_junk_registers() {
  register uintptr_t r_rdi asm("rdi") = static_cast<uintptr_t>(object_api::CALL_METHOD);
  register uintptr_t r_rsi asm("rsi") = kWorker;
  register uintptr_t r_rdx asm("rdx") = 0;
  register uintptr_t r_r10 asm("r10") = 0;
  register uintptr_t r_r8 asm("r8") = 0x5A5A5A5Au;
  register uintptr_t r_rax asm("rax");
  asm volatile(
      "movq %%rsp, %%rcx\n"
      "subq $80, %%rsp\n"
      "andq $-16, %%rsp\n"
      "movq %%rbp, 64(%%rsp)\n"
      "movq %%rcx, 72(%%rsp)\n"
      "movl $0x5A5A5A5A, %%ebx\n"
      "movq %%rbx, %%rbp\n movq %%rbx, %%rcx\n movq %%rbx, %%r9\n"
      "movq %%rbx, %%r11\n movq %%rbx, %%r12\n movq %%rbx, %%r13\n"
      "movq %%rbx, %%r14\n movq %%rbx, %%r15\n"
      "int $0x80\n"
      "movq 64(%%rsp), %%rbp\n"
      "movq 72(%%rsp), %%rsp\n"
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10), "+r"(r_r8)
      :
      : "rcx", "rbx", "r9", "r11", "r12", "r13", "r14", "r15", "cc", "memory");
  return r_rax == 0 ? r_rdx : ~uintptr_t{0} - r_rax;
}

void expect_refused(const char* name, uintptr_t selector, uintptr_t address,
                    object_error want) {
  g_shared.target = address;
  const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                 kWorker, 0, selector);
  report(name, got.error == 0 && got.value == static_cast<uintptr_t>(want),
         got.value, static_cast<unsigned long>(want));
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d2_selftests() {
  const uintptr_t entry = shizuku::method_entry<ARCH, &d2_probe>();
  const uintptr_t table = ARCH::forbidden_probe_address();
  g_ok = true;

  if (!create_worker(entry, shizuku::OBJECT_UNPRIVILEGED)) return false;
  if (!shizuku::register_data_bounds<ARCH>(
          kWorker, reinterpret_cast<uintptr_t>(&g_shared),
          reinterpret_cast<uintptr_t>(&g_shared) + sizeof(g_shared))) {
    report("register worker window", false, 0, 1);
    return false;
  }
  const auto in = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                kWorker, 0, kTrapIn);
  report("U traps in through int 0x80 and returns",
         in.error == 0 && (in.value & 1u) == 1u, in.value, 1);

  /* status = vector << 16 | error code. An int n refused by a DPL0 gate has
   * error code n * 8 + 2. */
  expect_fault("cli in U is #GP", kCli, 13u << 16, 0);
  expect_fault("in in U is #GP", kIn, 13u << 16, 0);
  expect_fault("mov from cr0 in U is #GP", kMovCr, 13u << 16, 0);
  expect_fault("hlt in U is #GP", kHlt, 13u << 16, 0);
  expect_fault("lgdt in U is #GP", kLgdt, 13u << 16, 0);
  expect_fault("int to the timer vector is #GP", kIntTimer, (13u << 16) | 0x102u, 0);
  expect_fault("int to an exception vector is #GP", kIntPageFault, (13u << 16) | 0x72u, 0);
  g_shared.target = table;
  expect_fault("U read of a kernel table is #PF at that address", kReadTable,
               (14u << 16) | 5u, table);

  constexpr uintptr_t kNonCanonical = UINT64_C(0x0000800000000000);
  if (create_worker(kNonCanonical, shizuku::OBJECT_UNPRIVILEGED))
    expect_fault("a non-canonical rip never reaches iretq", 0, 0xFFu << 16,
                 kNonCanonical);

  if (!create_worker(entry, shizuku::OBJECT_UNPRIVILEGED)) return false;
  check_preempt();

  const uintptr_t regs = reinterpret_cast<uintptr_t>(&shizuku_x86_64_d2_regs_entry);
  if (create_worker(regs, shizuku::OBJECT_UNPRIVILEGED)) {
    const uintptr_t seen = call_with_junk_registers();
    report("a U callee sees no caller registers", seen == 0, seen, 0);
  }
  if (create_worker(regs, 0)) {
    const uintptr_t seen = call_with_junk_registers();
    report("control: a privileged callee sees them", seen != 0 && seen < (UINT64_C(1) << 32),
           seen, 0x5A5A5A5Au);
  }

  if (!create_worker(entry, shizuku::OBJECT_UNPRIVILEGED)) return false;
  expect_refused("name in a kernel table is refused", kDeclareName, table,
                 object_error::BAD_OBJECT);
  expect_refused("name in the IDT is refused", kDeclareName,
                 shizuku::arch::x86_64::idt::table_address(), object_error::BAD_OBJECT);
  expect_refused("unmapped name is refused", kDeclareName, 0x10, object_error::BAD_OBJECT);
  expect_refused("non-canonical name is refused", kDeclareName, kNonCanonical,
                 object_error::BAD_OBJECT);
  expect_refused("name wrapping the address space is refused", kDeclareName,
                 ~uintptr_t{0} - 7u, object_error::BAD_OBJECT);
  expect_refused("stream request in a kernel table is refused", kPushStream, table,
                 object_error::BAD_STREAM);
  expect_refused("name in user memory is accepted", kDeclareName,
                 reinterpret_cast<uintptr_t>("d2_worker"), object_error::OK);
  return g_ok;
}
