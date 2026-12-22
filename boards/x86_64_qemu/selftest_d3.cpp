/* Stage D3: Ring 3 reaches text, rodata, the running object's windows and the
 * running thread's stack, and nothing else. */
#include <cstdint>

#include "arch/x86_64/paging.hpp"
#include "boards/x86_64_qemu/x86_64_qemu.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"
#include "shizuku/method_entry.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_ids.hpp"

namespace {

using ARCH = shizuku::ARCH;
using BOARD = shizuku::boards::x86_64_qemu;
using shizuku::object_api;
using shizuku::object_error;
namespace paging = shizuku::arch::x86_64::paging;

constexpr uintptr_t kWorker = shizuku::object_id::worker;
constexpr uintptr_t kOther = shizuku::object_id::win_b;

/* #PF as fault_info::status: vector 14, error code P=1 W=2 U=4 I=16. */
constexpr uint32_t kUserRead = (14u << 16) | 0x05u;
constexpr uint32_t kUserWrite = (14u << 16) | 0x07u;
constexpr uint32_t kUserFetch = (14u << 16) | 0x15u;

struct alignas(4096) Page {
  volatile uint32_t word;
  volatile uintptr_t mailbox[2];
  uint8_t code[4];
  char name[8];
};
Page g_mine{}, g_next{}, g_other{}, g_grant{};
/* In no window. */
Page g_secret{};
bool g_ok = true;

uintptr_t addr(const volatile void* p) { return reinterpret_cast<uintptr_t>(p); }

uintptr_t read_entry(uintptr_t at, uintptr_t, uintptr_t, uintptr_t) {
  return *reinterpret_cast<const volatile uint32_t*>(at);
}
uintptr_t write_entry(uintptr_t at, uintptr_t, uintptr_t, uintptr_t) {
  *reinterpret_cast<volatile uint32_t*>(at) = 0x1234u;
  return *reinterpret_cast<const volatile uint32_t*>(at);
}
uintptr_t exec_entry(uintptr_t at, uintptr_t, uintptr_t, uintptr_t) {
  reinterpret_cast<void (*)()>(at)();
  return 0;
}
/* Publishes the address of a local, then spins until released. */
uintptr_t publish_entry(uintptr_t mailbox, uintptr_t, uintptr_t, uintptr_t) {
  auto* box = reinterpret_cast<volatile uintptr_t*>(mailbox);
  volatile uint32_t local = 0x57AC;
  box[0] = addr(&local);
  while (box[1] == 0) {
  }
  return local;
}
uintptr_t name_entry(uintptr_t name, uintptr_t, uintptr_t, uintptr_t) {
  return ARCH::syscall(static_cast<uintptr_t>(object_api::DECLARE_NAME), name).error;
}
uintptr_t create_privileged_entry(uintptr_t id, uintptr_t, uintptr_t, uintptr_t) {
  return ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), id,
                       shizuku::method_entry<ARCH, &read_entry>(), 0)
      .error;
}

void report(const char* name, bool ok, unsigned long got, unsigned long want) {
  if (ok) {
    BOARD::diag_printf("[D3] PASS %s\n", name);
  } else {
    g_ok = false;
    BOARD::diag_printf("[D3] FAIL %s got=0x%lx want=0x%lx\n", name, got, want);
  }
}

bool create(uintptr_t id, uintptr_t entry) {
  const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CREATE_OBJECT), id,
                                 entry, shizuku::OBJECT_UNPRIVILEGED | shizuku::OBJECT_REPLACE);
  if (got.error != static_cast<uintptr_t>(object_error::OK)) {
    report("create object", false, got.error, 0);
    return false;
  }
  return true;
}

bool window(uintptr_t id, const Page& page) {
  return shizuku::register_data_bounds<ARCH>(id, addr(&page), addr(&page) + sizeof(page));
}

/* A CALL that must come back with `want`. */
void expect_value(const char* name, uintptr_t id, uintptr_t arg, uintptr_t want) {
  const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::CALL_METHOD), id, 0, arg);
  report(name, got.error == 0 && got.value == want, got.value, want);
}

uintptr_t spawn(uintptr_t id, uintptr_t arg) {
  const auto got = ARCH::syscall(static_cast<uintptr_t>(object_api::SPAWN), id, 0, arg);
  return got.error == 0 ? got.value : 0;
}

uintptr_t run_for_us(uintptr_t thread, uint32_t us) {
  return ARCH::syscall(static_cast<uintptr_t>(object_api::RUN_FOR), thread,
                       us * BOARD::cycles_per_us())
      .value;
}

/* A thread of `id` must be stopped by exactly this page fault. RUN_FOR, so that
 * a spinning thread elsewhere cannot keep the CPU. */
void expect_fault(const char* name, uintptr_t id, uintptr_t arg, uint32_t status,
                  uintptr_t address) {
  const uint32_t before = shizuku::kernel_instance.faults().count;
  const uintptr_t thread = spawn(id, arg);
  for (uint32_t i = 0; i < 10 && shizuku::kernel_instance.faults().count == before; ++i)
    run_for_us(thread, 2000);
  const auto& record = shizuku::kernel_instance.faults();
  const bool stopped = record.count == before + 1 && record.thread == thread;
  const bool address_ok = record.address == address;
  report(name, stopped && address_ok && record.status == status,
         address_ok ? record.status : record.address, address_ok ? status : address);
}

/* Privileged code walks the whole page table: only text and rodata may carry U. */
void expect_closed(const char* name) {
  const auto& s = paging::kernel_sections();
  const uint64_t shared =
      (s.text_end - s.text_start + s.rodata_end - s.rodata_start) / 4096u;
  const uint64_t open = paging::count_user_pages();
  report(name, open == shared, open, shared);
}

void check_own_and_kernel_data() {
  if (!create(kWorker, shizuku::method_entry<ARCH, &write_entry>())) return;
  expect_value("U reads and writes its own data window", kWorker, addr(&g_mine.word), 0x1234);
  report("the write reached the window", g_mine.word == 0x1234u, g_mine.word, 0x1234);
  expect_closed("no U data page is left after a call returns");

  g_secret.word = 0x5EC;
  expect_fault("U write of kernel bss faults", kWorker, addr(&g_secret.word), kUserWrite,
               addr(&g_secret.word));
  report("kernel bss was not written", g_secret.word == 0x5ECu, g_secret.word, 0x5EC);
  expect_closed("no U data page is left after a fault");
  const uintptr_t text = reinterpret_cast<uintptr_t>(&read_entry);
  expect_fault("U write of text faults", kWorker, text, kUserWrite, text);

  if (!create(kWorker, shizuku::method_entry<ARCH, &read_entry>())) return;
  expect_fault("U read of kernel bss faults", kWorker, addr(&g_secret.word), kUserRead,
               addr(&g_secret.word));

  g_mine.code[0] = 0xC3;
  if (!create(kWorker, shizuku::method_entry<ARCH, &exec_entry>())) return;
  expect_fault("U execute of its data faults", kWorker, addr(g_mine.code), kUserFetch,
               addr(g_mine.code));
}

void check_object_switch() {
  if (!create(kWorker, shizuku::method_entry<ARCH, &read_entry>())) return;
  if (!create(kOther, shizuku::method_entry<ARCH, &read_entry>())) return;
  g_mine.word = 11;
  g_other.word = 22;
  expect_value("object A reads A", kWorker, addr(&g_mine.word), 11);
  expect_value("object B reads B", kOther, addr(&g_other.word), 22);
  expect_value("object A reads A again", kWorker, addr(&g_mine.word), 11);
  expect_fault("B cannot read the previous object's data", kOther, addr(&g_mine.word),
               kUserRead, addr(&g_mine.word));
  expect_fault("A cannot read another object's data", kWorker, addr(&g_other.word),
               kUserRead, addr(&g_other.word));
}

void check_thread_stacks() {
  if (!create(kWorker, shizuku::method_entry<ARCH, &publish_entry>())) return;
  g_mine.mailbox[0] = 0;
  g_mine.mailbox[1] = 0;
  const uintptr_t publisher = spawn(kWorker, addr(g_mine.mailbox));
  const uintptr_t expired = run_for_us(publisher, 2000);
  const uintptr_t stack_address = g_mine.mailbox[0];
  report("a U thread publishes its stack address", expired == 0 && stack_address != 0,
         stack_address, 1);
  expect_closed("no U data page is left after the timer takes the CPU back");
  if (stack_address != 0 && create(kOther, shizuku::method_entry<ARCH, &read_entry>())) {
    expect_fault("U read of another thread's stack faults", kOther, stack_address,
                 kUserRead, stack_address);
  }
  g_mine.mailbox[1] = 1;
  report("the publisher still runs on its stack", run_for_us(publisher, 10000) == 1, 0, 1);
}

void check_reregistration() {
  if (!create(kWorker, shizuku::method_entry<ARCH, &read_entry>())) return;
  g_mine.word = 31;
  g_next.word = 32;
  expect_value("the first window is open", kWorker, addr(&g_mine.word), 31);
  report("register the second window", window(kWorker, g_next), 0, 1);
  expect_value("the second window is open", kWorker, addr(&g_next.word), 32);
  expect_fault("the replaced window is closed", kWorker, addr(&g_mine.word), kUserRead,
               addr(&g_mine.word));
  report("revoke the window",
         ARCH::bounds_table::revoke(kWorker) == shizuku::bounds_error::OK, 0, 1);
  expect_fault("a revoked window is closed", kWorker, addr(&g_next.word), kUserRead,
               addr(&g_next.word));
  report("an unaligned window is refused",
         !shizuku::register_data_bounds<ARCH>(kWorker, addr(&g_mine) + 16,
                                              addr(&g_mine) + 4096),
         1, 0);
  report("restore the first window", window(kWorker, g_mine), 0, 1);
}

void check_grant() {
  if (!create(kWorker, shizuku::method_entry<ARCH, &read_entry>())) return;
  g_grant.word = 41;
  g_mine.word = 51;
  const auto grant = [](uintptr_t base, uintptr_t limit) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::GRANT_REGION), kWorker, base,
                         limit)
        .error;
  };
  report("grant a page", grant(addr(&g_grant), addr(&g_grant) + 4095) == 0, 0, 1);
  expect_value("U reads a granted page", kWorker, addr(&g_grant.word), 41);
  if (create(kWorker, shizuku::method_entry<ARCH, &write_entry>()))
    expect_fault("U write of a granted page faults", kWorker, addr(&g_grant.word),
                 kUserWrite, addr(&g_grant.word));
  /* A grant over text must not change what text maps as. */
  const uintptr_t text_page = reinterpret_cast<uintptr_t>(&read_entry) & ~uintptr_t{4095};
  report("grant a text page", grant(text_page, text_page + 4095) == 0, 0, 1);
  if (create(kWorker, shizuku::method_entry<ARCH, &read_entry>())) {
    expect_value("U runs with a grant over text", kWorker, addr(&g_mine.word), 51);
    if (create(kWorker, shizuku::method_entry<ARCH, &write_entry>()))
      expect_fault("text stays read-only after that grant", kWorker, text_page, kUserWrite,
                   text_page);
  }
  report("revoke the grant", grant(0, 0) == 0, 0, 1);
  if (create(kWorker, shizuku::method_entry<ARCH, &read_entry>()))
    expect_fault("a revoked grant is closed", kWorker, addr(&g_grant.word), kUserRead,
                 addr(&g_grant.word));
}

void check_kernel_interfaces() {
  g_mine.name[0] = 'd';
  g_mine.name[1] = '3';
  g_mine.name[2] = 0;
  g_other.name[0] = 'x';
  g_other.name[1] = 0;
  /* win_b has no name yet (a name cannot be declared twice). */
  if (!create(kOther, shizuku::method_entry<ARCH, &name_entry>())) return;
  expect_value("a name in another object's data is refused", kOther, addr(g_mine.name),
               static_cast<uintptr_t>(object_error::BAD_OBJECT));
  expect_value("a name in its own data is accepted", kOther, addr(g_other.name),
               static_cast<uintptr_t>(object_error::OK));
  if (create(kWorker, shizuku::method_entry<ARCH, &create_privileged_entry>()))
    expect_value("U cannot create a privileged object", kWorker, kOther,
                 static_cast<uintptr_t>(object_error::NOT_PRIVILEGED));

  const auto block = ARCH::syscall(static_cast<uintptr_t>(object_api::MEMORY_ALLOCATE), 256);
  const auto owner = [](uintptr_t handle) {
    return ARCH::syscall(static_cast<uintptr_t>(object_api::MEMORY_OWNER), handle).error;
  };
  report("a real block has an owner", block.error == 0 && owner(block.value) == 0,
         block.error, 0);
  if (block.error != 0) return;
  /* A header forged inside the block: owner 0, used 1, just below block + 64. */
  auto* bytes = reinterpret_cast<uint8_t*>(block.value);
  for (uint32_t i = 0; i < 64; ++i) bytes[i] = 0;
  bytes[58] = 1;
  const uintptr_t forged = owner(block.value + 64);
  report("a forged block header is refused",
         forged == static_cast<uintptr_t>(object_error::BAD_MEMORY), forged,
         static_cast<unsigned long>(object_error::BAD_MEMORY));
  ARCH::syscall(static_cast<uintptr_t>(object_api::MEMORY_RELEASE), block.value);
}

}  // namespace

extern "C" bool shizuku_x86_64_run_d3_selftests() {
  if (!window(kWorker, g_mine) || !window(kOther, g_other)) {
    report("register windows", false, 0, 1);
    return false;
  }
  expect_closed("no U data page is open before the first U call");
  check_own_and_kernel_data();
  check_object_switch();
  check_thread_stacks();
  check_reregistration();
  check_grant();
  check_kernel_interfaces();
  expect_closed("no U data page is left at the end");
  return g_ok;
}
