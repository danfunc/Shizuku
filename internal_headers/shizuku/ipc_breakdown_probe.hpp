#pragma once
#include <cstdint>

namespace shizuku::ipc_breakdown {

inline constexpr uint32_t capacity = 1024;
inline constexpr uint32_t bin_count = 128;

enum slot_id : uint32_t {
  slot_p0 = 0,
  slot_p1a,
  slot_p1b,
  slot_p2,
  slot_p3,
  slot_p4,
  slot_p5,
  slot_p6,
  slot_p7,
  slot_r0,
  slot_r1a,
  slot_r1b,
  slot_r2,
  slot_r3,
  slot_r4,
  slot_r5,
  slot_r6,
  slot_count
};
static_assert(slot_count == 17);
inline constexpr uint32_t all_slots_mask = (1u << slot_count) - 1u;

enum interval_id : uint32_t {
  iv_call_entry = 0,
  iv_call_resolve,
  iv_call_frame,
  iv_call_mpu_obj,
  iv_call_invariant,
  iv_call_mpu_res,
  iv_call_exit,
  iv_callee_exc_gap,
  iv_ret_entry,
  iv_ret_unwind,
  iv_ret_mpu_obj,
  iv_ret_invariant,
  iv_ret_mpu_res,
  iv_ret_exit,
  iv_caller_exc_gap,
  iv_call_mpu_total,
  iv_ret_mpu_total,
  iv_roundtrip_sum,
  interval_count
};
static_assert(interval_count == 18);

inline constexpr slot_id span_start[15] = {
    slot_p0,  slot_p1b, slot_p2, slot_p3, slot_p4, slot_p5, slot_p6, slot_p7,
    slot_r0,  slot_r1b, slot_r2, slot_r3, slot_r4, slot_r5, slot_r6};
inline constexpr slot_id span_end[15] = {
    slot_p1a, slot_p2,  slot_p3, slot_p4, slot_p5, slot_p6, slot_p7, slot_r0,
    slot_r1a, slot_r2,  slot_r3, slot_r4, slot_r5, slot_r6, slot_count};

inline constexpr const char *interval_names[interval_count] = {
    "call_entry",     "call_resolve",   "call_frame",     "call_mpu_obj",
    "call_invariant", "call_mpu_res",   "call_exit",      "callee_exc_gap",
    "ret_entry",      "ret_unwind",     "ret_mpu_obj",    "ret_invariant",
    "ret_mpu_res",    "ret_exit",       "caller_exc_gap", "call_mpu_total",
    "ret_mpu_total",  "roundtrip_sum"};

inline constexpr uint32_t interval_overhead_mult[interval_count] = {
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 15};

struct dwt_sample {
  uint32_t cyc = 0;
  uint8_t cpi = 0, exc = 0, sleep = 0, lsu = 0, fold = 0;
};

struct dwt_delta {
  uint32_t cyc = 0;
  uint8_t cpi = 0, exc = 0, sleep = 0, lsu = 0, fold = 0;
  bool wrap_possible = false;
  int32_t inst = 0;
};

inline int32_t estimate_inst(uint32_t cyc, uint32_t cpi, uint32_t exc,
                             uint32_t sleep, uint32_t lsu, uint32_t fold) {
  return static_cast<int32_t>(cyc) - static_cast<int32_t>(cpi) -
         static_cast<int32_t>(exc) - static_cast<int32_t>(sleep) -
         static_cast<int32_t>(lsu) + static_cast<int32_t>(fold);
}

inline dwt_delta diff_dwt(const dwt_sample &before, const dwt_sample &after) {
  dwt_delta d;
  d.cyc = after.cyc - before.cyc;
  d.cpi = static_cast<uint8_t>(after.cpi - before.cpi);
  d.exc = static_cast<uint8_t>(after.exc - before.exc);
  d.sleep = static_cast<uint8_t>(after.sleep - before.sleep);
  d.lsu = static_cast<uint8_t>(after.lsu - before.lsu);
  d.fold = static_cast<uint8_t>(after.fold - before.fold);
  d.wrap_possible = d.cyc >= 256u;
  d.inst = estimate_inst(d.cyc, d.cpi, d.exc, d.sleep, d.lsu, d.fold);
  return d;
}

struct scalar_stat {
  int64_t min = 0, max = 0, sum = 0;
  uint32_t count = 0;
};

inline void add_stat(scalar_stat &s, int64_t value) {
  if (s.count == 0) s.min = s.max = value;
  if (value < s.min) s.min = value;
  if (value > s.max) s.max = value;
  s.sum += value;
  ++s.count;
}

// Adaptive-base width=1 histogram: seeds 4 samples, locks base = min - 16
// (clamped >= 0 for nonnegative inputs) so normal jitter gets 1-cycle exact
// medians while rare IRQ outliers spill cleanly into overflow.
struct histogram {
  int64_t min = 0, max = 0, sum = 0;
  int64_t base = 0;
  int64_t seed[4] = {};
  uint32_t count = 0, underflow = 0, overflow = 0;
  bool base_locked = false;
  uint16_t bins[bin_count] = {};
};

struct median_range {
  bool known = false;
  int64_t lo = 0, hi = 0;
};

inline void classify(histogram &h, int64_t value) {
  const int64_t offset = value - h.base;
  if (offset < 0) ++h.underflow;
  else if (offset >= int64_t(bin_count)) ++h.overflow;
  else ++h.bins[uint32_t(offset)];
}

inline void add(histogram &h, int64_t value) {
  if (h.count == 0) h.min = h.max = value;
  if (value < h.min) h.min = value;
  if (value > h.max) h.max = value;
  h.sum += value;
  if (!h.base_locked) {
    h.seed[h.count++] = value;
    if (h.count == 4) {
      int64_t min_seed = h.seed[0];
      for (uint32_t i = 1; i < 4; ++i)
        if (h.seed[i] < min_seed) min_seed = h.seed[i];
      h.base = (min_seed > 16) ? (min_seed - 16) : (min_seed < 0 ? min_seed : 0);
      h.base_locked = true;
      for (uint32_t i = 0; i < 4; ++i) classify(h, h.seed[i]);
    }
    return;
  }
  ++h.count;
  classify(h, value);
}

inline median_range median(const histogram &h) {
  if (!h.count) return {};
  if (!h.base_locked) {
    int64_t tmp[4]{};
    for (uint32_t i = 0; i < h.count; ++i) tmp[i] = h.seed[i];
    for (uint32_t i = 1; i < h.count; ++i) {
      const int64_t v = tmp[i];
      uint32_t j = i;
      while (j && tmp[j - 1] > v) { tmp[j] = tmp[j - 1]; --j; }
      tmp[j] = v;
    }
    const int64_t m = tmp[(h.count - 1) / 2];
    return {true, m, m};
  }
  const uint32_t rank = (h.count - 1) / 2;
  uint32_t seen = h.underflow;
  if (rank < seen) return {};
  for (uint32_t i = 0; i < bin_count; ++i) {
    seen += h.bins[i];
    if (rank < seen) {
      const int64_t val = h.base + int64_t(i);
      return {true, val, val};
    }
  }
  return {};
}

inline int64_t corrected(int64_t raw, int64_t overhead) { return raw - overhead; }

struct interval_metrics {
  histogram cyc;
  scalar_stat cpi, exc, sleep, lsu, fold, inst;
  uint32_t wrap_count = 0;
};

inline void record_interval(interval_metrics &m, const dwt_delta &d) {
  add(m.cyc, static_cast<int64_t>(d.cyc));
  add_stat(m.cpi, d.cpi);
  add_stat(m.exc, d.exc);
  add_stat(m.sleep, d.sleep);
  add_stat(m.lsu, d.lsu);
  add_stat(m.fold, d.fold);
  add_stat(m.inst, d.inst);
  if (d.wrap_possible) ++m.wrap_count;
}

struct state {
  interval_metrics *metrics = nullptr;
  dwt_sample slots[slot_count] = {};
  dwt_sample entry_stamp{};
  uint32_t slots_hit_mask = 0;
  uintptr_t context = 0;
  uint32_t parent = 0, child = 0, api = 0, depth = 0;
  uint32_t count = 0, rejected = 0, phase = 0;
  uint32_t mpu_writes[2] = {}, mpu_skips[2] = {}, mpu_dsbs[2] = {};
  bool armed = false;
};

inline void accumulate(state &s, const dwt_sample &p0_next) {
  if (!s.metrics) return;
  uint32_t sum_cyc = 0, sum_cpi = 0, sum_exc = 0, sum_sleep = 0, sum_lsu = 0, sum_fold = 0;
  bool any_wrap = false;
  dwt_delta iv_mpu[4]{};
  for (uint32_t i = 0; i < 15; ++i) {
    const dwt_sample &a = s.slots[span_start[i]];
    const dwt_sample &b = (i == 14) ? p0_next : s.slots[span_end[i]];
    const dwt_delta d = diff_dwt(a, b);
    record_interval(s.metrics[i], d);
    sum_cyc += d.cyc;
    sum_cpi += d.cpi;
    sum_exc += d.exc;
    sum_sleep += d.sleep;
    sum_lsu += d.lsu;
    sum_fold += d.fold;
    if (d.wrap_possible) any_wrap = true;
    if (i == iv_call_mpu_obj) iv_mpu[0] = d;
    else if (i == iv_call_mpu_res) iv_mpu[1] = d;
    else if (i == iv_ret_mpu_obj) iv_mpu[2] = d;
    else if (i == iv_ret_mpu_res) iv_mpu[3] = d;
  }
  auto combine2 = [&](interval_id id, const dwt_delta &x, const dwt_delta &y) {
    const uint32_t cyc = x.cyc + y.cyc;
    const uint32_t cpi = uint32_t(x.cpi) + y.cpi;
    const uint32_t exc = uint32_t(x.exc) + y.exc;
    const uint32_t sleep = uint32_t(x.sleep) + y.sleep;
    const uint32_t lsu = uint32_t(x.lsu) + y.lsu;
    const uint32_t fold = uint32_t(x.fold) + y.fold;
    add(s.metrics[id].cyc, static_cast<int64_t>(cyc));
    add_stat(s.metrics[id].cpi, cpi);
    add_stat(s.metrics[id].exc, exc);
    add_stat(s.metrics[id].sleep, sleep);
    add_stat(s.metrics[id].lsu, lsu);
    add_stat(s.metrics[id].fold, fold);
    add_stat(s.metrics[id].inst, estimate_inst(cyc, cpi, exc, sleep, lsu, fold));
    if (x.wrap_possible || y.wrap_possible) ++s.metrics[id].wrap_count;
  };
  combine2(iv_call_mpu_total, iv_mpu[0], iv_mpu[1]);
  combine2(iv_ret_mpu_total, iv_mpu[2], iv_mpu[3]);
  add(s.metrics[iv_roundtrip_sum].cyc, static_cast<int64_t>(sum_cyc));
  add_stat(s.metrics[iv_roundtrip_sum].cpi, sum_cpi);
  add_stat(s.metrics[iv_roundtrip_sum].exc, sum_exc);
  add_stat(s.metrics[iv_roundtrip_sum].sleep, sum_sleep);
  add_stat(s.metrics[iv_roundtrip_sum].lsu, sum_lsu);
  add_stat(s.metrics[iv_roundtrip_sum].fold, sum_fold);
  add_stat(s.metrics[iv_roundtrip_sum].inst,
           estimate_inst(sum_cyc, sum_cpi, sum_exc, sum_sleep, sum_lsu, sum_fold));
  if (any_wrap) ++s.metrics[iv_roundtrip_sum].wrap_count;
}

inline void record_entry_stamp(state &s, const dwt_sample &stamp) {
  if (s.armed) s.entry_stamp = stamp;
}

inline bool begin_body(state &s, uint32_t api, uintptr_t context,
                       uint32_t owner, uint32_t depth, const dwt_sample &p1a) {
  if (!s.armed) return false;
  if (s.phase == 4) {
    if (api == s.api && context == s.context && owner == s.parent && depth == s.depth) {
      if (s.slots_hit_mask == all_slots_mask) {
        accumulate(s, s.entry_stamp);
        ++s.count;
      } else {
        ++s.rejected;
      }
      if (s.count >= capacity) {
        s.phase = 0;
        s.armed = false;
        s.slots_hit_mask = 0;
        return false;
      }
      s.slots[slot_p0] = s.entry_stamp;
      s.slots[slot_p1a] = p1a;
      s.slots_hit_mask = (1u << slot_p0) | (1u << slot_p1a);
      s.phase = 1;
      return true;
    }
    ++s.rejected;
    s.phase = 0;
    s.slots_hit_mask = 0;
    return false;
  }
  if (s.phase == 0) {
    if (s.count >= capacity) {
      s.armed = false;
      return false;
    }
    if (api != s.api || owner != s.parent) return false;
    s.context = context;
    s.depth = depth;
    s.slots[slot_p0] = s.entry_stamp;
    s.slots[slot_p1a] = p1a;
    s.slots_hit_mask = (1u << slot_p0) | (1u << slot_p1a);
    s.phase = 1;
    return true;
  }
  if (s.phase == 2) {
    if (api == 2 && context == s.context && owner == s.child && depth == s.depth + 1) {
      s.slots[slot_r0] = s.entry_stamp;
      s.slots[slot_r1a] = p1a;
      s.slots_hit_mask |= (1u << slot_r0) | (1u << slot_r1a);
      s.phase = 3;
      return true;
    }
    ++s.rejected;
    s.phase = 0;
    s.slots_hit_mask = 0;
    return false;
  }
  ++s.rejected;
  s.phase = 0;
  s.slots_hit_mask = 0;
  return false;
}

inline void end_body(state &s, const dwt_sample &p1b) {
  if (!s.armed) return;
  if (s.phase == 1) {
    s.slots[slot_p1b] = p1b;
    s.slots_hit_mask |= (1u << slot_p1b);
  } else if (s.phase == 3) {
    s.slots[slot_r1b] = p1b;
    s.slots_hit_mask |= (1u << slot_r1b);
  }
}

inline void mark_slot(state &s, uint32_t slot, const dwt_sample &stamp) {
  if (!s.armed || slot >= slot_count) return;
  if (slot >= slot_p2 && slot <= slot_p6) {
    if (s.phase != 1) return;
  } else if (slot >= slot_r2 && slot <= slot_r5) {
    if (s.phase != 3) return;
  } else {
    return;
  }
  s.slots[slot] = stamp;
  s.slots_hit_mask |= (1u << slot);
}

inline void mark_resumed(state &s, const dwt_sample &stamp) {
  if (!s.armed) return;
  if (s.phase == 1) {
    s.slots[slot_p7] = stamp;
    s.slots_hit_mask |= (1u << slot_p7);
    s.phase = 2;
  } else if (s.phase == 3) {
    s.slots[slot_r6] = stamp;
    s.slots_hit_mask |= (1u << slot_r6);
    s.phase = 4;
  }
}

inline void record_mpu(state &s, uint32_t writes, bool dsb) {
  if (!s.armed || (s.phase != 1 && s.phase != 3)) return;
  const uint32_t side = (s.phase == 1) ? 0u : 1u;
  if (dsb) ++s.mpu_dsbs[side];
  else if (writes) s.mpu_writes[side] += writes;
  else ++s.mpu_skips[side];
}

template <class Board>
void report_histogram_simple(const char *name, const histogram &h,
                             bool correction_known, int64_t overhead) {
  const auto m = median(h);
  Board::diag_printf(
      "[IPC-HIST] %s n=%lu min=%lld max=%lld sum=%lld base=%lld under=%lu over=%lu\n",
      name, (unsigned long)h.count, (long long)h.min, (long long)h.max,
      (long long)h.sum, (long long)h.base, (unsigned long)h.underflow,
      (unsigned long)h.overflow);
  Board::diag_drain();
  if (m.known) {
    Board::diag_printf("[IPC-MEDIAN] %s raw=%lld\n", name, (long long)m.lo);
    Board::diag_drain();
    if (correction_known) {
      Board::diag_printf(
          "[IPC-CORRECTED] %s min=%lld max=%lld median=%lld overhead=%lld\n",
          name, (long long)corrected(h.min, overhead),
          (long long)corrected(h.max, overhead),
          (long long)corrected(m.lo, overhead), (long long)overhead);
      Board::diag_drain();
    }
  } else {
    Board::diag_printf("[IPC-MEDIAN] %s unknown (empty or under/overflow)\n", name);
    Board::diag_drain();
  }
}

template <class Board>
void report_all(const char *route_name, const state &s,
                const interval_metrics *metrics,
                const interval_metrics &empty_read,
                uint32_t dwt_ctrl_before, uint32_t dwt_ctrl_after,
                bool prfcnt_supported, bool prfcnt_active,
                const dwt_delta &sanity) {
  const auto empty_med = median(empty_read.cyc);
  const bool empty_known = empty_med.known;
  const int64_t empty_cyc = empty_known ? empty_med.lo : 0;

  Board::diag_printf(
      "[IPC-DWT] route=%s ctrl_before=0x%08lx ctrl_after=0x%08lx noprfcnt=%u active=%u "
      "sanity_cyc=%lu sanity_cpi=%u sanity_exc=%u sanity_sleep=%u sanity_lsu=%u sanity_fold=%u\n",
      route_name, (unsigned long)dwt_ctrl_before, (unsigned long)dwt_ctrl_after,
      prfcnt_supported ? 0u : 1u, prfcnt_active ? 1u : 0u,
      (unsigned long)sanity.cyc, (unsigned)sanity.cpi, (unsigned)sanity.exc,
      (unsigned)sanity.sleep, (unsigned)sanity.lsu, (unsigned)sanity.fold);
  Board::diag_drain();

  Board::diag_printf(
      "[IPC-BREAKDOWN] route=%s n=%lu rejected=%lu phase=%lu prfcnt=%u\n",
      route_name, (unsigned long)s.count, (unsigned long)s.rejected,
      (unsigned long)s.phase, prfcnt_active ? 1u : 0u);
  Board::diag_drain();

  Board::diag_printf(
      "[IPC-EMPTY] route=%s n=%lu cyc_min=%lld cyc_med=%lld cyc_max=%lld cyc_sum=%lld "
      "cpi_sum=%lld exc_sum=%lld sleep_sum=%lld lsu_sum=%lld fold_sum=%lld inst_sum=%lld wrap=%lu\n",
      route_name, (unsigned long)empty_read.cyc.count,
      (long long)empty_read.cyc.min, (long long)(empty_known ? empty_med.lo : -1),
      (long long)empty_read.cyc.max, (long long)empty_read.cyc.sum,
      (long long)empty_read.cpi.sum, (long long)empty_read.exc.sum,
      (long long)empty_read.sleep.sum, (long long)empty_read.lsu.sum,
      (long long)empty_read.fold.sum, (long long)empty_read.inst.sum,
      (unsigned long)empty_read.wrap_count);
  Board::diag_drain();

  Board::diag_printf(
      "[IPC-MPU-CNT] route=%s call_writes=%lu call_skips=%lu call_dsb=%lu "
      "ret_writes=%lu ret_skips=%lu ret_dsb=%lu\n",
      route_name, (unsigned long)s.mpu_writes[0], (unsigned long)s.mpu_skips[0],
      (unsigned long)s.mpu_dsbs[0], (unsigned long)s.mpu_writes[1],
      (unsigned long)s.mpu_skips[1], (unsigned long)s.mpu_dsbs[1]);
  Board::diag_drain();

  for (uint32_t i = 0; i < interval_count; ++i) {
    const auto &m = metrics[i];
    const auto med = median(m.cyc);
    const int64_t mult = static_cast<int64_t>(interval_overhead_mult[i]);
    const int64_t oh = empty_cyc * mult;
    const int64_t raw_med = med.known ? med.lo : -1;
    const int64_t net_min = empty_known ? (m.cyc.min - oh) : m.cyc.min;
    const int64_t net_med = (empty_known && med.known) ? (med.lo - oh) : -1;
    const int64_t net_max = empty_known ? (m.cyc.max - oh) : m.cyc.max;

    Board::diag_printf(
        "[IPC-IV] route=%s id=%lu name=%s n=%lu raw=%lld/%lld/%lld net=%lld/%lld/%lld "
        "sum=%lld mult=%lld under=%lu over=%lu wrap=%lu "
        "cpi=%lld exc=%lld sleep=%lld lsu=%lld fold=%lld inst=%lld\n",
        route_name, (unsigned long)i, interval_names[i], (unsigned long)m.cyc.count,
        (long long)m.cyc.min, (long long)raw_med, (long long)m.cyc.max,
        (long long)net_min, (long long)net_med, (long long)net_max,
        (long long)m.cyc.sum, (long long)mult,
        (unsigned long)m.cyc.underflow, (unsigned long)m.cyc.overflow,
        (unsigned long)m.wrap_count,
        (long long)m.cpi.sum, (long long)m.exc.sum, (long long)m.sleep.sum,
        (long long)m.lsu.sum, (long long)m.fold.sum, (long long)m.inst.sum);
    Board::diag_drain();

    if constexpr (!requires { Board::summary_only; }) {
    if (m.cyc.base_locked) {
      Board::diag_printf("[IPC-BINS] route=%s id=%lu base=%lld bins=",
                         route_name, (unsigned long)i, (long long)m.cyc.base);
      bool first = true;
      for (uint32_t b = 0; b < bin_count; ++b) {
        if (m.cyc.bins[b]) {
          Board::diag_printf("%s%lu:%u", first ? "" : ",", (unsigned long)b,
                             (unsigned)m.cyc.bins[b]);
          first = false;
        }
      }
      Board::diag_printf("\n");
      Board::diag_drain();
    }
    }
  }
}

} // namespace shizuku::ipc_breakdown
