/* Stage D5: privileged instructions, the MMIO window, the grant at trap entry,
 * and what one activation can still see of another. */
#include <cstdint>

#include "arch/x86_64/paging.hpp"
#include "boards/x86_64_qemu/selftest_setup.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

extern "C" void (*shizuku_x86_64_dispatch_probe)();

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
using shizuku::object_api;
using shizuku::object_error;
namespace paging = shizuku::arch::x86_64::paging;

/* P is privileged; C is its unprivileged child. A is unprivileged and calls its
 * unprivileged child B. */
namespace setup = shizuku::x86_64_selftest;
constexpr setup::object_set kObjects = setup::kD5Objects;
constexpr uintptr_t kP = kObjects.p;
constexpr uintptr_t kA = kObjects.a;
constexpr uintptr_t kB = kObjects.b;
constexpr uintptr_t kC = kObjects.c;
static_assert(kB < ARCH::kMaxObjectWindows);

/* The last page below 4 GiB is the firmware flash: a device range with stable,
 * non-zero contents (the reset vector). Only ever read. */
constexpr uintptr_t kMmioPage = 0xFFFFF000u;
constexpr uintptr_t kResetVector = 0xFFFFFFF0u;

constexpr uint32_t kGp = 13u << 16;
constexpr uint32_t kUserRead = (14u << 16) | 0x05u;

constexpr uintptr_t kMarker = 0x5EC0FFEEu;
constexpr uintptr_t kJunk = 0x5A5A5A5Au;

enum selector : uintptr_t {
  kCli, kIn, kHlt, kInt3, kPopf, kRead, kLeaveJunk, kLeaveStack,
  kRegistersFrom, kStackFrom, kGrantAcrossTrap, kMakeChild = 0x1000,
  /* P passes the rest of the selector to C: only a parent may call C. */
  kViaChild = 0x2000,
};

struct alignas(4096) Box {
  volatile uintptr_t callee, address, residue, before, after;
};
Box g_box{};
struct alignas(4096) Granted {
  volatile uint32_t word;
};
Granted g_granted{};
bool g_ok = true;

uintptr_t addr(const volatile void* p) { return reinterpret_cast<uintptr_t>(p); }

/* CALL_METHOD(target, 0, arg), then r9 | r11 as they arrive. */
uintptr_t registers_after_call(uintptr_t target, uintptr_t arg) {
  register uintptr_t r_rdi asm("rdi") = static_cast<uintptr_t>(object_api::CALL_METHOD);
  register uintptr_t r_rsi asm("rsi") = target;
  register uintptr_t r_rdx asm("rdx") = 0;
  register uintptr_t r_r10 asm("r10") = arg;
  register uintptr_t r_r8 asm("r8") = 0;
  register uintptr_t r_r9 asm("r9") = 0;
  register uintptr_t r_r11 asm("r11") = 0;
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
      : "=r"(r_rax), "+r"(r_rdi), "+r"(r_rsi), "+r"(r_rdx), "+r"(r_r10), "+r"(r_r8),
        "+r"(r_r9), "+r"(r_r11)
      :
      : "rcx", "rbx", "r12", "r13", "r14", "r15", "cc", "memory");
  return r_rax == 0 ? (r_r9 | r_r11) : ~uintptr_t{0};
}

/* Writes a marker well below the entry sp and publishes where. */
[[gnu::noinline]] void leave_on_stack() {
  volatile uintptr_t pad[64];
  pad[0] = kMarker;
  g_box.residue = addr(&pad[0]);
}

uintptr_t d5_entry(uintptr_t arg, uintptr_t, uintptr_t, uintptr_t) {
  if ((arg & kMakeChild) != 0) {
    const auto step = setup::setup_step(kObjects, arg & 0xFF);
    return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), step.id,
                         shizuku::method_entry<ARCH, &d5_entry>(), step.flags)
        .error;
  }
  if ((arg & kViaChild) != 0) {
    const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), kC, 0,
                                   arg & ~static_cast<uintptr_t>(kViaChild));
    return got.error == 0 ? got.value : ~uintptr_t{0};
  }
  switch (arg) {
    case kCli:
      asm volatile("cli");
      break;
    case kIn: {
      uint8_t value;
      asm volatile("inb $0x71, %0" : "=a"(value));
      return value;
    }
    case kHlt:
      asm volatile("hlt");
      break;
    case kInt3:
      asm volatile("int3");
      break;
    case kPopf: {
      uintptr_t flags;
      asm volatile(
          "pushfq\n popq %0\n orq $0x3000, %0\n andq $~0x200, %0\n"
          "pushq %0\n popfq\n pushfq\n popq %0\n"
          : "=r"(flags)
          :
          : "cc", "memory");
      return flags & 0x3200u;
    }
    case kRead:
      return *reinterpret_cast<const volatile uint32_t*>(g_box.address);
    case kLeaveJunk:
      asm volatile("movq %0, %%r9\n movq %0, %%r11\n" ::"r"(kJunk) : "r9", "r11");
      break;
    case kLeaveStack:
      leave_on_stack();
      break;
    case kRegistersFrom:
      return registers_after_call(g_box.callee, kLeaveJunk);
    case kStackFrom: {
      ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), g_box.callee, 0,
                    kLeaveStack);
      return *reinterpret_cast<const volatile uintptr_t*>(g_box.residue);
    }
    case kGrantAcrossTrap:
      g_box.before = g_granted.word;
      /* Any trap: the dispatch probe writes the granted page inside it. */
      ARCH::syscall(static_cast<uintptr_t>(object_api::GET_CURRENT_OBJECT));
      g_box.after = g_granted.word;
      break;
    default:
      break;
  }
  return 0;
}

void report(const char* name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    BOARD::diag_printf("[D5] PASS %s\n", name);
  } else {
    g_ok = false;
    BOARD::diag_printf("[D5] FAIL %s got=0x%lx want=0x%lx\n", name, got, want);
  }
}

void expect_value(const char* name, uintptr_t object, uintptr_t arg, uintptr_t want) {
  const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), object, 0, arg);
  report(name, got.error == 0 && got.value == want, got.value, want);
}

/* address 0: not checked (#GP has none). */
void expect_fault(const char* name, uintptr_t object, uintptr_t arg, uint32_t status,
                  uintptr_t address) {
  const uint32_t before = shizuku::kernel_instance.faults().count;
  const auto spawned = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), object, 0, arg);
  for (uint32_t i = 0; spawned.error == 0 && i < 10 &&
                       shizuku::kernel_instance.faults().count == before; ++i)
    ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR), spawned.value,
                  2000u * BOARD::cycles_per_us());
  const auto& record = shizuku::kernel_instance.faults();
  const bool stopped = spawned.error == 0 && record.count == before + 1 &&
                       record.thread == spawned.value;
  const bool address_ok = address == 0 || record.address == address;
  /* Returns the stopped thread's slot and stack. */
  if (stopped) ARCH::syscall(static_cast<uintptr_t>(object_api::YIELD));
  report(name, stopped && address_ok && record.status == status,
         address_ok ? record.status : record.address, address_ok ? status : address);
}

uint64_t shared_pages() {
  const auto& s = paging::kernel_sections();
  return (s.text_end - s.text_start + s.rodata_end - s.rodata_start) / 4096u;
}

bool mmio_window(uintptr_t object, uintptr_t base) {
  shizuku::object_bounds bounds{};
  bounds.data = {addr(&g_box), addr(&g_box) + sizeof(g_box)};
  bounds.mmio = {base, base + 4096};
  bounds.attributes = shizuku::BOUNDS_DEVICE_ACCESS;
  return ARCH::bounds_table::set(object, bounds) == shizuku::bounds_error::OK;
}

bool data_window(uintptr_t object) {
  return shizuku::register_data_bounds<ARCH>(object, addr(&g_box), addr(&g_box) + sizeof(g_box));
}

void check_instructions() {
  expect_fault("U cli is #GP", kA, kCli, kGp, 0);
  expect_fault("U in is #GP", kA, kIn, kGp, 0);
  expect_fault("U hlt is #GP", kA, kHlt, kGp, 0);
  expect_fault("U int3 is #GP on vector 3", kA, kInt3, kGp | (3u * 8u + 2u), 0);
  /* popfq at CPL3 leaves IOPL and IF alone. */
  expect_value("U popfq cannot raise IOPL or clear IF", kA, kPopf, 0x200);
}

void check_mmio() {
  paging::PageAttrs attrs;
  attrs.writable = true;
  attrs.cache = paging::CacheMode::Uncacheable;
  const bool mapped = paging::is_mapped(kMmioPage)
                          ? paging::set_page_attrs(kMmioPage, attrs)
                          : paging::map_page(kMmioPage, kMmioPage, attrs);
  const uint32_t device = mapped ? *reinterpret_cast<const volatile uint32_t*>(kResetVector) : 0;
  report("the device page is mapped and not blank", device != 0 && device != 0xFFFFFFFFu,
         device, 1);
  if (!mapped) return;
  g_box.address = kResetVector;
  expect_fault("U read of an unregistered device page faults", kA, kRead, kUserRead,
               kResetVector);
  report("register the MMIO window", mmio_window(kA, kMmioPage), 0, 1);
  expect_value("U reads its MMIO window", kA, kRead, device);
  report("the device page stays uncached after it was opened and closed",
         paging::uncached_page(kMmioPage), 0, 1);
  report("the device page is closed again",
         paging::count_user_pages() == shared_pages(), paging::count_user_pages(),
         shared_pages());
  expect_fault("another object cannot read that window", kB, kRead, kUserRead, kResetVector);
  report("an interrupt controller page is refused", !mmio_window(kA, 0xFEE00000u), 1, 0);
  report("drop the MMIO window", data_window(kA), 0, 1);
  expect_fault("a dropped MMIO window faults", kA, kRead, kUserRead, kResetVector);
}

void write_granted_page() { g_granted.word = g_granted.word + 1; }

void check_grant_entry() {
  g_granted.word = 70;
  g_box.before = 0;
  g_box.after = 0;
  const uintptr_t base = addr(&g_granted);
  const bool granted = ARCH::syscall(static_cast<uintptr_t>(object_api::GRANT_REGION), kA,
                                     base, base + 4095)
                           .error == 0;
  /* Without the close at trap entry the kernel takes a #PF here and panics. */
  shizuku_x86_64_dispatch_probe = write_granted_page;
  ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), kA, 0, kGrantAcrossTrap);
  shizuku_x86_64_dispatch_probe = nullptr;
  report("the kernel writes a granted page inside the grantee's trap",
         granted && g_box.before >= 70 && g_box.after > g_box.before, g_box.after,
         g_box.before + 1);
  ARCH::syscall(static_cast<uintptr_t>(object_api::GRANT_REGION), kA, 0, 0);
}

void check_residue() {
  g_box.callee = kP;
  expect_value("registers of a privileged callee do not reach a U caller", kP,
               kViaChild | kRegistersFrom, 0);
  /* The next three are leaks the design keeps for now; they record it. */
  g_box.callee = kB;
  expect_value("recorded leak: registers of a U callee reach its U caller", kA,
               kRegistersFrom, kJunk);
  expect_value("recorded leak: a U callee's stack is readable by its U caller", kA,
               kStackFrom, kMarker);
  g_box.callee = kP;
  expect_value("recorded leak: a privileged callee's stack is readable by its U caller", kP,
               kViaChild | kStackFrom, kMarker);
}

/* Every setup step is tried; each failure names the step and both errors. */
bool set_up() {
  bool ok = true;
  for (uint32_t i = 0; i < setup::kSetupSteps; ++i) {
    const auto step = setup::setup_step(kObjects, i);
    uintptr_t call_error = 0, create_error = 0;
    if (step.creator == setup::kBySelftest) {
      create_error = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), step.id,
                                   shizuku::method_entry<ARCH, &d5_entry>(), step.flags)
                         .error;
    } else {
      const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD),
                                     step.creator, 0, kMakeChild | i);
      call_error = got.error;
      create_error = got.value;
    }
    if (call_error != 0 || create_error != 0) {
      ok = false;
      BOARD::diag_printf("[D5] FAIL setup step %lu object %lu: call=0x%lx create=0x%lx\n",
                         static_cast<unsigned long>(i), static_cast<unsigned long>(step.id),
                         static_cast<unsigned long>(call_error),
                         static_cast<unsigned long>(create_error));
    }
  }
  for (const uintptr_t id : {kA, kB, kC}) {
    if (!data_window(id)) {
      ok = false;
      BOARD::diag_printf("[D5] FAIL setup window of object %lu\n",
                         static_cast<unsigned long>(id));
    }
  }
  return ok;
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d5_selftests() {
  if (!set_up()) {
    g_ok = false;
    return false;
  }
  check_instructions();
  check_mmio();
  check_grant_entry();
  check_residue();
  return g_ok;
}
