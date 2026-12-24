/* Stage D3: one page table, and the set of pages CPL3 can reach is rewritten at
 * the trap exit. text and rodata stay open; everything else is closed (U=0, W=1)
 * except the running object's windows and the running thread's stack. */
#include <stdint.h>

#include "arch/x86_64/paging.hpp"
#include "arch/x86_64/trap_policy.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/kernel_object.hpp"

namespace {

namespace paging = shizuku::arch::x86_64::paging;
namespace policy = shizuku::arch::x86_64::policy;
using shizuku::archs::x86_64;

/* The pages currently open besides text and rodata. */
policy::WindowSet g_open;
/* The object windows bounds_table last wrote. */
x86_64::protection_image g_image;

/* The only pages a window may change: kernel data outside the descriptor tables
 * and trap stacks, and device space below 4 GiB. Never text or rodata, whatever
 * the window claims. */
bool may_open(uint64_t page) {
  const auto& s = paging::kernel_sections();
  const bool data = page >= s.data_start && page < s.bss_end &&
                    !(page >= s.supervisor_start && page < s.supervisor_end);
  const bool device = x86_64::mmio_permitted({static_cast<uintptr_t>(page),
                                              static_cast<uintptr_t>(page) + 1});
  return (data || device) && paging::data_page(page);
}

void close_pages(const policy::Window& w) {
  for (uint64_t page = w.base; page < w.limit; page += policy::kUserPageBytes) {
    if (may_open(page)) {
      paging::set_user_access(page, false, true);
    }
  }
}

void close_all() {
  close_pages(g_open.stack);
  close_pages(g_open.data);
  close_pages(g_open.mmio);
  close_pages(g_open.grant);
}

void open_pages(const policy::Window& w) {
  for (uint64_t page = w.base; page < w.limit; page += policy::kUserPageBytes) {
    if (may_open(page)) {
      paging::set_user_access(page, true, w.writable);
    }
  }
}

policy::Window window_of(uint64_t base, uint64_t limit) {
  return limit == 0 ? policy::Window{} : policy::Window{base, limit, true};
}

policy::Window stack_window_of_running_thread() {
  const auto& thread = shizuku::kernel_instance.current_thread();
  /* [stack_lo, top of the running activation): callers' records stay closed. */
  return window_of(thread.stk.cur_win_lo, thread.stk.cur_win_hi);
}

/* The thread's own stack and the running object's registered windows. Only for
 * the trap exit (interrupts off): activate() updates a cache. */
policy::WindowSet running_windows() {
  /* An unregistered object writes the empty image. */
  x86_64::bounds_table::activate(
      shizuku::kernel_instance.current_thread().identity_object(), 0);
  policy::WindowSet set;
  set.stack = stack_window_of_running_thread();
  set.data = window_of(g_image.data_base, g_image.data_limit);
  set.mmio = window_of(g_image.mmio_base, g_image.mmio_limit);
  return set;
}

/* The same answer for a preemptible handler: reads the table, writes nothing. */
policy::WindowSet caller_windows() {
  policy::WindowSet set;
  set.stack = stack_window_of_running_thread();
  shizuku::object_bounds bounds;
  uint32_t version;
  if (x86_64::bounds_table::read(
          shizuku::kernel_instance.current_thread().identity_object(), bounds,
          version)) {
    set.data = window_of(bounds.data.base, bounds.data.limit);
  }
  return set;
}

policy::Window shared_window() {
  const auto& s = paging::kernel_sections();
  return {s.text_start, s.rodata_end, false};
}

bool caller_range_ok(uint64_t address, uint64_t bytes, bool write) {
  /* Computed from the tables, not from the PTEs: the handler that asks runs
   * privileged, with every window already closed. */
  const policy::WindowSet set = caller_windows();
  const policy::Window shared = shared_window();
  return policy::user_range_ok(address, bytes, [&](uint64_t page) {
    return policy::caller_page_ok(set, shared, page, write);
  });
}

}  // namespace

namespace shizuku::archs {

bool x86_64::mmio_permitted(const shizuku::address_range& range) {
  /* Device space only, and never the interrupt controllers. */
  return range.base >= 0xC0000000U && range.limit <= policy::kIdentityLimit &&
         !policy::ranges_overlap(range.base, range.limit, 0xFEC00000U, 0xFF000000U);
}

bool x86_64::encode_object_image(const shizuku::object_bounds& bounds,
                                 protection_image& image) {
  image = {};
  const auto& s = paging::kernel_sections();
  const auto& data = bounds.data;
  const auto& mmio = bounds.mmio;
  if (data.limit != 0) {
    if (!policy::window_ok(data.base, data.limit, s.data_start, s.bss_end,
                           s.supervisor_start, s.supervisor_end)) {
      return false;
    }
    image.data_base = data.base;
    image.data_limit = data.limit;
  }
  if (mmio.limit != 0) {
    if (!policy::window_ok(mmio.base, mmio.limit, 0, policy::kIdentityLimit, 0, 0) ||
        !paging::data_page(mmio.base) ||
        (data.limit != 0 &&
         policy::ranges_overlap(data.base, data.limit, mmio.base, mmio.limit))) {
      return false;
    }
    image.mmio_base = mmio.base;
    image.mmio_limit = mmio.limit;
  }
  return true;
}

void x86_64::write_object_image(const protection_image& image, uint32_t) {
  g_image = image;
}

void x86_64::commit_protection(uint64_t exit_cs) {
  policy::WindowSet next;
  if ((exit_cs & 3U) != 0) {
    next = running_windows();
    /* Read the row, not the context: a grant revoked while this activation was
     * suspended must not come back. */
    const auto grant = shizuku::kernel_object_instance.return_region(
        shizuku::kernel_instance.current_thread().identity_object());
    next.grant = policy::grant_window(grant.base, grant.limit, next.stack);
  }
  if (next == g_open) {
    return;
  }
  /* Close everything first so that overlapping windows end up open. */
  close_all();
  open_pages(next.grant);
  open_pages(next.mmio);
  open_pages(next.data);
  open_pages(next.stack);
  g_open = next;
}

void x86_64::close_grant() {
  if (g_open.grant.limit == 0) {
    return;
  }
  /* Windows may share pages with the grant, so drop the whole set; the exit
   * reopens it. */
  close_all();
  g_open = {};
}

bool x86_64::user_range_allowed(uintptr_t address, uintptr_t bytes, bool write) {
  return caller_range_ok(address, bytes, write);
}

bool x86_64::user_string_allowed(uintptr_t address, uintptr_t max_bytes) {
  const policy::WindowSet set = caller_windows();
  const policy::Window shared = shared_window();
  return policy::user_string_ok(
      address, max_bytes,
      [&](uint64_t page) { return policy::caller_page_ok(set, shared, page, false); },
      [](uint64_t at) { return *reinterpret_cast<const volatile char*>(at); });
}

}  // namespace shizuku::archs
