#ifndef SHIZUKU_CONFIG_HPP
#define SHIZUKU_CONFIG_HPP

#include <cstddef>
#include <cstdint>
#include <cstring>

#include "arch/armv8m/object_window.hpp"
#include "shizuku/core_num.hpp"
#include "shizuku/kernel_abi.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/templates/thread.hpp"

namespace shizuku::boards {
struct resume_panic_exception {
  const char *message;
};

struct armv8m_window_host_board {
  static inline unsigned panic_calls = 0;
  [[noreturn]] static void panic(const char *message) {
    ++panic_calls;
    throw resume_panic_exception{message};
  }
};
} // namespace shizuku::boards

namespace shizuku::archs {

namespace window_host_detail {
struct mpu_window_entry {
  uint32_t rbar = 0;
  uint32_t rlar = 0;
};
struct object_protection_window {
  uint32_t owner_id = 0;
  mpu_window_entry data{};
  mpu_window_entry mmio{};
};
struct region_shadow {
  uint32_t rbar = 0xFFFFFFFFu;
  uint32_t rlar = 0xFFFFFFFFu;
  bool operator==(const region_shadow &) const = default;
};
} // namespace window_host_detail

// Host mirror of shizuku::archs::armv8m<8, 4> (without OBJECT_WINDOW_AT_RESUME)
// because arch/armv8m/armv8m.hpp pulls in shizuku/armv8m_abi.hpp whose ARM Thumb
// naked/vfpcc inline asm does not compile under the macOS host compiler.
//
// Mirrored from arch/armv8m/armv8m.hpp:
// - PMSAv8 region layout, RBAR/RLAR encoding (encode_data_window,
//   encode_mmio_window, encode_stack_window, grant_window_entry, shrink_stack_limit)
// - Object window table & seqlock (set_object_bounds, snapshot_object_window)
// - Shadow/hardware region tracking & dedup (region_program, apply_grant_window,
//   apply_stack_window, apply_object_window, ensure_object_window,
//   switch_callee_protection, switch_caller_protection, mpu_sync)
// - Context geometry & resume frame (context_t, exception_frame_t,
//   call_return_sp, call_record_room_at, call_resume_at)
// Replaced for host execution:
// - ppb::mpu MMIO stores -> s_fake_mpu_hw[2][8] register array
// - asm("dsb") -> s_dsb_calls[2] counter
// - lazy_fp_state::materialize -> no-op
struct armv8m_window_host_base {
  static constexpr unsigned MPU_REGION_COUNT = 8;
  static constexpr unsigned NVIC_PRIORITY_BITS = 4;

  struct exception_frame_t {
    uint32_t r0, r1, r2, r3, r12, lr, pc, xPSR;
  };

  static constexpr uint32_t CONTROL_PRIV_PSP = 0b10;
  static constexpr uint32_t CONTROL_UNPRIV_PSP = 0b11;

  static constexpr uint32_t CALL_HEADROOM = 512;
  static constexpr bool HAS_CYCLE_COUNTER = false;
  static constexpr bool IS_ARMV8M = true;
  static constexpr bool CALL_IN_PLACE = true;
  static constexpr bool CALL_RECORDS_OUT_OF_CALLEE_REACH = true;
  static constexpr bool CALL_RECORD_HOLDS_RESUME_IMAGE = false;
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 32;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = true;
  // 共通の表の口 (この試験は表を使わない)。
  using protection_image = int;
  static constexpr int EMPTY_IMAGE = 0;
  static bool encode_object_image(const object_bounds &, int &) { return true; }
  static void write_object_image(const int &, uint32_t) {}
  static bool mmio_permitted(const address_range &) { return true; }
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = true;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = true;
  static constexpr bool HAS_STACK_WINDOW = false;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 32;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
  static constexpr bool SCRUB_CALLEE_SAVED_ON_CALL = false;

  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 104;
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 8;
  static constexpr uintptr_t CALL_RECORD_OFFSET = 32;
  static constexpr uintptr_t CALL_RECORD_BYTES = 32;
  static constexpr uintptr_t MAX_RESERVATION_BYTES =
      (16u * sizeof(uint32_t) + 32u - 1u + 32u + 32u + 7u) & ~uintptr_t(7);

  struct host_cpuid_reader {
    static uint32_t read() noexcept { return 0; }
  };
  using core_num = shizuku::basic_core_num<host_cpuid_reader>;

  struct context_t {
    static constexpr bool COMPACT_LEDGER = true;
    static constexpr bool HAS_STACK_WINDOW = false;
    static constexpr bool CALL_IN_PLACE = true;
    uint32_t r4 = 0, r5 = 0, r6 = 0, r7 = 0;
    uint32_t r8 = 0, r9 = 0, r10 = 0, r11 = 0;
    exception_frame_t *sp = nullptr;
    uint32_t exc_return = 0xFFFFFFFDu;
    uint32_t fp[16] = {};
    uintptr_t psplim = 0; // uintptr_t on 64-bit host so call_record_room_at tests real host stack bounds
    uint32_t control = CONTROL_PRIV_PSP;
    uint32_t region_base = 0;
    uint32_t region_limit = 0;
    uintptr_t stack_ceiling = 0;
  };
  static constexpr uint32_t FAULT_CONTEXT_BYTES = sizeof(context_t);

  static uint32_t exc_frame_bytes(const context_t &context) {
    return (context.exc_return & 0x10u) ? 32u : 104u;
  }
  static uintptr_t psp_after_return(const context_t &context) {
    return (uintptr_t)context.sp + exc_frame_bytes(context) +
           ((context.sp->xPSR & (1u << 9)) ? 4u : 0u);
  }
  static uintptr_t arg(const exception_frame_t &frame, unsigned index) {
    switch (index) {
    case 0: return frame.r0;
    case 1: return frame.r1;
    case 2: return frame.r2;
    case 3: return frame.r3;
    default: return frame.r12;
    }
  }
  static void set_result(exception_frame_t &frame, uintptr_t error, uintptr_t value) {
    frame.r0 = (uint32_t)error;
    frame.r1 = (uint32_t)value;
  }
  static void set_entry(exception_frame_t &frame, uintptr_t pc, uintptr_t lr) {
    frame.pc = (uint32_t)pc;
    frame.lr = (uint32_t)lr;
  }
  template <class Frame>
  static void set_entry_for_object(Frame &frame, uintptr_t pc, uint32_t) {
    set_entry(frame, pc, return_stub());
  }
  static uintptr_t return_stub() { return 0x10000100u; }
  static uintptr_t frame_pc(const exception_frame_t &frame) { return frame.pc; }

  static void set_priv(context_t &context, bool privileged) {
    context.control = privileged ? CONTROL_PRIV_PSP : CONTROL_UNPRIV_PSP;
  }
  static bool context_privileged(const context_t &context) {
    return (context.control & 1u) == 0;
  }
  static bool context_unprivileged(const context_t &context) {
    return (context.control & 1u) != 0;
  }
  static void set_method_argument(exception_frame_t &frame, uintptr_t argument) {
    frame.r0 = (uint32_t)argument;
  }
  static void move_descriptor_arguments(exception_frame_t &frame) {
    frame.r0 = frame.r2;
  }
  static void set_region_window(context_t &context, uintptr_t base, uintptr_t limit) {
    context.region_base = (uint32_t)base;
    context.region_limit = (uint32_t)limit;
  }

  static uintptr_t call_return_sp(const context_t &context) {
    return psp_after_return(context);
  }
  static constexpr bool call_stack_has_room(uintptr_t sp, uintptr_t limit, uintptr_t ceiling) {
    const uintptr_t reserve = EXC_FRAME_MAX_BYTES + FAULT_CONTEXT_BYTES +
                              CALL_HEADROOM + MAX_RESERVATION_BYTES +
                              HANDLER_STACK_ARG_BYTES;
    return (sp & 31u) == 0 && sp >= reserve &&
           (ceiling == 0 || sp <= ceiling) && (limit == 0 || sp - reserve >= limit);
  }
  static bool call_record_room_at(const context_t &context, uintptr_t return_sp) {
    const uintptr_t ceiling = context.stack_ceiling;
    return ceiling != 0 && return_sp <= ceiling &&
           ceiling - return_sp >= CALL_RECORD_OFFSET + CALL_RECORD_BYTES &&
           call_stack_has_room(return_sp, context.psplim, ceiling);
  }
  static constexpr uintptr_t record_return_sp(uintptr_t record) {
    return record - CALL_RECORD_OFFSET;
  }

  static constexpr uint32_t shrink_stack_limit(uint32_t original, uintptr_t ceiling) {
    return (uint32_t)((ceiling - 1) & ~uintptr_t(31)) | (original & 31u);
  }
  static constexpr uint32_t grant_window_limit(uintptr_t end) {
    return (uint32_t)((end - 1u) & ~(uintptr_t)0x1Fu);
  }

  static constexpr uint32_t ACCESS_RW_ALL = 0b01;
  static constexpr uint32_t ACCESS_RO_ALL = 0b11;

  static constexpr uint32_t REGION_FLASH = 0;
  static constexpr uint32_t REGION_UNUSED = 1;
  static constexpr uint32_t DYNAMIC_REGION_BASE = 4;
  static constexpr uint32_t REGION_STACK = DYNAMIC_REGION_BASE + 0;
  static constexpr uint32_t REGION_DATA = DYNAMIC_REGION_BASE + 1;
  static constexpr uint32_t REGION_MMIO = DYNAMIC_REGION_BASE + 2;
  static constexpr uint32_t GRANT_REGION_INDEX = DYNAMIC_REGION_BASE + 3;

  static constexpr uint32_t PRIVILEGED_STACK_RBAR = 0;
  static constexpr uint32_t PRIVILEGED_STACK_RLAR = 0;

  using mpu_window_entry = window_host_detail::mpu_window_entry;
  using object_protection_window = window_host_detail::object_protection_window;
  using region_shadow = window_host_detail::region_shadow;

  static constexpr bool is_dma_or_system_peripheral(uintptr_t base, uintptr_t limit) {
    if (base < 0xE0100000u && limit > 0xE0000000u) return true;
    if (base < 0x50010000u && limit > 0x50000000u) return true;
    if (base < 0x50500000u && limit > 0x50200000u) return true;
    return false;
  }
  static constexpr mpu_window_entry encode_data_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {0, 0};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u;
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (1u << 1) | 1u;
    return {rbar, rlar};
  }
  static constexpr mpu_window_entry encode_mmio_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {0, 0};
    if (is_dma_or_system_peripheral(base, limit)) return {0, 0};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u;
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (2u << 1) | 1u;
    return {rbar, rlar};
  }
  static constexpr mpu_window_entry encode_stack_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {0, 0};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u;
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (1u << 1) | 1u;
    return {rbar, rlar};
  }
  static constexpr mpu_window_entry grant_window_entry(uintptr_t base, uintptr_t end) {
    if (end == 0) return {0, 0};
    return {((uint32_t)base & ~0x1Fu) | (ACCESS_RO_ALL << 1),
            (grant_window_limit(end) & ~0x1Fu) | 1u};
  }
  static constexpr mpu_window_entry canonical_region(uint32_t rbar, uint32_t rlar) {
    return rlar == 0 ? mpu_window_entry{0, 0} : mpu_window_entry{rbar, rlar};
  }
  static constexpr bool region_matches(const region_shadow &shadow, uint32_t rbar, uint32_t rlar) {
    const auto want = canonical_region(rbar, rlar);
    return shadow.rbar == want.rbar && shadow.rlar == want.rlar;
  }

  static constexpr size_t kMaxObjectWindows = 72;
  static inline object_protection_window s_object_windows[kMaxObjectWindows] = {};
  static inline uint32_t s_object_window_seq[kMaxObjectWindows] = {};
  static inline uint32_t s_programmed_object[2] = {0xFFFFFFFFu, 0xFFFFFFFFu};
  static inline uint32_t s_programmed_object_seq[2] = {};
  static inline region_shadow s_programmed_region[2][MPU_REGION_COUNT] = {};
  static inline region_shadow s_fake_mpu_hw[2][MPU_REGION_COUNT] = {};
  static inline bool s_mpu_dirty[2] = {};
  static inline bool s_resume_scrub[2] = {};
  static inline bool s_trim_object_window = false;

  static inline unsigned s_switch_callee_calls = 0;
  static inline unsigned s_switch_caller_calls = 0;
  static inline unsigned s_mpu_sync_calls[2] = {};
  static inline unsigned s_dsb_calls[2] = {};

  static void reset_mpu_state() {
    s_trim_object_window = false;
    for (auto &w : s_object_windows) w = {};
    for (auto &seq : s_object_window_seq) seq = 0;
    for (size_t c = 0; c < 2; ++c) {
      s_programmed_object[c] = 0xFFFFFFFFu;
      s_programmed_object_seq[c] = 0;
      s_mpu_dirty[c] = false;
      s_resume_scrub[c] = false;
      s_mpu_sync_calls[c] = 0;
      s_dsb_calls[c] = 0;
      for (unsigned r = 0; r < MPU_REGION_COUNT; ++r) {
        s_programmed_region[c][r] = {};
        s_fake_mpu_hw[c][r] = {};
      }
      // Static regions 0 (Flash) and 1 (Unused) seeded identically on both cores.
      s_programmed_region[c][REGION_FLASH] = {0x10000000u | (ACCESS_RO_ALL << 1), 0x101FFFE0u | 1u};
      s_fake_mpu_hw[c][REGION_FLASH] = s_programmed_region[c][REGION_FLASH];
      s_programmed_region[c][REGION_UNUSED] = {0u, 0u};
      s_fake_mpu_hw[c][REGION_UNUSED] = {0u, 0u};
    }
    s_switch_callee_calls = 0;
    s_switch_caller_calls = 0;
  }

  static bool set_object_bounds(uint32_t object_id, uintptr_t data_base, uintptr_t data_limit,
                                uintptr_t mmio_base, uintptr_t mmio_limit) {
    if (object_id >= kMaxObjectWindows) return false;
    auto &seq = s_object_window_seq[object_id];
    uint32_t version = __atomic_load_n(&seq, __ATOMIC_ACQUIRE);
    if ((version & 1u) || version >= UINT32_MAX - 1u ||
        !__atomic_compare_exchange_n(&seq, &version, version + 1u, false,
                                     __ATOMIC_SEQ_CST, __ATOMIC_RELAXED))
      return false;
    auto &window = s_object_windows[object_id];
    const auto data = encode_data_window(data_base, data_limit);
    const auto mmio = encode_mmio_window(mmio_base, mmio_limit);
    __atomic_store_n(&window.owner_id, object_id, __ATOMIC_SEQ_CST);
    __atomic_store_n(&window.data.rbar, data.rbar, __ATOMIC_SEQ_CST);
    __atomic_store_n(&window.data.rlar, data.rlar, __ATOMIC_SEQ_CST);
    __atomic_store_n(&window.mmio.rbar, mmio.rbar, __ATOMIC_SEQ_CST);
    __atomic_store_n(&window.mmio.rlar, mmio.rlar, __ATOMIC_SEQ_CST);
    __atomic_store_n(&seq, version + 2u, __ATOMIC_RELEASE);
    return true;
  }

  static bool snapshot_object_window(uint32_t id, object_protection_window &copy,
                                     uint32_t &version) {
    if (id >= kMaxObjectWindows) return false;
    const uint32_t before = __atomic_load_n(&s_object_window_seq[id], __ATOMIC_SEQ_CST);
    if (before & 1u) return false;
    const auto &window = s_object_windows[id];
    copy.owner_id = __atomic_load_n(&window.owner_id, __ATOMIC_SEQ_CST);
    copy.data.rbar = __atomic_load_n(&window.data.rbar, __ATOMIC_SEQ_CST);
    copy.data.rlar = __atomic_load_n(&window.data.rlar, __ATOMIC_SEQ_CST);
    copy.mmio.rbar = __atomic_load_n(&window.mmio.rbar, __ATOMIC_SEQ_CST);
    copy.mmio.rlar = __atomic_load_n(&window.mmio.rlar, __ATOMIC_SEQ_CST);
    version = __atomic_load_n(&s_object_window_seq[id], __ATOMIC_SEQ_CST);
    return before == version && !(version & 1u);
  }

  static bool region_program(uint32_t core, uint32_t index, uint32_t rbar, uint32_t rlar) {
    auto &shadow = s_programmed_region[core][index];
    if (region_matches(shadow, rbar, rlar)) return false;
    if (rlar != 0) {
      s_fake_mpu_hw[core][index].rbar = rbar;
      s_fake_mpu_hw[core][index].rlar = rlar;
    } else {
      s_fake_mpu_hw[core][index].rlar = 0;
    }
    const auto want = canonical_region(rbar, rlar);
    shadow.rbar = want.rbar;
    shadow.rlar = want.rlar;
    s_mpu_dirty[core] = true;
    return true;
  }

  static void mpu_sync(uint32_t core) {
    ++s_mpu_sync_calls[core];
    if (!s_mpu_dirty[core]) return;
    s_mpu_dirty[core] = false;
    ++s_dsb_calls[core];
  }
  static void mpu_sync(core_num core) { mpu_sync(core.index()); }

  static bool apply_grant_window(uintptr_t base, uintptr_t end, uint32_t core) {
    const auto entry = grant_window_entry(base, end);
    return region_program(core, GRANT_REGION_INDEX, entry.rbar, entry.rlar);
  }
  static bool apply_grant_window(uintptr_t base, uintptr_t end, core_num core) {
    return apply_grant_window(base, end, core.index());
  }

  static void apply_object_window(const object_protection_window &win, uint32_t core) {
    region_program(core, REGION_DATA, win.data.rbar, win.data.rlar);
    region_program(core, REGION_MMIO, win.mmio.rbar, win.mmio.rlar);
  }

  static void apply_stack_window(uint32_t rbar, uint32_t rlar, core_num core) {
    region_program(core.index(), REGION_STACK, rbar, rlar);
  }

  static void ensure_object_window(uint32_t id, uint32_t core) {
    if (s_trim_object_window) {
      armv8m_detail::ensure_window(
          id, s_programmed_object[core], s_programmed_object_seq[core],
          s_object_windows, s_object_window_seq,
          [](const uint32_t &word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); },
          [](const uint32_t &word) { return __atomic_load_n(&word, __ATOMIC_SEQ_CST); },
          [core](const object_protection_window &window) { apply_object_window(window, core); });
      return;
    }
    uint32_t &programmed = s_programmed_object[core];
    uint32_t version = id < kMaxObjectWindows
        ? __atomic_load_n(&s_object_window_seq[id], __ATOMIC_ACQUIRE) : 1u;
    if (programmed == id && !(version & 1u) && s_programmed_object_seq[core] == version)
      return;
    object_protection_window copy{};
    if (!snapshot_object_window(id, copy, version)) {
      region_program(core, REGION_DATA, 0, 0);
      region_program(core, REGION_MMIO, 0, 0);
      programmed = 0xFFFFFFFFu;
      return;
    }
    apply_object_window(copy, core);
    programmed = id;
    s_programmed_object_seq[core] = version;
  }
  static void ensure_object_window(uint32_t id, core_num core) {
    ensure_object_window(id, core.index());
  }

  template <class Frame>
  static void switch_callee_protection(context_t &context, Frame &frame, uint32_t callee_id,
                                       bool privileged, core_num core) {
    (void)context;
    (void)frame;
    ++s_switch_callee_calls;
    if (!privileged) ensure_object_window(callee_id, core.index());
  }

  static void switch_caller_protection(uint32_t caller_object, core_num core) {
    ++s_switch_caller_calls;
    ensure_object_window(caller_object, core.index());
  }

  // 本物は 4 region を 1 度に書く。この鏡は 1 region ずつの経路で同じ値を張り、数えた回数を残す。
  static void program_unprivileged_resume(core_num core, uint32_t stack_rbar, uint32_t stack_rlar,
                                          uint32_t object, uintptr_t grant_base, uintptr_t grant_end) {
    apply_grant_window(grant_base, grant_end, core);
    apply_stack_window(stack_rbar, stack_rlar, core);
    switch_caller_protection(object, core);
    mpu_sync(core);
  }

  static void init_resume_frame(exception_frame_t &frame, uintptr_t pc, uintptr_t r0, uintptr_t r1) {
    frame.r0 = (uint32_t)r0;
    frame.r1 = (uint32_t)r1;
    frame.r2 = 0;
    frame.r3 = 0;
    frame.r12 = 0;
    frame.lr = 0;
    frame.pc = (uint32_t)pc;
    frame.xPSR = 1u << 24;
  }

  static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
      uintptr_t sp, bool privileged, uintptr_t base, uintptr_t limit, bool scrub,
      core_num core, uintptr_t r0 = 0, uintptr_t r1 = 0) {
    const uint32_t bytes = exc_frame_bytes(context);
    auto *next = reinterpret_cast<exception_frame_t *>(sp - bytes);
    if (bytes != sizeof(exception_frame_t)) {
      std::memmove(reinterpret_cast<uint8_t *>(next) + sizeof(exception_frame_t),
                   reinterpret_cast<uint8_t *>(context.sp) + sizeof(exception_frame_t),
                   bytes - sizeof(exception_frame_t));
    }
    init_resume_frame(*next, pc, r0, r1);
    context.sp = next;
    set_priv(context, privileged);
    set_region_window(context, base, limit);
    if (scrub) s_resume_scrub[core.index()] = true;
    return next;
  }
};

struct armv8m_window_host_no_trait : armv8m_window_host_base {};

template <bool ObjectWindowAtResume>
struct armv8m_window_host : armv8m_window_host_base {
  static constexpr bool OBJECT_WINDOW_AT_RESUME = ObjectWindowAtResume;
};

} // namespace shizuku::archs

namespace shizuku {
using ARCH = archs::armv8m_window_host<true>;
using BOARD = boards::armv8m_window_host_board;

struct resume_window_host_kernel {
  using ARCH = shizuku::ARCH;
  using BOARD = shizuku::BOARD;
  using CONTEXT = ARCH::context_t;
  using THREAD = templates::thread<CONTEXT>;
  using FRAME = ARCH::exception_frame_t;
  static constexpr uint8_t LEDGER_CALL = 1, LEDGER_DESCRIPTOR_CALL = 2, LEDGER_DISPATCH = 3;
  static constexpr uint32_t CORE_COUNT = 1;

  uint32_t m_svc_handler_object = 1;
  unsigned pending_step_calls = 0;

  uint32_t svc_handler_object() const { return m_svc_handler_object; }
  void consume_pending_step(ARCH::core_num) { ++pending_step_calls; }
};

using KERNEL = resume_window_host_kernel;
inline constexpr bool OBJECT_PROTECTION_REQUIRED = true;
} // namespace shizuku

template struct shizuku::protection_check<shizuku::ARCH, shizuku::OBJECT_PROTECTION_REQUIRED>;

#endif // SHIZUKU_CONFIG_HPP
