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
    uint32_t out[kIntervalCount] = {};
    assert(extract_intervals(s, out));
    assert(out[kT0ToT1] == 12u);
    assert(out[kT1ToT2In] == 20u);
    assert(out[kT2Body] == 144u);
    assert(out[kT2OutToT3] == 20u);
    assert(out[kT3ToT4] == 28u);
    assert(out[kT4ToT1Exit] == 12u);
    assert(out[kT1ExitToT5In] == 20u);
    assert(out[kT5Body] == 128u);
    assert(out[kT5OutToT6] == 20u);
    assert(out[kTotal] == 404u);

    uint32_t sum = 0;
    for (size_t i = 0; i < kTotal; ++i) sum += out[i];
    assert(sum == out[kTotal]);
  }

  // 2. Reject non-monotonic timestamps.
  {
    scratch_t bad{};
    bad.t0 = 100u;
    bad.t1_call = 100u; // zero delta must fail
    uint32_t out[kIntervalCount] = {};
    assert(!extract_intervals(bad, out));

    bad.t1_call = 99u; // backward delta must fail
    assert(!extract_intervals(bad, out));
  }

  // 3. Exact median in 1024-sample window (even sample count: (v[511] + v[512]) / 2).
  {
    interval_hist_t h{};
    hist_init(h, 200u); // base = 192, exact covers [192..319]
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
    hist_init(h, 500u); // base = 492, exact [492..619]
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
    hist_init(h, 10u); // base = 2, exact [2..129], coarse [130..]
    for (uint32_t i = 0; i < 100u; ++i) hist_record(h, 20u);
    for (uint32_t i = 0; i < 924u; ++i) hist_record(h, 200u); // coarse bin (130+64..130+95)
    interval_stat_t st{};
    bool exact = true;
    hist_finalize(h, 1024u, st, exact);
    assert(!exact);
    assert(st.min == 20u);
    assert(st.max == 200u);
    assert(st.median >= 194u && st.median <= 226u);
  }

  return 0;
}
