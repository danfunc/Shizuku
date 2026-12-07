#include "shizuku/svc_inline_cnt.hpp"
#include <cassert>
#include <cstdint>

using namespace shizuku::svc_inline_cnt;

int main() {
  static_assert(SHIZUKU_RP2350_SVC_INLINE_CNT == 0,
                "default build must disable inline counter");
  static_assert(kTotalStaticStorageBytes <= 4096u,
                "static storage must stay within 4 KiB");

  // 1. Monotonic interval extraction including 32-bit CYCCNT wraparound.
  {
    scratch_t s{};
    s.t0 = 0xFFFFFFF0u;
    s.t1_call = 0xFFFFFFFCu; // +12
    s.t2_in = 0x00000010u;   // +20
    s.t2_out = 0x000000A0u;  // +144
    s.t3 = 0x000000B4u;      // +20
    s.t4 = 0x000000D0u;      // +28
    s.t1_exit = 0x000000DCu; // +12
    s.t5_in = 0x000000F0u;   // +20
    s.t5_out = 0x00000170u;  // +128
    s.t6 = 0x00000184u;      // +20
    s.phase = kExitCaptured;
    uint32_t out[kIntervalCount] = {};
    assert(extract_sample(s, false, false, out));
    assert(out[kT0ToT1] == 12u);
    assert(out[kT1ToT2In] == 20u);
    assert(out[kT2Body] == 144u);
    assert(out[kT2OutToT3] == 20u);
    assert(out[kT3ToT4] == 28u);
    assert(out[kT4ToT1Exit] == 12u);
    assert(out[kT1ExitToT5In] == 20u);
    assert(out[kT5Body] == 128u);
    assert(out[kT5OutToT6] == 20u);
    assert(out[kTotal] == 372u);
    assert(out[kFullRoundtrip] == 404u);

    uint32_t sum = 0;
    for (size_t i = 0; i < kTotal; ++i) sum += out[i];
    assert(sum == out[kFullRoundtrip]);
  }

  // U callee has no access to privileged timing scratch. The handler window
  // remains valid even when its t3/t4 fields are absent or stale.
  {
    scratch_t s{};
    s.t1_call = 100; s.t2_in = 110; s.t2_out = 130;
    s.t1_exit = 170; s.t5_in = 180; s.t5_out = 210;
    uint32_t out[kIntervalCount] = {};
    assert(extract_common_intervals(s, true, out));
    assert(out[kT2OutToT3] == 40u);
    assert(out[kT3ToT4] == 0u && out[kT4ToT1Exit] == 0u);
    assert(out[kTotal] == 110u);
    assert(!extract_common_intervals(s, false, out));
    s.t3 = 140; s.t4 = 160;
    assert(extract_common_intervals(s, false, out));
    assert(out[kT2OutToT3] == 10u && out[kT3ToT4] == 20u);
    assert(out[kT4ToT1Exit] == 10u);
    s.phase = kExitCaptured;
    s.call_control = 1;
    assert(extract_sample(s, true, false, out));
    assert(out[kFullRoundtrip] == 0u && out[kT0ToT1] == 0u && out[kT5OutToT6] == 0u);
    assert(!extract_sample(s, false, false, out));
    assert(!extract_sample(s, true, true, out));
    s.exit_control = 1;
    s.windows[kCallNativeWindow] = {7u, 2u, 0u};
    s.windows[kExitResumeWindow] = {23u, 0u, 1u};
    assert(extract_sample(s, true, true, out));
    assert(out[kCallNative] == 7u && out[kExitResume] == 23u);
    assert(out[kCallResume] == 0u && out[kExitNative] == 0u);
    s.active_window = kExitResumeWindow + 1u;
    assert(!extract_sample(s, true, true, out));
    s.active_window = 0;
    s.phase = kCallCaptured;
    assert(!extract_sample(s, true, true, out));
    s.t5_out = s.t5_in;
    assert(!extract_common_intervals(s, true, out));
  }

  // 2. Reject non-monotonic timestamps.
  {
    scratch_t bad{};
    bad.t1_call = 100u;
    bad.t2_in = 100u; // zero delta must fail
    uint32_t out[kIntervalCount] = {};
    assert(!extract_common_intervals(bad, true, out));

    bad.t2_in = 99u; // backward delta must fail
    assert(!extract_common_intervals(bad, true, out));
  }

  // 3. Exact median in 1024-sample window (even sample count: (v[511] + v[512]) / 2).
  {
    interval_hist_t h{};
    hist_init(h, 200u); // base = 192
    for (uint32_t i = 0; i < 512u; ++i) hist_record(h, 210u);
    for (uint32_t i = 0; i < 511u; ++i) hist_record(h, 212u);
    hist_record(h, 1500u); // outlier spike in coarse bin
    interval_stat_t st{};
    bool exact = false;
    hist_finalize(h, 1024u, st, exact);
    assert(exact);
    assert(st.min == 210u);
    assert(st.median == 211u); // (210 + 212) / 2
    assert(st.max == 1500u);
  }

  // 4. Underflow and coarse-bin quantile fallback keep min/max exact and median bounded.
  {
    interval_hist_t h{};
    hist_init(h, 500u); // base = 492
    for (uint32_t i = 0; i < 600u; ++i) hist_record(h, 100u); // underflow
    for (uint32_t i = 0; i < 424u; ++i) hist_record(h, 500u);
    interval_stat_t st{};
    bool exact = true;
    hist_finalize(h, 1024u, st, exact);
    assert(!exact);
    assert(st.min == 100u);
    assert(st.max == 500u);
    assert(st.median >= st.min && st.median <= st.max);
  }

  {
    interval_hist_t h{};
    hist_init(h, 10u); // base = 2, exact [2..57], coarse [58..]
    for (uint32_t i = 0; i < 100u; ++i) hist_record(h, 20u);
    for (uint32_t i = 0; i < 924u; ++i) hist_record(h, 200u); // coarse bin [186..217]
    interval_stat_t st{};
    bool exact = true;
    hist_finalize(h, 1024u, st, exact);
    assert(!exact);
    assert(st.min == 20u);
    assert(st.max == 200u);
    assert(st.median >= 194u && st.median <= 226u);
  }

  // 5. Per-round-trip MPU store and DSB totals sum the four windows (the on-target
  //    report divides these by the recorded rounds).
  {
    api_record_t r{};
    r.writes[kCallNativeWindow] = 3u;
    r.writes[kCallResumeWindow] = 2u;
    r.writes[kExitNativeWindow] = 0u;
    r.writes[kExitResumeWindow] = 5u;
    r.dsb[kCallNativeWindow] = 1u;
    r.dsb[kExitResumeWindow] = 1u;
    assert(round_trip_writes(r) == 10u);
    assert(round_trip_dsb(r) == 2u);
    assert(round_trip_writes(api_record_t{}) == 0u);
    // The on-target report passes the volatile record in place.
    volatile api_record_t vr{};
    vr.writes[kExitNativeWindow] = 4u;
    vr.dsb[kCallResumeWindow] = 3u;
    assert(round_trip_writes(vr) == 4u);
    assert(round_trip_dsb(vr) == 3u);
  }

  // 6. Consecutive-call period: only ordered, nonzero, non-wrapped pairs are accepted.
  {
    uint32_t p = 0xFFFFFFFFu;
    assert(period_between(1000u, 1700u, p));
    assert(p == 700u);
    assert(period_between(0xFFFFFFF0u, 0x00000010u, p)); // 32-bit CYCCNT wrap is still ordered
    assert(p == 0x20u);
    assert(!period_between(500u, 500u, p));              // zero period
    assert(!period_between(600u, 500u, p));              // backward (rejected, p untouched)
    assert(p == 0x20u);
    assert(!period_between(0u, 0x80000000u, p));         // delta >= 2^31 is not an ordered pair

    // Block reduction: a failed or interrupted round breaks the chain on both sides.
    const uint32_t t1[6] = {100u, 110u, 125u, 999u, 1010u, 1020u};
    const bool good[6] = {true, true, false, true, true, true};
    // Pairs: (100,110) ok; (110,125) round 2 bad -> drop; (125,999) bad -> drop;
    //        (999,1010) ok; (1010,1020) ok  => 3 accepted.
    uint32_t seen[5] = {}, n = 0;
    const uint32_t accepted = collect_block_periods(t1, good, [&](uint32_t v) { seen[n++] = v; });
    assert(accepted == 3u && n == 3u);
    assert(seen[0] == 10u && seen[1] == 11u && seen[2] == 10u);
    // Wrapped stamps inside a clean block are still ordered and counted.
    const uint32_t wt1[3] = {0xFFFFFFF0u, 0x00000008u, 0x00000018u};
    const bool wgood[3] = {true, true, true};
    uint32_t wsum = 0;
    assert(collect_block_periods(wt1, wgood, [&](uint32_t v) { wsum += v; }) == 2u);
    assert(wsum == 0x18u + 0x10u);
    // A backward stamp (not a clean wrap) is excluded.
    const uint32_t bt1[3] = {500u, 400u, 450u};
    assert(collect_block_periods(bt1, wgood, [](uint32_t) {}) == 1u);
    // Period bookkeeping: index, interval count and expected sample count.
    static_assert(kPeriod == kIntervalCount - 1u);
    static_assert(kIntervalCount == 16u);
    static_assert(kPeriodExpected == 32u * 31u);
    static_assert(sizeof(api_record_t::intervals) == kIntervalCount * sizeof(interval_stat_t));
  }

  return 0;
}
