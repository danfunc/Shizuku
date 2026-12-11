#include <atomic>
#include <cassert>
#include <cstdint>
#include <thread>

#include "shizuku/templates/kernel_object.hpp"

#ifdef NDEBUG
#error "descriptor_snapshot_test requires assertions"
#endif

// 方法記述子の状態 (FREE / VALID / REVOKED) と呼び先ごとの逆リンク、従来経路の読み直し照合を縛る。
namespace {
struct test_kernel {
  struct ARCH {};
  struct call_ledger_entry {};
  static constexpr unsigned CORE_COUNT = 2;
};
using objects = shizuku::templates::kernel_object<test_kernel, 4, 2, 2, 1>;
using shizuku::object_error;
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

  static auto &slot(objects &table, uint32_t owner = 1, uint32_t index = 0) {
    return table.m_descriptors[owner][index];
  }

  static bool publish(objects &table, uint32_t publication, uint32_t owner = 1,
                      uint32_t index = 0) {
    return table.publish_descriptor(slot(table, owner, index), target_for(publication),
                                    entry_for(publication), publication);
  }
  static bool release(objects &table, uint32_t owner = 1, uint32_t index = 0) {
    return table.free_descriptor(slot(table, owner, index));
  }
  static void revoke(objects &table, uint32_t target) { table.revoke_descriptors_of(target); }
  static uint16_t head(objects &table, uint32_t target) { return table.m_descriptor_head[target]; }
  static uint16_t link_of(objects &table, uint32_t owner, uint32_t index) {
    return (uint16_t)(table.descriptor_slot(slot(table, owner, index)) + 1u);
  }
  static uint8_t kind(objects &table, uint32_t owner = 1, uint32_t index = 0) {
    return slot(table, owner, index).state & objects::DESCRIPTOR_STATE_MASK;
  }
};
}

static void check(const objects::descriptor_snapshot &desc) {
  const uint32_t publication = desc.owner_generation;
  assert(publication >= 1 && publication <= publications);
  const uint32_t id = target_for(publication);
  assert(desc.view.id == id);
  assert(desc.target_entry == entry_for(publication));
  assert(desc.view.instance_generation == 30 + id);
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
  objects::descriptor_snapshot desc;

  // 状態ごとの応答 (in-place 経路の引き)。
  assert(table.snapshot_descriptor(1, 0, desc) == object_error::BAD_DESCRIPTOR); // FREE
  assert(access::publish(table, 1));
  assert(!access::publish(table, 3)); // VALID の項目には書けない (写しを書き換えない)
  assert(table.snapshot_descriptor(1, 0, desc) == object_error::OK);
  check(desc);
  assert(table.resolve_method_descriptor(1, 0, 1, desc) == object_error::OK);
  assert(table.resolve_method_descriptor(1, 0, 2, desc) == object_error::STALE_DESCRIPTOR);
  assert(table.resolve_method_descriptor(1, objects::METHOD_DESCRIPTOR_CAPACITY, 1, desc) ==
         object_error::BAD_DESCRIPTOR);

  // 逆リンク: 呼び先 3 を指す項目を 3 つ (持ち主 1 の 0・1、持ち主 2 の 0) と、呼び先 2 を 1 つ。
  assert(access::publish(table, 3, 1, 1));
  assert(access::publish(table, 5, 2, 0));
  assert(access::publish(table, 2, 2, 1));
  assert(access::head(table, 3) == access::link_of(table, 2, 0));
  // 真ん中 (持ち主 1 の 1) を空きに戻すとリストから外れる。
  assert(access::release(table, 1, 1));
  assert(!access::release(table, 1, 1)); // 既に空き
  assert(access::slot(table, 2, 0).target_next == access::link_of(table, 1, 0));
  assert(access::slot(table, 1, 0).target_prev == access::link_of(table, 2, 0));
  // 呼び先 3 を取り消すと、残りの 2 つが REVOKED になり、呼び先 2 の項目は残る。
  access::revoke(table, 3);
  assert(access::head(table, 3) == 0);
  assert(access::kind(table, 1, 0) == objects::DESCRIPTOR_REVOKED);
  assert(access::kind(table, 2, 0) == objects::DESCRIPTOR_REVOKED);
  assert(access::kind(table, 1, 1) == objects::DESCRIPTOR_FREE);
  assert(access::kind(table, 2, 1) == objects::DESCRIPTOR_VALID);
  assert(table.snapshot_descriptor(1, 0, desc) == object_error::STALE_DESCRIPTOR);
  assert(table.resolve_method_descriptor(1, 0, 1, desc) == object_error::STALE_DESCRIPTOR);
  assert(!access::publish(table, 1)); // 取り消した index は空きに戻るまで使い回さない
  assert(access::head(table, 2) == access::link_of(table, 2, 1));
  // 取り消しは欄を書かない (他コアの trap が読んでいる途中かもしれない)。
  assert(access::slot(table, 1, 0).target_entry == entry_for(1));
  // 持ち主の差し替え相当: REVOKED も VALID も空きに戻る。VALID だったものはリストから外れる。
  assert(access::release(table, 1, 0));
  assert(access::release(table, 2, 1));
  assert(access::head(table, 2) == 0);
  assert(access::release(table, 2, 0));
  assert(table.snapshot_descriptor(1, 0, desc) == object_error::BAD_DESCRIPTOR);

  // 変更回数は 6 bit で回り、状態の 2 bit を壊さない。
  for (uint32_t round = 0; round < 70; ++round) {
    assert(access::publish(table, 1));
    assert(access::kind(table) == objects::DESCRIPTOR_VALID);
    assert(access::release(table));
    assert(access::kind(table) == objects::DESCRIPTOR_FREE);
  }

  // 従来経路 (RP2040) の読み直し照合: 書き手が空きに戻して据え直す最中に読んでも、OK を返すのは
  // 1 回の公開の写しが揃っているときだけ。
  assert(access::publish(table, 1));
  std::atomic<bool> reader_ready{false};
  std::atomic<bool> reader_observed_writer{false};
  std::atomic<bool> writer_done{false};
  std::atomic<uint32_t> observed_ok{0};
  std::thread writer([&] {
    while (!reader_ready.load(std::memory_order_acquire)) std::this_thread::yield();
    assert(access::release(table) && access::publish(table, 2));
    while (!reader_observed_writer.load(std::memory_order_acquire)) std::this_thread::yield();
    for (uint32_t publication = 3; publication <= publications; ++publication) {
      assert(access::release(table));
      if (publication % 8 == 0) access::revoke(table, target_for(publication - 1));
      assert(access::publish(table, publication));
    }
    writer_done.store(true, std::memory_order_release);
  });
  std::thread reader([&] {
    reader_ready.store(true, std::memory_order_release);
    do {
      objects::descriptor_snapshot seen;
      const auto &entry = access::slot(table);
      const uint32_t owner_generation = shizuku::sequence_snapshot::load(entry.owner_generation);
      if (table.resolve_method_descriptor(1, 0, owner_generation, seen) == object_error::OK) {
        check(seen);
        observed_ok.fetch_add(1, std::memory_order_relaxed);
        if (seen.owner_generation == 2) reader_observed_writer.store(true, std::memory_order_release);
      }
    } while (!writer_done.load(std::memory_order_acquire));
  });
  reader.join();
  writer.join();
  assert(observed_ok.load(std::memory_order_relaxed) >= 1u);
  assert(table.snapshot_descriptor(1, 0, desc) == object_error::OK);
  check(desc);
  assert(desc.owner_generation == publications);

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
