#ifdef NDEBUG
#error "This test requires assert()"
#endif

#include <array>
#include <cassert>
#include "shizuku/object_bounds.hpp"

namespace {

struct Region {
  uint32_t rbar = 0;
  uint32_t rlar = 0;
  bool operator==(const Region &) const = default;
};

struct Window {
  uint32_t owner_id = 0;
  Region data{};
  Region mmio{};
};

struct Mpu {
  std::array<Region, 8> hw{};
  std::array<Region, 8> shadow{};
  uint32_t programmed = UINT32_MAX;
  uint32_t programmed_seq = 0;
  unsigned writes = 0;
  bool operator==(const Mpu &) const = default;

  void program(unsigned index, Region value) {
    const Region canonical = value.rlar ? value : Region{};
    if (shadow[index] == canonical) return;
    if (value.rlar) hw[index].rbar = value.rbar;
    hw[index].rlar = value.rlar;
    shadow[index] = canonical;
    ++writes;
  }

  void apply(Window window) {
    program(3, window.data);
    program(4, window.mmio);
  }
};

struct Fixture {
  static constexpr Window initial{1, {0x20020006u, 0x200207e1u}, {0x40080007u, 0x40081fe1u}};
  static constexpr Window updated{1, {0x20030006u, 0x200303e1u}, {0x40090007u, 0x40091fe1u}};
  Window windows[2]{{}, initial};
  uint32_t seq[2]{0, 2};
  std::array<Mpu, 2> mpu{};
  bool publish_during_payload = false;
  unsigned acquires = 0;
  unsigned owner_reads = 0;
  unsigned payload_reads = 0;
  unsigned publications = 0;

  Fixture() {
    for (auto &core : mpu) {
      core.hw[1] = {0x20010006u, 0x20010fe0u}; // disabled, with nonzero physical words
      core.hw[3] = {0x20040006u, 0};
      core.hw[4] = {0x400a0007u, 0};
    }
  }

  uint32_t acquire(const uint32_t &word) {
    ++acquires;
    return word;
  }

  uint32_t load(const uint32_t &word) {
    const uint32_t value = word;
    if (&word == &windows[1].owner_id) ++owner_reads;
    if (&word == &windows[1].data.rbar) {
      ++payload_reads;
      if (publish_during_payload) {
        ++seq[1]; // begin publication after observing the first payload word
        windows[1] = updated;
        ++seq[1];
        ++publications;
        publish_during_payload = false;
      }
    }
    return value;
  }

  void c0(unsigned core, uint32_t id) {
    auto &state = mpu[core];
    uint32_t version = id < 2 ? acquire(seq[id]) : 1;
    if (state.programmed == id && !(version & 1u) && state.programmed_seq == version)
      return;
    if (id < 2) {
      const uint32_t before = load(seq[id]);
      if (!(before & 1u)) {
        const auto &window = windows[id];
        const Window copy{
            load(window.owner_id),
            {load(window.data.rbar), load(window.data.rlar)},
            {load(window.mmio.rbar), load(window.mmio.rlar)}};
        version = load(seq[id]);
        if (before == version && !(version & 1u)) {
          state.apply(copy);
          state.programmed = id;
          state.programmed_seq = version;
          return;
        }
      }
    }
    state.apply({});
    state.programmed = UINT32_MAX;
  }

  void trimmed(unsigned core, uint32_t id) {
    auto &state = mpu[core];
    shizuku::object_bounds_detail::ensure_window(
        id, state.programmed, state.programmed_seq, windows, seq,
        [this](const uint32_t &word) { return acquire(word); },
        [this](const uint32_t &word) { return load(word); },
        [&state](const Window &window) { state.apply(window); });
  }
};

} // namespace

int main() {
  Fixture c0, trimmed;
  const auto disabled = c0.mpu[0].hw[1];
  auto compare = [&](unsigned core, unsigned id) {
    c0.c0(core, id);
    trimmed.trimmed(core, id);
    assert(c0.mpu == trimmed.mpu); // both cores, all 8 hardware regions and shadow entries
    assert(trimmed.mpu[core].hw[1] == disabled);
  };

  c0.seq[1] = trimmed.seq[1] = 3;
  compare(0, 1); // writer is active before snapshot
  assert(trimmed.mpu[0].programmed == UINT32_MAX);
  assert((trimmed.mpu[0].hw[3] == Region{0x20040006u, 0}));

  c0.seq[1] = trimmed.seq[1] = 4;
  compare(0, 1);
  compare(1, 1);
  assert(trimmed.mpu[0].hw[3] == Fixture::initial.data);
  assert(trimmed.acquires == 0 && trimmed.owner_reads == 0);
  assert(c0.acquires == 3 && c0.owner_reads == 2);
  const auto old_core_1 = trimmed.mpu[1];
  const auto prior_reads = trimmed.payload_reads;
  compare(0, 1); // same ID and seq
  assert(trimmed.payload_reads == prior_reads && trimmed.acquires == 1);

  c0.seq[1] = trimmed.seq[1] = 6;
  c0.publish_during_payload = trimmed.publish_during_payload = true;
  compare(0, 1); // mixed payload must close, even though the final seq is even
  assert(c0.publications == 1 && trimmed.publications == 1);
  assert(trimmed.mpu[0].programmed == UINT32_MAX);
  assert((trimmed.mpu[0].hw[3] == Region{Fixture::initial.data.rbar, 0}));
  assert((trimmed.mpu[0].hw[4] == Region{Fixture::initial.mmio.rbar, 0}));
  assert(trimmed.mpu[1] == old_core_1);
  compare(1, 1); // same ID but a new publication
  assert(trimmed.mpu[1].hw[3] == Fixture::updated.data);
  compare(0, 1);
  assert(trimmed.mpu[0].hw[4] == Fixture::updated.mmio);

  compare(0, UINT32_MAX);
  assert(trimmed.mpu[0].hw[3].rlar == 0);
  Window copy{};
  uint32_t version = 0;
  assert(shizuku::object_bounds_detail::snapshot_window<true>(
      trimmed.windows[1], trimmed.seq[1], copy, version,
      [&trimmed](const uint32_t &word) { return trimmed.load(word); }));
  assert(copy.owner_id == 1 && version == 8 && trimmed.owner_reads == 1);

  c0.seq[1] = trimmed.seq[1] = 9;
  compare(1, 1); // an odd publication invalidates an otherwise matching programmed ID
  assert(trimmed.mpu[1].programmed == UINT32_MAX);
  assert((trimmed.mpu[1].hw[3] == Region{Fixture::updated.data.rbar, 0}));
}
