#include <cassert>
#include "shizuku/ipc_breakdown_probe.hpp"

using namespace shizuku::ipc_breakdown;

int main() {
  sample rows[capacity]{};
  state s{};
  s.samples = rows; s.parent = 10; s.child = 11; s.api = 33; s.armed = true;
  observe(s, 0, 4, 100, 10, 2, 1); // different API is ignored
  assert(s.phase == 0 && s.count == 0);
  observe(s, 0, 33, 100, 10, 2, 10);
  descriptor(s, false, 11); descriptor(s, true, 17);
  mpu(s, 3, 0, false); mpu(s, 5, 3, false); mpu(s, 7, 0, true);
  observe(s, 6, 33, 100, 11, 3, 20);
  observe(s, 0, 2, 100, 11, 3, 30);
  mpu(s, 4, 2, false);
  observe(s, 6, 2, 100, 10, 2, 40);
  assert(s.count == 1 && s.phase == 0 && s.rejected == 0);
  assert(rows[0].call_begin == 10 && rows[0].call_end == 20);
  assert(rows[0].exit_begin == 30 && rows[0].exit_end == 40);
  assert(rows[0].descriptor_begin == 11 && rows[0].descriptor_end == 17);
  assert(rows[0].mpu_cycles[0] == 15 && rows[0].mpu_writes[0] == 3);
  assert(rows[0].mpu_skips[0] == 1 && rows[0].dsb_count[0] == 1);
  assert(rows[0].mpu_cycles[1] == 4 && rows[0].mpu_writes[1] == 2);
  observe(s, 0, 33, 100, 10, 2, 50);
  observe(s, 6, 33, 101, 11, 3, 60); // foreign context must not pair
  assert(s.rejected == 1 && s.count == 1 && s.phase == 0);
  s.armed = false;
  observe(s, 0, 33, 100, 10, 2, 70);
  assert(s.phase == 0 && s.count == 1);
  s.armed = true; s.count = capacity;
  observe(s, 0, 33, 100, 10, 2, 80);
  assert(s.phase == 0 && s.count == capacity);
  uint32_t values[] = {12, 2, 8, 4};
  const auto stats = summarize(values, 4, 3);
  assert(stats.min == 2 && stats.median == 4 && stats.max == 12);
  assert(stats.corrected_min == -1 && stats.corrected_median == 1 && stats.corrected_max == 9);
  uint32_t large[] = {0u, UINT32_MAX};
  const auto wide = summarize(large, 2, UINT32_MAX);
  assert(wide.corrected_min == -int64_t(UINT32_MAX) && wide.corrected_max == 0);
  assert(summarize(values, 0, 0).median == 0);
}
