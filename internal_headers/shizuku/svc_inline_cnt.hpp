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
};

struct shizuku_svc_inline_cnt_interval_t {
  uint32_t min;
  uint32_t median;
  uint32_t max;
};

struct shizuku_svc_inline_cnt_api_record_t {
  shizuku_svc_inline_cnt_interval_t intervals[10];
  uint32_t median_exact_mask;
  uint32_t ok;
};

struct shizuku_svc_inline_cnt_record_t {
  uint32_t magic;         // 0x53494E43 ("SINC")
  uint32_t version;       // 1
  uint32_t rounds;        // 1024
  uint32_t storage_bytes; // total static RAM used by scratch + record + workspace
  shizuku_svc_inline_cnt_api_record_t api4;
  shizuku_svc_inline_cnt_api_record_t api33;
};

#if SHIZUKU_RP2350_SVC_INLINE_CNT
extern volatile shizuku_svc_inline_cnt_scratch_t g_svc_inline_cnt_scratch;
extern volatile shizuku_svc_inline_cnt_record_t shizuku_rp2350_svc_inline_cnt_record;
#endif

} // extern "C"

namespace shizuku::svc_inline_cnt {

inline constexpr uint32_t kMagic = 0x53494E43u; // "SINC"
inline constexpr uint32_t kVersion = 1u;
inline constexpr uint32_t kRounds = 1024u;
inline constexpr uint32_t kWarmupRounds = 32u;
inline constexpr size_t kIntervalCount = 10u;
inline constexpr size_t kExactBins = 128u;
inline constexpr size_t kCoarseBins = 32u;
inline constexpr uint32_t kCoarseStep = 32u;
inline constexpr size_t kMaxStorageBytes = 4096u;
inline constexpr uintptr_t kDwtCyccntAddress = 0xE0001004u;

using scratch_t = shizuku_svc_inline_cnt_scratch_t;
using interval_stat_t = shizuku_svc_inline_cnt_interval_t;
using api_record_t = shizuku_svc_inline_cnt_api_record_t;
using record_t = shizuku_svc_inline_cnt_record_t;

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
  kTotal = 9,        // t0 -> t6: full roundtrip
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

static_assert(sizeof(scratch_t) == 44u, "scratch_t must be 44 bytes");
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

inline bool extract_intervals(const scratch_t &s, uint32_t (&out)[kIntervalCount]) {
  const uint32_t t0 = s.t0;
  const uint32_t t1c = s.t1_call;
  const uint32_t t2i = s.t2_in;
  const uint32_t t2o = s.t2_out;
  const uint32_t t3 = s.t3;
  const uint32_t t4 = s.t4;
  const uint32_t t1e = s.t1_exit;
  const uint32_t t5i = s.t5_in;
  const uint32_t t5o = s.t5_out;
  const uint32_t t6 = s.t6;
  if (!delta_valid(t0, t1c) || !delta_valid(t1c, t2i) || !delta_valid(t2i, t2o) ||
      !delta_valid(t2o, t3) || !delta_valid(t3, t4) || !delta_valid(t4, t1e) ||
      !delta_valid(t1e, t5i) || !delta_valid(t5i, t5o) || !delta_valid(t5o, t6) ||
      !delta_valid(t0, t6)) {
    return false;
  }
  out[kT0ToT1] = t1c - t0;
  out[kT1ToT2In] = t2i - t1c;
  out[kT2Body] = t2o - t2i;
  out[kT2OutToT3] = t3 - t2o;
  out[kT3ToT4] = t4 - t3;
  out[kT4ToT1Exit] = t1e - t4;
  out[kT1ExitToT5In] = t5i - t1e;
  out[kT5Body] = t5o - t5i;
  out[kT5OutToT6] = t6 - t5o;
  out[kTotal] = t6 - t0;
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

#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

[[gnu::always_inline]] inline uint32_t read_cyccnt() {
  return *reinterpret_cast<volatile uint32_t *>(kDwtCyccntAddress);
}

[[gnu::always_inline]] inline void record_svc_entry() {
  g_svc_inline_cnt_scratch.svc_entry = read_cyccnt();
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

#endif // SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)

} // namespace shizuku::svc_inline_cnt

#endif // SHIZUKU_SVC_INLINE_CNT_HPP
