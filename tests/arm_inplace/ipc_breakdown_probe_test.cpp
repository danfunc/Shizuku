#include <cassert>
#include <cstdarg>
#include <cstdio>
#include <string>
#include "shizuku/ipc_breakdown_probe.hpp"
using namespace shizuku::ipc_breakdown;

struct fake_board {
  inline static std::string output;
  static void diag_printf(const char *format, ...) {
    char buffer[1024];
    va_list args;
    va_start(args, format);
    std::vsnprintf(buffer, sizeof(buffer), format, args);
    va_end(args);
    output += buffer;
  }
  static void diag_drain() {}
};

static dwt_sample make_sample(uint32_t cyc, uint8_t cpi, uint8_t exc,
                              uint8_t sleep, uint8_t lsu, uint8_t fold) {
  dwt_sample s;
  s.cyc = cyc;
  s.cpi = cpi;
  s.exc = exc;
  s.sleep = sleep;
  s.lsu = lsu;
  s.fold = fold;
  return s;
}

int main() {
  static_assert(slot_count == 17 && interval_count == 18);
  static_assert(all_slots_mask == ((1u << 17) - 1u));

  // 1. Adaptive-base width=1 histogram median & outlier resilience
  histogram small{};
  assert(!median(small).known);
  add(small, 42);
  assert(median(small).known && median(small).lo == 42 && median(small).hi == 42);
  add(small, 10);
  add(small, 30);
  assert(median(small).known && median(small).lo == 30 && median(small).hi == 30);

  histogram h{};
  // First 4 samples seed base = min(1046, 1046, 1047, 1500) - 16 = 1030; covers [1030..1157]
  add(h, 1046);
  add(h, 1500); // IRQ spike -> goes to overflow once locked!
  add(h, 1047);
  add(h, 1046);
  assert(h.base_locked && h.base == 1030);
  assert(h.overflow == 1 && h.underflow == 0);
  for (int i = 0; i < 6; ++i) add(h, 1046);
  add(h, 900);  // underflow
  add(h, 2500); // overflow
  auto m = median(h);
  assert(m.known && m.lo == 1046 && m.hi == 1046);
  assert(h.count == 12 && h.underflow == 1 && h.overflow == 2);
  assert(corrected(m.lo, 12) == 1034);

  // 2. diff_dwt 8-bit wraparound and wrap_possible detection
  const dwt_sample a = make_sample(UINT32_MAX - 10, 250, 200, 10, 255, 254);
  const dwt_sample b = make_sample(89, 5, 10, 12, 2, 1); // cyc=100, cpi=11, exc=66, sleep=2, lsu=3, fold=3
  const dwt_delta d = diff_dwt(a, b);
  assert(d.cyc == 100 && d.cpi == 11 && d.exc == 66 && d.sleep == 2 && d.lsu == 3 && d.fold == 3);
  assert(!d.wrap_possible);
  assert(d.inst == (100 - 11 - 66 - 2 - 3 + 3)); // 21

  const dwt_sample c = make_sample(300, 10, 10, 0, 10, 5);
  const dwt_delta dw = diff_dwt(make_sample(0, 0, 0, 0, 0, 0), c);
  assert(dw.cyc == 300 && dw.wrap_possible);

  // 3. Full 17-slot + p0_next state machine, telescoping sum, 32-bit counters, MPU counts, capacity=1024
  interval_metrics metrics[interval_count]{};
  state s{};
  s.metrics = metrics;
  s.parent = 10;
  s.child = 11;
  s.api = 33;
  s.armed = true;

  // Unrelated API ignored in phase 0
  record_entry_stamp(s, make_sample(1, 0, 0, 0, 0, 0));
  assert(!begin_body(s, 4, 100, 10, 2, make_sample(5, 0, 0, 0, 0, 0)));
  assert(s.phase == 0 && s.count == 0);

  // Drive capacity + 1 iterations so all 1024 samples complete via p0_next
  uint32_t t = 1000;
  uint8_t cpi = 0, exc = 0, slp = 0, lsu = 0, fld = 0;
  auto step = [&](uint32_t dc, uint8_t dcpi, uint8_t dexc, uint8_t dlsu, uint8_t dfld) {
    t += dc;
    cpi = uint8_t(cpi + dcpi);
    exc = uint8_t(exc + dexc);
    lsu = uint8_t(lsu + dlsu);
    fld = uint8_t(fld + dfld);
    return make_sample(t, cpi, exc, slp, lsu, fld);
  };

  for (uint32_t iter = 0; iter <= capacity; ++iter) {
    const dwt_sample p0 = step(50, 2, 10, 1, 1); // also acts as caller_exc_gap for iter > 0!
    record_entry_stamp(s, p0);
    const bool active = begin_body(s, 33, 100, 10, 2, step(20, 1, 0, 1, 0));
    if (iter == capacity) {
      assert(!active);
      break;
    }
    assert(active && s.phase == 1);
    end_body(s, step(40, 0, 0, 0, 0)); // bookkeeping p1b-p1a=40, excluded from intervals!
    mark_slot(s, slot_p2, step(30, 1, 0, 2, 1)); // call_resolve = 30
    mark_slot(s, slot_p3, step(40, 2, 0, 3, 0)); // call_frame = 40
    record_mpu(s, 3, false);
    record_mpu(s, 0, false);
    mark_slot(s, slot_p4, step(25, 0, 0, 4, 0)); // call_mpu_obj = 25
    mark_slot(s, slot_p5, step(35, 1, 0, 1, 1)); // call_invariant = 35
    record_mpu(s, 3, false);
    record_mpu(s, 0, true);
    mark_slot(s, slot_p6, step(30, 0, 0, 2, 0)); // call_mpu_res = 30
    mark_resumed(s, step(20, 1, 0, 1, 0));       // call_exit = 20
    assert(s.phase == 2);

    // Callee + EXC gap = 80
    record_entry_stamp(s, step(80, 3, 12, 2, 2));
    assert(begin_body(s, 2, 100, 11, 3, step(20, 1, 0, 1, 0))); // ret_entry = 20
    assert(s.phase == 3);
    end_body(s, step(5, 0, 0, 0, 0)); // ret bookkeeping 5 cyc, excluded
    mark_slot(s, slot_r2, step(45, 2, 0, 3, 1)); // ret_unwind = 45
    record_mpu(s, 3, false);
    mark_slot(s, slot_r3, step(20, 0, 0, 2, 0)); // ret_mpu_obj = 20
    mark_slot(s, slot_r4, step(30, 1, 0, 1, 0)); // ret_invariant = 30
    record_mpu(s, 3, false);
    record_mpu(s, 0, true);
    mark_slot(s, slot_r5, step(25, 0, 0, 2, 0)); // ret_mpu_res = 25
    mark_resumed(s, step(20, 1, 0, 1, 0));       // ret_exit = 20
    assert(s.phase == 4);
  }

  assert(!s.armed && s.count == capacity && s.rejected == 0 && s.phase == 0);
  // Check MPU counts match exact 1024 iterations (not 1025!)
  assert(s.mpu_writes[0] == 6u * capacity && s.mpu_skips[0] == capacity && s.mpu_dsbs[0] == capacity);
  assert(s.mpu_writes[1] == 6u * capacity && s.mpu_skips[1] == 0 && s.mpu_dsbs[1] == capacity);

  // Sum of 15 intervals:
  // call: 20 + 30 + 40 + 25 + 35 + 30 + 20 = 200
  // gap: 80
  // ret: 20 + 45 + 20 + 30 + 25 + 20 = 160
  // caller_exc_gap: 50
  // Total = 490 cyc (> 255, yet wrap_count == 0 because every span < 256!)
  // Check 32-bit non-wrapping sum of counters across all 15 intervals:
  // cpi = (1+1+2+0+1+0+1) + 3 + (1+2+0+1+0+1) + 2 = 16
  // exc = 0 + 12 + 0 + 10 = 22
  // lsu = (1+2+3+4+1+2+1) + 2 + (1+3+2+1+2+1) + 1 = 27
  // fold = (0+1+0+0+1+0+0) + 2 + (0+1+0+0+0+0) + 1 = 6
  // inst = 490 - 16 - 22 - 0 - 27 + 6 = 431
  assert(metrics[iv_roundtrip_sum].cyc.count == capacity);
  assert(metrics[iv_roundtrip_sum].wrap_count == 0);
  assert(median(metrics[iv_roundtrip_sum].cyc).lo == 490);
  assert(metrics[iv_roundtrip_sum].cpi.sum == 16LL * capacity);
  assert(metrics[iv_roundtrip_sum].exc.sum == 22LL * capacity);
  assert(metrics[iv_roundtrip_sum].lsu.sum == 27LL * capacity);
  assert(metrics[iv_roundtrip_sum].fold.sum == 6LL * capacity);
  assert(metrics[iv_roundtrip_sum].inst.sum == 431LL * capacity);
  assert(median(metrics[iv_call_mpu_total].cyc).lo == 55);
  assert(median(metrics[iv_ret_mpu_total].cyc).lo == 45);

  int64_t sum_15_medians = 0;
  for (uint32_t i = 0; i < 15; ++i) sum_15_medians += median(metrics[i].cyc).lo;
  assert(sum_15_medians == 490);

  // 4. Reject missing slot or foreign context
  state bad{};
  bad.metrics = metrics;
  bad.parent = 10;
  bad.child = 11;
  bad.api = 4;
  bad.armed = true;
  record_entry_stamp(bad, make_sample(10, 0, 0, 0, 0, 0));
  assert(begin_body(bad, 4, 100, 10, 2, make_sample(12, 0, 0, 0, 0, 0)));
  // Foreign context on return rejects cleanly
  record_entry_stamp(bad, make_sample(20, 0, 0, 0, 0, 0));
  mark_resumed(bad, make_sample(18, 0, 0, 0, 0, 0));
  assert(bad.phase == 2);
  assert(!begin_body(bad, 2, 999, 11, 3, make_sample(22, 0, 0, 0, 0, 0)));
  assert(bad.rejected == 1 && bad.phase == 0);

  // Missing slot in phase 4 triggers rejection instead of corrupting metrics
  assert(begin_body(bad, 4, 100, 10, 2, make_sample(30, 0, 0, 0, 0, 0)));
  mark_resumed(bad, make_sample(40, 0, 0, 0, 0, 0));
  assert(begin_body(bad, 2, 100, 11, 3, make_sample(50, 0, 0, 0, 0, 0)));
  mark_resumed(bad, make_sample(60, 0, 0, 0, 0, 0));
  assert(bad.phase == 4);
  const uint32_t prev_count = metrics[iv_roundtrip_sum].cyc.count;
  record_entry_stamp(bad, make_sample(70, 0, 0, 0, 0, 0));
  assert(begin_body(bad, 4, 100, 10, 2, make_sample(72, 0, 0, 0, 0, 0)));
  assert(bad.rejected == 2 && metrics[iv_roundtrip_sum].cyc.count == prev_count);

  // 5. Report formatting check
  interval_metrics empty_read{};
  for (uint32_t i = 0; i < capacity; ++i)
    record_interval(empty_read, diff_dwt(make_sample(0, 0, 0, 0, 0, 0),
                                         make_sample(10, 0, 0, 0, 2, 0)));
  fake_board::output.clear();
  report_all<fake_board>("U-U_d33_fp0", s, metrics, empty_read,
                         0x40000000u, 0x403E0001u, true, true,
                         dwt_delta{50, 2, 0, 0, 4, 1, false, 45});
  assert(fake_board::output.find("[IPC-DWT] route=U-U_d33_fp0") != std::string::npos);
  assert(fake_board::output.find("[IPC-EMPTY] route=U-U_d33_fp0 n=1024 cyc_min=10 cyc_med=10 cyc_max=10") != std::string::npos);
  assert(fake_board::output.find("[IPC-IV] route=U-U_d33_fp0 id=17 name=roundtrip_sum n=1024 raw=490/490/490 net=340/340/340") != std::string::npos);
  assert(fake_board::output.find("[IPC-BINS] route=U-U_d33_fp0 id=17") != std::string::npos);
}
