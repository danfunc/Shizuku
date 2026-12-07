#ifdef NDEBUG
#error "This test requires assert()"
#endif
#include "object_window_cache.hpp"

#include <cassert>
#include <cstdint>
#include <initializer_list>

namespace {
using shizuku::archs::armv8m_detail::cached_object_window;
using shizuku::archs::armv8m_detail::ensure_object_window;
using shizuku::archs::armv8m_detail::ensure_object_window_path;

struct Entry {
  uint32_t rbar = 0;
  uint32_t rlar = 0;
  bool operator==(const Entry &other) const { return rbar == other.rbar && rlar == other.rlar; }
};
struct Window {
  uint32_t owner_id = 0;
  Entry data{};
  Entry mmio{};
};
struct Region {
  Entry shadow{0xFFFFFFFFu, 0xFFFFFFFFu};
  Entry hw{0xFFFFFFFFu, 0xFFFFFFFFu};
  bool operator==(const Region &other) const {
    return shadow == other.shadow && hw == other.hw;
  }
};
struct State {
  static constexpr uint32_t kMax = 4;
  Window payload[kMax]{};
  uint32_t seq[kMax]{};
  cached_object_window<Entry> cache[2][2]{};
  uint32_t next[2]{};
  uint32_t programmed[2]{0xFFFFFFFFu, 0xFFFFFFFFu};
  uint32_t programmed_seq[2]{};
  Region regions[2][8]{};
  bool dirty[2]{};
  unsigned payload_reads[2]{};

  void apply(uint32_t core, const Window &window) {
    program(core, 3, window.data);
    program(core, 4, window.mmio);
  }
  void close(uint32_t core) {
    program(core, 3, {});
    program(core, 4, {});
  }
  void program(uint32_t core, unsigned index, Entry want) {
    if (!want.rlar) want.rbar = 0;
    auto &region = regions[core][index];
    if (region.shadow == want) return;
    region.hw = want;
    region.shadow = want;
    dirty[core] = true;
  }
  auto read_version(uint32_t id) { return seq[id]; }
  Window read_payload(uint32_t id) {
    ++payload_reads[current_core];
    if (inject_update) {
      inject_update = false;
      seq[id] += 2;
      payload[id] = replacement;
    }
    return payload[id];
  }
  uint32_t current_core = 0;
  bool inject_update = false;
  Window replacement{};

  void ensure(uint32_t id, uint32_t core) {
    current_core = core;
    ensure_object_window<Window>(
        id, kMax, programmed[core], programmed_seq[core], cache[core], next[core],
        [this](uint32_t object) { return read_version(object); },
        [this](uint32_t object) { return read_version(object); },
        [this](uint32_t object) { return read_payload(object); },
        [](uint32_t object, Entry data, Entry mmio) { return Window{object, data, mmio}; },
        [this, core](const Window &window) { apply(core, window); },
        [this, core] {
          close(core);
          programmed[core] = 0xFFFFFFFFu;
        });
  }
};

void publish(State &s, uint32_t id, Window w) {
  if (s.seq[id] & 1u) ++s.seq[id];
  s.seq[id] += 2;
  s.payload[id] = w;
}

// Independent C0 reference: one programmed-id slot and a direct validated payload snapshot.
void c0_ensure(State &s, uint32_t id, uint32_t core, const Window *midread_update = nullptr) {
  uint32_t version = id < State::kMax ? s.seq[id] : 1u;
  if (s.programmed[core] == id && !(version & 1u) && s.programmed_seq[core] == version) return;
  // Intentionally independent old C0 reference: seq/load-five-words/seq.
  if (id >= State::kMax) {
    s.close(core);
    s.programmed[core] = 0xFFFFFFFFu;
    return;
  }
  const uint32_t before = s.seq[id];
  if (before & 1u) {
    s.close(core);
    s.programmed[core] = 0xFFFFFFFFu;
    return;
  }
  const Window copy = s.payload[id];
  if (midread_update) {
    s.seq[id] += 2;
    s.payload[id] = *midread_update;
  }
  version = s.seq[id];
  if (before != version || (version & 1u)) {
    s.close(core);
    s.programmed[core] = 0xFFFFFFFFu;
    return;
  }
  s.apply(core, copy);
  s.programmed[core] = id;
  s.programmed_seq[core] = version;
}

void assert_all_regions_equal(const State &reference, const State &optimized, uint32_t core) {
  for (unsigned i = 0; i < 8; ++i) {
    assert(reference.regions[core][i] == optimized.regions[core][i]);
  }
  assert(reference.dirty[core] == optimized.dirty[core]);
}

void test_cold_warm_updates_and_equivalence() {
  State optimized, reference;
  // Non-object regions model stack/grant/other fixed regions and must remain identical too.
  for (uint32_t c = 0; c < 2; ++c) {
    for (unsigned r : {0u, 1u, 2u, 5u, 6u, 7u}) {
      const Entry fixed{0x1000u + r * 32u, 0x2000u + r * 32u};
      optimized.regions[c][r] = {fixed, fixed};
      reference.regions[c][r] = {fixed, fixed};
    }
  }
  publish(optimized, 1, {1, {0x20001000u, 0x20001F01u}, {0x40001000u, 0x40001F01u}});
  publish(optimized, 2, {2, {0x20002000u, 0x20002F01u}, {0x40002000u, 0x40002F01u}});
  reference.payload[1] = optimized.payload[1]; reference.seq[1] = optimized.seq[1];
  reference.payload[2] = optimized.payload[2]; reference.seq[2] = optimized.seq[2];

  optimized.ensure(1, 0); c0_ensure(reference, 1, 0); // cold U1
  assert(optimized.payload_reads[0] == 1);
  assert_all_regions_equal(reference, optimized, 0);
  optimized.ensure(2, 0); c0_ensure(reference, 2, 0); // cold U2
  assert(optimized.payload_reads[0] == 2);
  assert_all_regions_equal(reference, optimized, 0);
  optimized.ensure(1, 0); c0_ensure(reference, 1, 0); // warm alternating hit
  optimized.ensure(2, 0); c0_ensure(reference, 2, 0);
  assert(optimized.payload_reads[0] == 2); // both cache hits avoid payload reads
  assert_all_regions_equal(reference, optimized, 0);
  optimized.ensure(1, 1); c0_ensure(reference, 1, 1); // second core has its own old snapshot
  assert(optimized.payload_reads[1] == 1);
  assert_all_regions_equal(reference, optimized, 1);

  publish(optimized, 1, {1, {0x20003000u, 0x20003F01u}, {0x40003000u, 0x40003F01u}});
  reference.payload[1] = optimized.payload[1]; reference.seq[1] = optimized.seq[1];
  optimized.ensure(1, 0); c0_ensure(reference, 1, 0); // core 0 rejects the cached old version
  assert(optimized.payload_reads[0] == 3);
  assert(optimized.regions[0][3].hw == optimized.payload[1].data);
  assert_all_regions_equal(reference, optimized, 0);
  optimized.ensure(1, 1); c0_ensure(reference, 1, 1); // core 1 independently rejects it too
  assert(optimized.payload_reads[1] == 2);
  assert(optimized.regions[1][3].hw == optimized.payload[1].data);
  assert_all_regions_equal(reference, optimized, 1);
}

void test_odd_and_mid_read_change_fail_closed() {
  State s, reference;
  publish(s, 1, {1, {0x20001000u, 0x20001F01u}, {0x40001000u, 0x40001F01u}});
  reference.seq[1] = s.seq[1];
  reference.payload[1] = s.payload[1];
  s.ensure(1, 0); // warm the positive cache
  c0_ensure(reference, 1, 0);
  assert_all_regions_equal(reference, s, 0);
  const unsigned reads = s.payload_reads[0];
  s.seq[1] |= 1u;
  reference.seq[1] |= 1u;
  s.ensure(1, 0);
  c0_ensure(reference, 1, 0);
  assert(s.payload_reads[0] == reads); // odd version does not read payload or apply old cache
  assert(s.regions[0][3].hw == Entry{} && s.regions[0][4].hw == Entry{});
  assert_all_regions_equal(reference, s, 0);

  publish(s, 1, {1, {0x20002000u, 0x20002F01u}, {0x40002000u, 0x40002F01u}});
  publish(reference, 1, s.payload[1]);
  s.ensure(1, 0); // make a fresh cache entry
  c0_ensure(reference, 1, 0);
  assert_all_regions_equal(reference, s, 0);
  const unsigned before = s.payload_reads[0];
  s.replacement = {1, {0x20003000u, 0x20003F01u}, {0x40003000u, 0x40003F01u}};
  s.inject_update = true;
  // Model ordinary two-way eviction so this request must take the shared snapshot path.
  s.cache[0][0].id = s.cache[0][1].id = 0xFFFFFFFFu;
  // The shared production snapshot helper reads an even seq, loads payload, then
  // observes the injected newer seq; it must close rather than apply either payload.
  s.programmed[0] = 0xFFFFFFFFu;
  reference.programmed[0] = 0xFFFFFFFFu;
  c0_ensure(reference, 1, 0, &s.replacement);
  s.ensure(1, 0);
  assert(s.payload_reads[0] == before + 1);
  assert(s.regions[0][3].hw == Entry{} && s.regions[0][4].hw == Entry{});
  assert(s.programmed[0] == 0xFFFFFFFFu);
  assert_all_regions_equal(reference, s, 0);
}

void test_core_independence() {
  State s;
  publish(s, 1, {1, {0x20001000u, 0x20001F01u}, {0, 0}});
  publish(s, 2, {2, {0x20002000u, 0x20002F01u}, {0, 0}});
  s.ensure(1, 0);
  s.ensure(2, 1);
  const unsigned core1_reads = s.payload_reads[1];
  s.ensure(1, 0); // core 0 hit cannot consume or mutate core 1 cache
  assert(s.payload_reads[1] == core1_reads);
  assert(s.programmed[0] == 1 && s.programmed[1] == 2);
  assert(s.cache[0][0].id == 1 && s.cache[1][0].id == 2);
  publish(s, 1, {1, {0x20003000u, 0x20003F01u}, {0, 0}});
  s.ensure(1, 0); // updating core 0's active object does not touch core 1's state
  const Entry core1_window{0x20002000u, 0x20002F01u};
  assert(s.regions[1][3].hw == core1_window);
  assert(s.cache[1][0].id == 2 && s.programmed[1] == 2);
  const unsigned after_core0_update = s.payload_reads[1];
  s.ensure(2, 1);
  assert(s.payload_reads[1] == after_core0_update); // core 1 still hits its own snapshot
}

void test_default_false_selector_does_not_touch_cache() {
  State optimized, reference;
  publish(optimized, 1, {1, {0x20001000u, 0x20001F01u}, {0x40001000u, 0x40001F01u}});
  reference.seq[1] = optimized.seq[1];
  reference.payload[1] = optimized.payload[1];
  const cached_object_window<Entry> before[] = {optimized.cache[0][0], optimized.cache[0][1]};
  const uint32_t next_before = optimized.next[0];
  unsigned cache_tag_reads = 0;
  ensure_object_window_path<false>(
      [&] { c0_ensure(optimized, 1, 0); },
      [&] {
        ++cache_tag_reads;
        for (const auto &slot : optimized.cache[0]) (void)slot.id;
      });
  c0_ensure(reference, 1, 0);
  assert(cache_tag_reads == 0); // compile-time false chooses the C0 path
  assert(optimized.next[0] == next_before);
  for (unsigned i = 0; i < 2; ++i) {
    assert(optimized.cache[0][i].id == before[i].id);
    assert(optimized.cache[0][i].seq == before[i].seq);
    assert(optimized.cache[0][i].data == before[i].data);
    assert(optimized.cache[0][i].mmio == before[i].mmio);
  }
  assert_all_regions_equal(reference, optimized, 0);
}
} // namespace

int main() {
  test_cold_warm_updates_and_equivalence();
  test_odd_and_mid_read_change_fail_closed();
  test_core_independence();
  test_default_false_selector_does_not_touch_cache();
}
