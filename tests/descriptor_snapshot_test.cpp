#include <atomic>
#include <cassert>
#include <cstdint>
#include <thread>

#include "shizuku/templates/kernel_object.hpp"

#ifdef NDEBUG
#error "descriptor_snapshot_test requires assertions"
#endif

namespace {
struct test_kernel {
  struct ARCH {};
  // この試験は seqlock の経路 (猶予期間の無い構成) を対象にする。
  struct BOARD {
    static constexpr auto QUIESCE_MODE = shizuku::quiescence::mode::NONE;
  };
  struct call_ledger_entry {};
  static constexpr unsigned CORE_COUNT = 2;
};
using objects = shizuku::templates::kernel_object<test_kernel, 4, 2, 2, 1>;
constexpr uint32_t publications = 200'000;

uint32_t target_for(uint32_t publication) { return 2 + (publication & 1u); }
uintptr_t entry_for(uint32_t publication) { return 0x1000 + publication * 4; }
}

namespace shizuku::selftest {
struct dispatcher_test_access {
  static void initialize(objects &table) {
    for (uint32_t id : {2u, 3u}) {
      auto &row = table.m_objects[id];
      row.kind = id == 2 ? object_kind::PLAIN : object_kind::HANDLER;
      row.parent_handler_object = id + 1;
      row.parent_handler_entry = 0x100 + id * 4;
      row.generation = 20 + id;
      row.instance_generation = 30 + id;
      row.region_base = 0x2000 * id;
      row.region_limit = row.region_base + 0x1000;
      row.flags = id == 2 ? 0u : static_cast<uint32_t>(OBJECT_UNPRIVILEGED);
      row.native_route = id == 3;
    }
  }

  static auto &slot(objects &table) { return table.m_descriptors[1][0]; }

  static bool publish(objects &table, uint32_t publication) {
    return table.publish_descriptor(slot(table), target_for(publication),
                                    entry_for(publication), publication);
  }
};
}

static void check(const objects::descriptor_snapshot &desc) {
  const uint32_t publication = desc.owner_generation;
  assert(publication >= 1 && publication <= publications);
  const uint32_t id = target_for(publication);
  const bool invalidated = desc.view.id == objects::DESCRIPTOR_NONE;
  assert(invalidated ? (publication % 8 == 7 || publication == publications)
                     : desc.view.id == id);
  assert(desc.target_entry == entry_for(publication));
  assert(desc.target_generation == 20 + id && desc.view.instance_generation == 30 + id);
  assert(desc.view.kind == (id == 2 ? shizuku::object_kind::PLAIN : shizuku::object_kind::HANDLER));
  assert(desc.view.parent_handler_object == id + 1 &&
         desc.view.parent_handler_entry == 0x100 + id * 4);
  assert(desc.view.region_base == 0x2000 * id && desc.view.region_limit == 0x2000 * id + 0x1000);
  assert(desc.view.privileged == (id == 2) && desc.view.native_route == (id == 3));
}

int main() {
  using access = shizuku::selftest::dispatcher_test_access;
  objects table{};
  access::initialize(table);
  assert(access::publish(table, 1));
  std::atomic<bool> reader_ready{false};
  std::atomic<bool> reader_observed_writer{false};
  std::atomic<bool> writer_done{false};

  std::thread writer([&] {
    while (!reader_ready.load(std::memory_order_acquire)) std::this_thread::yield();
    assert(access::publish(table, 2));
    while (!reader_observed_writer.load(std::memory_order_acquire)) std::this_thread::yield();
    for (uint32_t publication = 3; publication <= publications; ++publication) {
      if (publication % 8 == 0) table.invalidate_descriptor(access::slot(table));
      assert(access::publish(table, publication));
    }
    writer_done.store(true, std::memory_order_release);
  });
  std::thread reader([&] {
    reader_ready.store(true, std::memory_order_release);
    do {
      objects::descriptor_snapshot desc;
      if (table.snapshot_descriptor(1, 0, desc)) {
        check(desc);
        if (desc.owner_generation == 2) {
          assert(desc.view.id == target_for(2));
          reader_observed_writer.store(true, std::memory_order_release);
        }
      }
    } while (!writer_done.load(std::memory_order_acquire));
  });
  reader.join();
  writer.join();

  objects::descriptor_snapshot desc;
  assert(table.snapshot_descriptor(1, 0, desc));
  check(desc);
  assert(desc.owner_generation == publications && desc.view.id == target_for(publications));
  table.invalidate_descriptor(access::slot(table));
  assert(table.snapshot_descriptor(1, 0, desc) && desc.view.id == objects::DESCRIPTOR_NONE);
  check(desc);

  auto &slot = access::slot(table);
  slot.seq = UINT32_MAX - 3u;
  assert(access::publish(table, 1) && slot.seq == UINT32_MAX - 1u);
  assert(table.snapshot_descriptor(1, 0, desc) && desc.owner_generation == 1);
  table.invalidate_descriptor(slot);
  assert(slot.seq == UINT32_MAX && !table.snapshot_descriptor(1, 0, desc));
  assert(!access::publish(table, 2) && slot.seq == UINT32_MAX);

  // Dual-sequence validation (read_end_pair): unchanged pair passes; mutating either sequence fails.
  {
    uint32_t seq_a = 4;
    uint32_t seq_b = 8;
    const uint32_t before_a = shizuku::sequence_snapshot::read_begin(seq_a);
    const uint32_t before_b = shizuku::sequence_snapshot::read_begin(seq_b);
    assert(shizuku::sequence_snapshot::read_end_pair(seq_a, before_a, seq_b, before_b));
    assert(!shizuku::sequence_snapshot::read_end_pair(seq_a, before_a + 1u, seq_b, before_b));
    assert(!shizuku::sequence_snapshot::read_end_pair(seq_a, before_a, seq_b, before_b + 1u));

    uint32_t mt_seq_a = 0, mt_seq_b = 0;
    std::atomic<bool> ready{false};
    std::atomic<bool> done{false};
    uint32_t val_a = 10, val_b = 20;
    std::atomic<uint32_t> observed_match{0};
    std::atomic<uint32_t> observed_mismatch{0};
    std::thread dual_writer([&] {
      while (!ready.load(std::memory_order_acquire)) std::this_thread::yield();
      for (uint32_t i = 1;
           i <= 50'000 || (observed_mismatch.load(std::memory_order_relaxed) == 0 && i <= 5'000'000);
           ++i) {
        if (i & 1u) {
          assert(shizuku::sequence_snapshot::write_begin(mt_seq_a));
          shizuku::sequence_snapshot::store(val_a, 10u + i);
          shizuku::sequence_snapshot::write_end(mt_seq_a);
        } else {
          assert(shizuku::sequence_snapshot::write_begin(mt_seq_b));
          shizuku::sequence_snapshot::store(val_b, 20u + i);
          shizuku::sequence_snapshot::write_end(mt_seq_b);
        }
        if (i > 50'000 && (i & 1023u) == 0u) std::this_thread::yield();
      }
      done.store(true, std::memory_order_release);
    });
    ready.store(true, std::memory_order_release);
    while (!done.load(std::memory_order_acquire)) {
      const uint32_t sa = shizuku::sequence_snapshot::read_begin(mt_seq_a);
      const uint32_t sb = shizuku::sequence_snapshot::read_begin(mt_seq_b);
      if ((sa & 1u) || (sb & 1u)) continue;
      const uint32_t va = shizuku::sequence_snapshot::load(val_a);
      const uint32_t vb = shizuku::sequence_snapshot::load(val_b);
      if (shizuku::sequence_snapshot::read_end_pair(mt_seq_a, sa, mt_seq_b, sb)) {
        const uint32_t expected_a = sa == 0u ? 10u : 10u + (sa - 1u);
        const uint32_t expected_b = sb == 0u ? 20u : 20u + sb;
        assert(va == expected_a);
        assert(vb == expected_b);
        observed_match.fetch_add(1, std::memory_order_relaxed);
      } else {
        observed_mismatch.fetch_add(1, std::memory_order_relaxed);
      }
    }
    dual_writer.join();
    assert(observed_match.load(std::memory_order_relaxed) >= 1u);
    assert(observed_mismatch.load(std::memory_order_relaxed) >= 1u);
  }
}
