#ifndef SHIZUKU_SVC_INLINE_CNT_HPP
#define SHIZUKU_SVC_INLINE_CNT_HPP

#include <cstddef>
#include <cstdint>

#ifndef SHIZUKU_RP2350_SVC_INLINE_CNT
#define SHIZUKU_RP2350_SVC_INLINE_CNT 0
#endif

extern "C" {

// Current roundtrip raw DWT->CYCCNT timestamps written inline at each boundary.
// Offsets are ABI-pinned for the naked P callee stub and inline-asm caller.
struct shizuku_svc_inline_cnt_window_t {
  uint32_t cycles;
  uint32_t writes;
  uint32_t dsb;
};

struct shizuku_svc_inline_cnt_scratch_t {
  volatile uint32_t svc_entry; // +0:  (t1) SVC_Handler entry (CALL or EXIT)
  volatile uint32_t t0;        // +4:  (t0) caller right before CALL svc 0
  volatile uint32_t t1_call;   // +8:  (t1) SVC_Handler entry on CALL
  volatile uint32_t t2_in;     // +12: (t2) call_method/call_descriptor start
  volatile uint32_t t2_out;    // +16: (t2) call_method/call_descriptor end
  volatile uint32_t t3;        // +20: (t3) callee entry after EXC_RETURN
  volatile uint32_t t4;        // +24: (t4) right before EXIT svc 0
  volatile uint32_t t1_exit;   // +28: (t1) SVC_Handler entry on EXIT
  volatile uint32_t t5_in;     // +32: (t5) exit_method start
  volatile uint32_t t5_out;    // +36: (t5) exit_method end
  volatile uint32_t t6;        // +40: (t6) caller immediately after CALL svc 0
  uint32_t expected_parent;
  uint32_t expected_child;
  uint32_t expected_api;
  uint32_t phase;
  uint32_t call_control;
  uint32_t exit_control;
  shizuku_svc_inline_cnt_window_t windows[4];
  uint32_t active_window; // zero outside MPU windows, otherwise one plus the index
};

struct shizuku_svc_inline_cnt_interval_t {
  uint32_t min;
  uint32_t median;
  uint32_t max;
};

struct shizuku_svc_inline_cnt_api_record_t {
  shizuku_svc_inline_cnt_interval_t intervals[16]; // 16 = kIntervalCount (static_assert below)
  uint32_t median_exact_mask;
  uint32_t ok;
  uint32_t valid;
  uint32_t direct;
  uint32_t privilege;
  uint32_t periods;       // accepted consecutive-call periods (kPeriod statistic)
  uint32_t writes[4];
  uint32_t dsb[4];
};

struct shizuku_svc_inline_cnt_record_t {
  uint32_t magic;         // 0x53494E43 ("SINC")
  uint32_t version;
  uint32_t rounds;        // 1024
  uint32_t storage_bytes; // total static RAM used by scratch + record + workspace
  shizuku_svc_inline_cnt_api_record_t conditions[6]; // PP4, PP33, UP4, UP33, UU4, UU33
};

#if SHIZUKU_RP2350_SVC_INLINE_CNT
extern volatile shizuku_svc_inline_cnt_scratch_t g_svc_inline_cnt_scratch;
extern volatile shizuku_svc_inline_cnt_record_t shizuku_rp2350_svc_inline_cnt_record;
#endif

} // extern "C"

namespace shizuku::svc_inline_cnt {

inline constexpr uint32_t kMagic = 0x53494E43u; // "SINC"
inline constexpr uint32_t kVersion = 2u;
inline constexpr uint32_t kRounds = 1024u;
inline constexpr uint32_t kWarmupRounds = 32u;
inline constexpr size_t kIntervalCount = 16u;
// Consecutive-call period sampling: blocks of back-to-back calls (block 0 is warm-up).
inline constexpr uint32_t kPeriodBlockLen = 32u;
inline constexpr uint32_t kPeriodBlocks = 33u;
inline constexpr uint32_t kPeriodExpected = (kPeriodBlocks - 1u) * (kPeriodBlockLen - 1u);
inline constexpr size_t kExactBins = 56u;
inline constexpr size_t kCoarseBins = 12u;
inline constexpr uint32_t kCoarseStep = 32u;
inline constexpr size_t kMaxStorageBytes = 4096u;
inline constexpr uintptr_t kDwtCyccntAddress = 0xE0001004u;

using scratch_t = shizuku_svc_inline_cnt_scratch_t;
using interval_stat_t = shizuku_svc_inline_cnt_interval_t;
using api_record_t = shizuku_svc_inline_cnt_api_record_t;
using record_t = shizuku_svc_inline_cnt_record_t;
using window_t = shizuku_svc_inline_cnt_window_t;

enum sample_phase : uint32_t {
  kDisarmed, kArmed, kCallUnderway, kCallCaptured, kExitUnderway, kExitCaptured,
};

enum mpu_window : uint32_t {
  kCallNativeWindow, kCallResumeWindow, kExitNativeWindow, kExitResumeWindow,
};

enum interval_index : size_t {
  kT0ToT1 = 0,       // t0 -> t1_call: caller svc -> SVC_Handler (CALL)
  kT1ToT2In = 1,     // t1_call -> t2_in: SVC_Handler dispatch (CALL)
  kT2Body = 2,       // t2_in -> t2_out: call_method / call_descriptor body
  kT2OutToT3 = 3,    // t2_out -> t3: call epilogue + EXC_RETURN -> callee entry
  kT3ToT4 = 4,       // t3 -> t4: callee body + return_stub -> EXIT svc
  kT4ToT1Exit = 5,   // t4 -> t1_exit: EXIT svc -> SVC_Handler (EXIT)
  kT1ExitToT5In = 6, // t1_exit -> t5_in: SVC_Handler dispatch (EXIT)
  kT5Body = 7,       // t5_in -> t5_out: exit_method body
  kT5OutToT6 = 8,    // t5_out -> t6: exit epilogue + EXC_RETURN -> caller return
  kTotal = 9,        // t1_call -> t5_out in an accepted sample
  kFullRoundtrip,   // t0 -> t6, P caller only
  kCallNative,
  kCallResume,
  kExitNative,
  kExitResume,
  // t1_call[i+1] - t1_call[i] for consecutive accepted calls of one condition. This is the
  // round trip plus the loop term (arm_sample, stop_and_snapshot, stamp store); the U
  // conditions' call() also contains the controller's outer call_parent SVC.
  kPeriod,
};

struct interval_hist_t {
  uint32_t base;
  uint16_t underflow;
  uint16_t exact[kExactBins];
  uint16_t coarse[kCoarseBins];
  uint32_t min;
  uint32_t max;
};

struct workspace_t {
  interval_hist_t hists[kIntervalCount];
};

static_assert(sizeof(api_record_t::intervals) == kIntervalCount * sizeof(interval_stat_t));
static_assert(offsetof(scratch_t, svc_entry) == 0u, "svc_entry offset");
static_assert(offsetof(scratch_t, t0) == 4u, "t0 offset");
static_assert(offsetof(scratch_t, t1_call) == 8u, "t1_call offset");
static_assert(offsetof(scratch_t, t2_in) == 12u, "t2_in offset");
static_assert(offsetof(scratch_t, t2_out) == 16u, "t2_out offset");
static_assert(offsetof(scratch_t, t3) == 20u, "t3 offset");
static_assert(offsetof(scratch_t, t4) == 24u, "t4 offset");
static_assert(offsetof(scratch_t, t1_exit) == 28u, "t1_exit offset");
static_assert(offsetof(scratch_t, t5_in) == 32u, "t5_in offset");
static_assert(offsetof(scratch_t, t5_out) == 36u, "t5_out offset");
static_assert(offsetof(scratch_t, t6) == 40u, "t6 offset");

inline constexpr size_t kTotalStaticStorageBytes =
    sizeof(scratch_t) + sizeof(record_t) + sizeof(workspace_t);
static_assert(kTotalStaticStorageBytes <= kMaxStorageBytes,
              "svc_inline_cnt static storage must fit within 4 KiB");

constexpr bool delta_valid(uint32_t earlier, uint32_t later) {
  const uint32_t d = later - earlier;
  return d != 0u && d < 0x80000000u;
}

// Common privileged-handler window. U-mode callers cannot read CYCCNT or
// write the privileged scratch area; U callees likewise cannot mark t3/t4.
// For a U callee the middle span is deliberately merged into t2_out->t1_exit.
inline bool extract_common_intervals(const scratch_t &s, bool u_callee,
                                     uint32_t (&out)[kIntervalCount]) {
  const uint32_t t1c = s.t1_call, t2i = s.t2_in, t2o = s.t2_out;
  const uint32_t t1e = s.t1_exit, t5i = s.t5_in, t5o = s.t5_out;
  if (!delta_valid(t1c, t2i) || !delta_valid(t2i, t2o) ||
      !delta_valid(t2o, t1e) || !delta_valid(t1e, t5i) ||
      !delta_valid(t5i, t5o) || !delta_valid(t1c, t5o)) return false;
  if (!u_callee && (!delta_valid(t2o, s.t3) || !delta_valid(s.t3, s.t4) ||
                    !delta_valid(s.t4, t1e))) return false;
  for (size_t i = 0; i < kIntervalCount; ++i) out[i] = 0;
  out[kT1ToT2In] = t2i - t1c;
  out[kT2Body] = t2o - t2i;
  if (u_callee) {
    out[kT2OutToT3] = t1e - t2o;
  } else {
    out[kT2OutToT3] = s.t3 - t2o;
    out[kT3ToT4] = s.t4 - s.t3;
    out[kT4ToT1Exit] = t1e - s.t4;
  }
  out[kT1ExitToT5In] = t5i - t1e;
  out[kT5Body] = t5o - t5i;
  out[kTotal] = t5o - t1c;
  return true;
}

inline bool extract_sample(const scratch_t &s, bool u_caller, bool u_callee,
                           uint32_t (&out)[kIntervalCount]) {
  if (s.phase != kExitCaptured || s.active_window != 0 ||
      (s.call_control & 1u) != u_caller || (s.exit_control & 1u) != u_callee ||
      !extract_common_intervals(s, u_callee, out)) return false;
  if (!u_caller) {
    if (!delta_valid(s.t0, s.t1_call) || !delta_valid(s.t5_out, s.t6) ||
        !delta_valid(s.t0, s.t6)) return false;
    out[kT0ToT1] = s.t1_call - s.t0;
    out[kT5OutToT6] = s.t6 - s.t5_out;
    out[kFullRoundtrip] = s.t6 - s.t0;
  }
  for (size_t i = 0; i < 4; ++i) out[kCallNative + i] = s.windows[i].cycles;
  return true;
}

inline void hist_init(interval_hist_t &h, uint32_t warm_min) {
  h.base = warm_min > 8u ? (warm_min - 8u) : 0u;
  h.underflow = 0u;
  for (size_t i = 0; i < kExactBins; ++i) h.exact[i] = 0u;
  for (size_t i = 0; i < kCoarseBins; ++i) h.coarse[i] = 0u;
  h.min = UINT32_MAX;
  h.max = 0u;
}

inline void hist_record(interval_hist_t &h, uint32_t value) {
  if (value < h.min) h.min = value;
  if (value > h.max) h.max = value;
  if (value < h.base) {
    if (h.underflow < UINT16_MAX) ++h.underflow;
    return;
  }
  const uint32_t off = value - h.base;
  if (off < kExactBins) {
    if (h.exact[off] < UINT16_MAX) ++h.exact[off];
    return;
  }
  const uint32_t bin = (off - static_cast<uint32_t>(kExactBins)) / kCoarseStep;
  const size_t idx = bin < kCoarseBins ? static_cast<size_t>(bin) : (kCoarseBins - 1u);
  if (h.coarse[idx] < UINT16_MAX) ++h.coarse[idx];
}

inline uint32_t hist_quantile(const interval_hist_t &h, uint32_t rank0, bool &exact) {
  uint32_t acc = h.underflow;
  if (rank0 < acc) {
    exact = false;
    return h.base > h.min ? (h.min + h.base) / 2u : h.min;
  }
  for (size_t i = 0; i < kExactBins; ++i) {
    acc += h.exact[i];
    if (rank0 < acc) {
      exact = true;
      return h.base + static_cast<uint32_t>(i);
    }
  }
  for (size_t i = 0; i < kCoarseBins; ++i) {
    acc += h.coarse[i];
    if (rank0 < acc) {
      exact = false;
      const uint32_t lo =
          h.base + static_cast<uint32_t>(kExactBins) + static_cast<uint32_t>(i) * kCoarseStep;
      const uint32_t est = lo + (kCoarseStep / 2u);
      if (est < h.min) return h.min;
      if (est > h.max) return h.max;
      return est;
    }
  }
  exact = false;
  return h.max;
}

inline void hist_finalize(const interval_hist_t &h, uint32_t total_samples,
                          interval_stat_t &out, bool &exact_median) {
  if (total_samples == 0u || h.min > h.max) {
    out = {0u, 0u, 0u};
    exact_median = false;
    return;
  }
  out.min = h.min;
  out.max = h.max;
  const uint32_t r0 = (total_samples - 1u) / 2u;
  const uint32_t r1 = total_samples / 2u;
  bool exact0 = false;
  bool exact1 = false;
  const uint32_t v0 = hist_quantile(h, r0, exact0);
  const uint32_t v1 = (r1 == r0) ? v0 : hist_quantile(h, r1, exact1);
  out.median = (v0 + v1) / 2u;
  exact_median = exact0 && ((r1 == r0) || exact1);
}

// MPU stores and DSBs executed inside the four windows of one round trip (call native,
// call resume, exit native, exit resume), summed over the recorded rounds. Templated so the
// on-target report can pass the volatile record in place.
template <class Record>
inline uint32_t round_trip_writes(const Record &r) {
  return r.writes[0] + r.writes[1] + r.writes[2] + r.writes[3];
}
template <class Record>
inline uint32_t round_trip_dsb(const Record &r) {
  return r.dsb[0] + r.dsb[1] + r.dsb[2] + r.dsb[3];
}

// Period between the t1_call stamps of two consecutive accepted calls of one condition.
// Rejects an interrupted pair (the caller drops `prev` before calling this), a zero delta,
// and a backward or wrapped delta (>= 2^31), so only ordered, in-range periods are counted.
inline bool period_between(uint32_t prev_t1, uint32_t cur_t1, uint32_t &period) {
  if (!delta_valid(prev_t1, cur_t1)) return false;
  period = cur_t1 - prev_t1;
  return true;
}

// Reduces one block of back-to-back rounds to its periods. good[j] == false marks a round
// that failed or was interrupted; it breaks the chain on both sides. Calls sink(period) for
// each accepted pair and returns how many were accepted.
template <size_t N, class Sink>
inline uint32_t collect_block_periods(const uint32_t (&t1)[N], const bool (&good)[N], Sink &&sink) {
  uint32_t accepted = 0;
  for (size_t j = 1; j < N; ++j) {
    uint32_t period = 0;
    if (!good[j - 1] || !good[j] || !period_between(t1[j - 1], t1[j], period)) continue;
    sink(period);
    ++accepted;
  }
  return accepted;
}

#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

[[gnu::always_inline]] inline uint32_t read_cyccnt() {
  return *reinterpret_cast<volatile uint32_t *>(kDwtCyccntAddress);
}

[[gnu::always_inline]] inline void record_svc_entry(uint32_t core, uint32_t stamp) {
  if (core == 0) g_svc_inline_cnt_scratch.svc_entry = stamp;
}

[[gnu::always_inline]] inline void record_call_enter() {
  asm volatile(
      "movw r3, #0x1004\n"
      "movt r3, #0xE000\n"
      "ldr r3, [r3]\n"
      "movw r12, #:lower16:g_svc_inline_cnt_scratch\n"
      "movt r12, #:upper16:g_svc_inline_cnt_scratch\n"
      "str r3, [r12, #12]\n"
      "ldr r3, [r12, #0]\n"
      "str r3, [r12, #8]\n"
      ::: "r3", "r12", "memory");
}

[[gnu::always_inline]] inline void record_call_exit() {
  asm volatile(
      "movw r3, #0x1004\n"
      "movt r3, #0xE000\n"
      "ldr r3, [r3]\n"
      "movw r12, #:lower16:g_svc_inline_cnt_scratch\n"
      "movt r12, #:upper16:g_svc_inline_cnt_scratch\n"
      "str r3, [r12, #16]\n"
      ::: "r3", "r12", "memory");
}

[[gnu::always_inline]] inline void record_exit_enter() {
  asm volatile(
      "movw r3, #0x1004\n"
      "movt r3, #0xE000\n"
      "ldr r3, [r3]\n"
      "movw r12, #:lower16:g_svc_inline_cnt_scratch\n"
      "movt r12, #:upper16:g_svc_inline_cnt_scratch\n"
      "str r3, [r12, #32]\n"
      "ldr r3, [r12, #0]\n"
      "str r3, [r12, #28]\n"
      ::: "r3", "r12", "memory");
}

[[gnu::always_inline]] inline void record_exit_exit() {
  asm volatile(
      "movw r3, #0x1004\n"
      "movt r3, #0xE000\n"
      "ldr r3, [r3]\n"
      "movw r12, #:lower16:g_svc_inline_cnt_scratch\n"
      "movt r12, #:upper16:g_svc_inline_cnt_scratch\n"
      "str r3, [r12, #36]\n"
      ::: "r3", "r12", "memory");
}

[[gnu::always_inline]] inline void begin_call(uint32_t core, uint32_t object, uint32_t api,
                                              uint32_t control) {
  auto &sample = g_svc_inline_cnt_scratch;
  if (core == 0 && sample.phase == kArmed &&
      sample.expected_parent == object && sample.expected_api == api) {
    record_call_enter();
    sample.call_control = control;
    sample.phase = kCallUnderway;
  }
}

[[gnu::always_inline]] inline void begin_exit(uint32_t core, uint32_t object, uint32_t control) {
  auto &sample = g_svc_inline_cnt_scratch;
  if (core == 0 && sample.phase == kCallCaptured && sample.expected_child == object) {
    record_exit_enter();
    sample.exit_control = control;
    sample.phase = kExitUnderway;
  }
}

[[gnu::always_inline]] inline void finish_call(uint32_t core, uint32_t object) {
  auto &sample = g_svc_inline_cnt_scratch;
  if (core == 0 && sample.phase == kCallUnderway && sample.expected_child == object) {
    record_call_exit();
    sample.phase = kCallCaptured;
  }
}

[[gnu::always_inline]] inline void finish_exit(uint32_t core, uint32_t object) {
  auto &sample = g_svc_inline_cnt_scratch;
  if (core == 0 && sample.phase == kExitUnderway && sample.expected_parent == object) {
    record_exit_exit();
    sample.phase = kExitCaptured;
  }
}

[[gnu::always_inline]] inline void begin_mpu(uint32_t core, bool resume) {
  if (core != 0) return;
  auto &sample = g_svc_inline_cnt_scratch;
  const uint32_t phase = sample.phase;
  uint32_t window;
  if (phase == kCallUnderway) window = resume ? kCallResumeWindow : kCallNativeWindow;
  else if (phase == kExitUnderway) window = resume ? kExitResumeWindow : kExitNativeWindow;
  else return;
  sample.active_window = window + 1u;
  sample.windows[window].cycles = read_cyccnt();
}

[[gnu::always_inline]] inline void end_mpu(uint32_t core) {
  if (core != 0) return;
  auto &sample = g_svc_inline_cnt_scratch;
  const uint32_t active = sample.active_window;
  if (active != 0) {
    auto &window = sample.windows[active - 1u];
    const uint32_t end = read_cyccnt();
    window.cycles = end - window.cycles;
    sample.active_window = 0;
  }
}

[[gnu::always_inline]] inline void count_mpu_writes(uint32_t core, uint32_t writes) {
  if (core != 0) return;
  auto &sample = g_svc_inline_cnt_scratch;
  const uint32_t active = sample.active_window;
  if (active != 0) {
    auto &count = sample.windows[active - 1u].writes;
    count = count + writes;
  }
}

[[gnu::always_inline]] inline void count_dsb(uint32_t core) {
  if (core != 0) return;
  auto &sample = g_svc_inline_cnt_scratch;
  const uint32_t active = sample.active_window;
  if (active != 0) {
    auto &count = sample.windows[active - 1u].dsb;
    count = count + 1u;
  }
}

#endif // SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

} // namespace shizuku::svc_inline_cnt

#endif // SHIZUKU_SVC_INLINE_CNT_HPP
