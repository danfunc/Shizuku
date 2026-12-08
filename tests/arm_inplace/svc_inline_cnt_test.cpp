#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/svc_direct.hpp"
#include <cassert>
#include <cstdint>

using namespace shizuku::svc_inline_cnt;

#ifndef SHIZUKU_RP2350_SVC_INLINE_LOOP
#define SHIZUKU_RP2350_SVC_INLINE_LOOP 0
#endif

int main() {
  static_assert(SHIZUKU_RP2350_SVC_INLINE_CNT == 0,
                "default build must disable inline counter");
  static_assert(SHIZUKU_RP2350_SVC_INLINE_LOOP == 0,
                "default build must disable inline loop");
  static_assert(kTotalStaticStorageBytes <= 4096u,
                "static storage must stay within 4 KiB");
  static_assert(shizuku::svc_direct_of((uintptr_t)shizuku::object_api::EXIT_METHOD) ==
                    shizuku::svc_direct_kind::EXIT_METHOD &&
                shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD) ==
                    shizuku::svc_direct_kind::CALL_METHOD &&
                shizuku::svc_direct_of((uintptr_t)shizuku::object_api::CALL_METHOD_DESCRIPTOR) ==
                    shizuku::svc_direct_kind::CALL_DESCRIPTOR,
                "API 2/4/33 must use direct SVC dispatch");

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

  // 7. Loop net subtraction & per-roundtrip calculation (normal, empty > total, N=0, overflow).
  {
    // 7a. Normal case with remainder, tenths rounding, and empty-loop MPU/DSB subtraction.
    const auto ok = compute_loop_net(956000u, 10240u, 1024u, 12293u, 5u, 2050u, 2u);
    assert(ok.valid);
    assert(ok.net_cycles == 945760u);
    assert(ok.per_call_whole == 923u);
    assert(ok.per_call_rem == 608u);
    assert(ok.per_call_int == 923u);
    assert(ok.per_call_frac == 6u);
    assert(ok.net_writes == 12288u);
    assert(ok.writes_whole == 12u && ok.writes_rem == 0u);
    assert(ok.writes_int == 12u && ok.writes_frac == 0u);
    assert(ok.net_dsb == 2048u);
    assert(ok.dsb_whole == 2u && ok.dsb_rem == 0u);
    assert(ok.dsb_int == 2u && ok.dsb_frac == 0u);

    // 7b. Rounding carry to next whole integer (923 + 998/1024 -> 924.0).
    const auto carry = compute_loop_net(946150u, 0u, 1024u);
    assert(carry.valid);
    assert(carry.per_call_whole == 923u);
    assert(carry.per_call_rem == 998u);
    assert(carry.per_call_int == 924u);
    assert(carry.per_call_frac == 0u);

    // 7c. Empty loop > total cycles / writes / DSB must fail closed.
    const auto empty_gt_cyc = compute_loop_net(1000u, 1001u, 1024u);
    assert(!empty_gt_cyc.valid && empty_gt_cyc.net_cycles == 0u);
    const auto empty_gt_writes = compute_loop_net(2000u, 1000u, 1024u, 4u, 5u, 0u, 0u);
    assert(!empty_gt_writes.valid);
    const auto empty_gt_dsb = compute_loop_net(2000u, 1000u, 1024u, 10u, 0u, 1u, 2u);
    assert(!empty_gt_dsb.valid);

    // 7d. N = 0 must fail closed (no division by zero).
    const auto zero_n = compute_loop_net(1000u, 100u, 0u, 12u, 0u, 2u, 0u);
    assert(!zero_n.valid && zero_n.per_call_whole == 0u);

    // 7e. Overflow protection:
    //     - Intermediate net * 10 > UINT32_MAX with N=1024 must not wrap 32-bit.
    const auto large_net = compute_loop_net(0x30000000u, 0u, 1024u);
    assert(large_net.valid);
    assert(large_net.net_cycles == 0x30000000u);
    assert(large_net.per_call_whole == 786432u && large_net.per_call_rem == 0u);
    assert(large_net.per_call_int == 786432u && large_net.per_call_frac == 0u);
    //     - Result tenths exceeding UINT32_MAX (e.g. N=1, net > UINT32_MAX / 10) must fail closed.
    const auto tenths_ok_edge = compute_loop_net(429496729u, 0u, 1u);
    assert(tenths_ok_edge.valid && tenths_ok_edge.per_call_int == 429496729u &&
           tenths_ok_edge.per_call_frac == 0u);
    const auto tenths_overflow = compute_loop_net(429496730u, 0u, 1u);
    assert(!tenths_overflow.valid);
    const auto writes_overflow = compute_loop_net(1000u, 0u, 1u, 0x20000000u, 0u, 0u, 0u);
    assert(!writes_overflow.valid);
    const auto dsb_overflow = compute_loop_net(1000u, 0u, 1u, 0u, 0u, 0x20000000u, 0u);
    assert(!dsb_overflow.valid);
  }

  // 8. MPU microbench aggregation: min, median, empty subtraction, and non-negative clamping.
  {
    static_assert(kMpuBenchSamples == 256u);

    // 8a. Odd-count unsorted array -> exact min, median, and subtracted net values.
    uint32_t odd[5] = {40u, 12u, 20u, 15u, 100u};
    const auto odd_stat = summarize_mpu_bench(odd, 4u, 6u);
    assert(odd_stat.min == 12u);
    assert(odd_stat.median == 20u);
    assert(odd_stat.net_min == 8u);
    assert(odd_stat.net_median == 14u);

    // 8b. N=256 even-count unsorted array -> average of middle pair (v[127] + v[128]) / 2.
    uint32_t bench[kMpuBenchSamples] = {};
    for (uint32_t i = 0; i < 127u; ++i) bench[i] = 14u;
    bench[127] = 15u;
    bench[128] = 17u;
    for (uint32_t i = 129u; i < kMpuBenchSamples - 1u; ++i) bench[i] = 18u;
    bench[kMpuBenchSamples - 1u] = 999u; // spike
    // Permute entries so sorting is genuinely exercised.
    for (uint32_t i = 0; i < kMpuBenchSamples / 2u; ++i) {
      const uint32_t tmp = bench[i];
      bench[i] = bench[kMpuBenchSamples - 1u - i];
      bench[kMpuBenchSamples - 1u - i] = tmp;
    }
    const auto bench_stat = summarize_mpu_bench(bench, 4u, 4u);
    assert(bench_stat.min == 14u);
    assert(bench_stat.median == 16u); // (15 + 17) / 2
    assert(bench_stat.net_min == 10u);
    assert(bench_stat.net_median == 12u);

    // 8c. Baseline larger than measured min/median must clamp net to 0 (no underflow).
    const auto clamped = compute_mpu_bench_stat(3u, 5u, 4u, 6u);
    assert(clamped.min == 3u && clamped.median == 5u);
    assert(clamped.net_min == 0u && clamped.net_median == 0u);
    assert(clamp_sub_u32(5u, 5u) == 0u);
    assert(clamp_sub_u32(4u, 10u) == 0u);

    // 8d. Large uint32_t median pair must not overflow 32-bit addition.
    uint32_t hi[2] = {0xFFFFFFFFu, 0xFFFFFFFEu};
    const auto hi_stat = summarize_mpu_bench(hi, 0xFFFFFFF0u, 0xFFFFFFFFu);
    assert(hi_stat.min == 0xFFFFFFFEu);
    assert(hi_stat.median == 0xFFFFFFFEu);
    assert(hi_stat.net_min == 14u);
    assert(hi_stat.net_median == 0u);

    // 8e. Empty/null input fails closed to zero.
    const auto empty_in = summarize_mpu_bench_inplace(nullptr, 10u, 4u, 4u);
    assert(empty_in.min == 0u && empty_in.median == 0u &&
           empty_in.net_min == 0u && empty_in.net_median == 0u);
    uint32_t dummy[1] = {10u};
    const auto zero_cnt = summarize_mpu_bench_inplace(dummy, 0u, 4u, 4u);
    assert(zero_cnt.min == 0u && zero_cnt.median == 0u &&
           zero_cnt.net_min == 0u && zero_cnt.net_median == 0u);
  }

  // 9. Loop-only mode (svc_inline_loop) uses compute_loop_net with 0 MPU writes/DSB.
  {
    const auto loop_only = compute_loop_net(946000u, 10240u, 1024u);
    assert(loop_only.valid);
    assert(loop_only.net_cycles == 935760u);
    assert(loop_only.per_call_whole == 913u);
    assert(loop_only.per_call_rem == 848u);
    assert(loop_only.per_call_int == 913u);
    assert(loop_only.per_call_frac == 8u);
    assert(loop_only.net_writes == 0u && loop_only.writes_int == 0u && loop_only.writes_frac == 0u);
    assert(loop_only.net_dsb == 0u && loop_only.dsb_int == 0u && loop_only.dsb_frac == 0u);
  }

  return 0;
}
