#pragma once
#include <cstdint>

namespace shizuku::ipc_breakdown {

// Raw privileged timestamps; no claim that the probe's own overhead is removed.
inline constexpr uint32_t capacity = 1024;
struct sample {
  uint32_t call_begin, call_end, exit_begin, exit_end;
  uint32_t descriptor_begin, descriptor_end;
  uint32_t mpu_cycles[2], mpu_writes[2], mpu_skips[2], dsb_count[2];
};

struct state {
  sample *samples = nullptr;
  uintptr_t context = 0;
  uint32_t parent = 0, child = 0, api = 0, depth = 0;
  uint32_t count = 0, rejected = 0, phase = 0;
  bool armed = false;
};

struct statistics {
  uint32_t min = 0, median = 0, max = 0;
  uint32_t corrected_min = 0, corrected_median = 0, corrected_max = 0;
};

// Sort a scratch copy; timestamps are unsigned so wraparound subtraction works.
inline statistics summarize(uint32_t *values, uint32_t count, uint32_t overhead) {
  if (!count) return {};
  for (uint32_t i = 1; i < count; ++i) {
    const uint32_t value = values[i];
    uint32_t j = i;
    while (j && values[j - 1] > value) { values[j] = values[j - 1]; --j; }
    values[j] = value;
  }
  const uint32_t min = values[0], median = values[(count - 1) / 2], max = values[count - 1];
  const auto correct = [overhead](uint32_t v) { return v > overhead ? v - overhead : 0; };
  return {min, median, max, correct(min), correct(median), correct(max)};
}

// Match both ends of both traps and the same thread/depth. Ignore unrelated
// calls before a pair starts; reject any mismatch after a pair starts.
inline void observe(state &s, uint32_t point, uint32_t api, uintptr_t context,
                    uint32_t owner, uint32_t depth, uint32_t now) {
  if (!s.armed || s.count == capacity || (point != 0 && point != 6)) return;
  if (s.phase == 0) {
    if (point != 0 || api != s.api || owner != s.parent) return;
    s.context = context; s.depth = depth;
    s.samples[s.count] = {};
    s.samples[s.count].call_begin = now;
    s.phase = 1;
    return;
  }
  const bool matched = context == s.context &&
      ((s.phase == 1 && point == 6 && api == s.api && owner == s.child && depth == s.depth + 1) ||
       (s.phase == 2 && point == 0 && api == 2 && owner == s.child && depth == s.depth + 1) ||
       (s.phase == 3 && point == 6 && api == 2 && owner == s.parent && depth == s.depth));
  if (!matched) { ++s.rejected; s.phase = 0; return; }
  auto &row = s.samples[s.count];
  if (s.phase == 1) row.call_end = now;
  else if (s.phase == 2) row.exit_begin = now;
  else { row.exit_end = now; ++s.count; }
  s.phase = s.phase == 3 ? 0 : s.phase + 1;
}

inline void descriptor(state &s, bool end, uint32_t now) {
  if (!s.armed || s.phase != 1 || s.count == capacity) return;
  if (end) s.samples[s.count].descriptor_end = now;
  else s.samples[s.count].descriptor_begin = now;
}

inline void mpu(state &s, uint32_t cycles, uint32_t writes, bool dsb) {
  if (!s.armed || (s.phase != 1 && s.phase != 3) || s.count == capacity) return;
  const uint32_t side = s.phase == 1 ? 0 : 1;
  auto &row = s.samples[s.count];
  row.mpu_cycles[side] += cycles;
  row.mpu_writes[side] += writes;
  if (dsb) ++row.dsb_count[side];
  else if (writes == 0) ++row.mpu_skips[side];
}
} // namespace shizuku::ipc_breakdown
