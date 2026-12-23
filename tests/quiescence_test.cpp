// quiescence.hpp の host 単体試験。
// 実機の doorbell は使わず、FakePort が遠隔コアの応答を script で再現する。
// 乱数・スレッドなし。失敗時は file:line を出して exit 1 (NDEBUG でも効く)。
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <vector>

#include "shizuku/concepts/board.hpp"
#include "shizuku/quiescence.hpp"

#define CHECK(cond)                                                                 \
  do {                                                                              \
    if (!(cond)) {                                                                  \
      std::fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond); \
      std::exit(1);                                                                 \
    }                                                                               \
  } while (0)

namespace q = shizuku::quiescence;

// 2 コアの fake。状態は static。テストごとに reset_all() で戻す。
struct FakePort {
  static inline uint64_t clock_us = 0;
  static inline uint64_t relax_steps = 0;
  static inline bool can_wait_flag = true;
  static inline uint32_t ring_count = 0;
  static inline uint32_t drop_rings = 0; // 次に鳴らす doorbell を捨てる数
  static inline uint32_t pending = 0;    // コアごとの doorbell pending
  static inline uint32_t enabled = 0;    // enable() されたコアの bit
  static inline uint32_t enable_calls = 0;
  static inline uint32_t current = 0; // 今ハンドラを走らせているコア
  static inline int fail_count = 0;
  static inline const char *last_msg = "";
  static inline std::function<void(uint64_t)> remote; // relax のたびに呼ぶ遠隔コアの script

  static void enable(uint32_t core) {
    enabled |= 1u << core;
    ++enable_calls;
  }
  static void ring() {
    ++ring_count;
    if (drop_rings != 0) {
      --drop_rings;
      return;
    }
    pending |= 3u; // 全コアに pending
  }
  static void clear() { pending &= ~(1u << current); } // 実行中コアの bell だけ消す
  static bool can_wait() { return can_wait_flag; }
  static inline std::function<void()> on_now; // done() を読んだ後に時刻を読む所で割り込む
  static uint64_t now_us() {
    if (on_now)
      on_now();
    return clock_us;
  }
  static void relax() {
    clock_us += 10;
    ++relax_steps;
    if (remote)
      remote(relax_steps);
  }
  static void fail(const char *msg) {
    ++fail_count;
    last_msg = msg;
  }
};

// invalidate の呼ばれた順と、呼ばれた時点の状態を観察する。
struct FakeShadow {
  static inline std::vector<uint32_t> calls;
  static inline std::function<void(uint32_t)> probe;
  static void invalidate(uint32_t core) {
    calls.push_back(core);
    if (probe)
      probe(core);
  }
};

using Dom = q::domain<q::mode::DOORBELL, 2, FakePort, FakeShadow>;

static void reset_all() {
  FakePort::clock_us = 0;
  FakePort::relax_steps = 0;
  FakePort::can_wait_flag = true;
  FakePort::ring_count = 0;
  FakePort::drop_rings = 0;
  FakePort::pending = 0;
  FakePort::enabled = 0;
  FakePort::enable_calls = 0;
  FakePort::current = 0;
  FakePort::fail_count = 0;
  FakePort::last_msg = "";
  FakePort::on_now = nullptr;
  FakePort::remote = nullptr;
  FakeShadow::calls.clear();
  FakeShadow::probe = nullptr;
}

// コア core の割込みハンドラを 1 回走らせる (IRQ が立って走る相当)。
template <class D>
static void run_handler(D &d, uint32_t core) {
  FakePort::current = core;
  d.on_doorbell(core);
}

// doorbell が立っていて IRQ 有効なときだけ走らせる。
template <class D>
static void service(D &d, uint32_t core) {
  if ((FakePort::pending & (1u << core)) && (FakePort::enabled & (1u << core)))
    run_handler(d, core);
}

// 1. ack の遅れ: core1 は 5 step 後に応答。wait はそれまで待つ。
static void t01_ack_delay() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  FakePort::remote = [&](uint64_t step) {
    service(d, 0); // core0 は即座に処理
    if (step < 5)
      CHECK(!d.done(t)); // core1 が応答するまで done にならない
    else
      service(d, 1);
  };
  CHECK(d.wait(t));
  CHECK(FakePort::relax_steps >= 5);
  CHECK(d.done(t));
  CHECK(FakePort::fail_count == 0);
}

// 1b. 「まだ」と読んだ直後に長く横取りされ、その間に応答が済んでいたら時間切れにしない。
static void t01b_preempted_after_done_check() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  int calls = 0;
  FakePort::on_now = [&] {
    if (++calls != 2) // 1 回目は開始時刻、2 回目はループの中 (done() が偽だった後)
      return;
    service(d, 0);
    service(d, 1);
    FakePort::clock_us += 3000000;
  };
  CHECK(d.wait(t));
  CHECK(calls >= 2);
  CHECK(FakePort::fail_count == 0);
}

// 2. join していないコアは待たない。join 後の新しい要求は、その コアの ack を待つ。
static void t02_non_joined_not_waited() {
  reset_all();
  Dom d;
  d.join(0);
  const uint32_t t = d.request();
  FakePort::remote = [&](uint64_t) { service(d, 0); }; // core1 は一度も処理しない
  CHECK(d.wait(t));
  CHECK(FakePort::fail_count == 0);
  CHECK((FakePort::enabled & 2u) == 0u); // core1 の IRQ はまだ無効
  FakePort::remote = nullptr;

  d.join(1);
  const uint32_t t2 = d.request();
  run_handler(d, 0);
  CHECK(!d.done(t2)); // core1 が未 ack
  run_handler(d, 1);
  CHECK(d.done(t2));
}

// 3. 一回の handler 実行で複数の要求を ack できる。番号は連番。
static void t03_two_requests_one_run() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t1 = d.request();
  const uint32_t t2 = d.request();
  run_handler(d, 0);
  run_handler(d, 1);
  CHECK(d.done(t1) && d.done(t2));
  CHECK(t2 == t1 + 1);
}

// 4. 応答しないコアがあると timeout で false。fail は 1 回、done は偽のまま。
static void t04_timeout() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  FakePort::remote = [&](uint64_t) { service(d, 0); }; // core1 は応答しない
  const uint64_t t0 = FakePort::clock_us;
  CHECK(!d.wait(t));
  CHECK(FakePort::fail_count == 1);
  CHECK(FakePort::clock_us - t0 >= q::kTimeoutUs);
  CHECK(!d.done(t));
}

// 5. 番号の桁あふれ: 折返し前の ack は折返し後の番号を満たさない。
static void t05_ticket_wraparound() {
  reset_all();
  Dom d;
  d.seed_for_test(0xFFFFFFFEu);
  d.join(0);
  d.join(1);
  const uint32_t t1 = d.request(); // 0xFFFFFFFF
  CHECK(t1 == 0xFFFFFFFFu);
  run_handler(d, 0);
  run_handler(d, 1); // ack = 0xFFFFFFFF
  CHECK(d.done(t1));

  const uint32_t t2 = d.request(); // 0 (折返し後)
  const uint32_t t3 = d.request(); // 1
  CHECK(t2 == 0u && t3 == 1u);
  CHECK(!d.done(t2)); // 折返し前の ack では満たさない
  CHECK(!d.done(t3));
  run_handler(d, 0); // ack0 = 1, ack1 はまだ 0xFFFFFFFF
  CHECK(!d.done(t2));
  run_handler(d, 1);
  CHECK(d.done(t2) && d.done(t3));
  CHECK(FakePort::fail_count == 0);
}

// 5b. 0x80000000 付近で join した直後: 未 ack の新しい番号を done と判定しない。
static void t05b_seeded_near_half_range() {
  reset_all();
  Dom d;
  d.seed_for_test(0x7FFFFFFFu);
  d.join(0);
  d.join(1);
  const uint32_t t = d.request(); // 0x80000000
  CHECK(t == 0x80000000u);
  CHECK(!d.done(t));
  run_handler(d, 0);
  CHECK(!d.done(t));
  run_handler(d, 1);
  CHECK(d.done(t));
}

// 6. 割込み禁止・handler 内では待たない。fail は 1 回、doorbell は鳴らさない。
static void t06_cannot_wait() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  const uint32_t rings_before = FakePort::ring_count;
  FakePort::can_wait_flag = false;
  CHECK(!d.wait(t));
  CHECK(FakePort::fail_count == 1);
  CHECK(FakePort::ring_count == rings_before);
}

// 7. shadow の invalidate は、そのコアの ack が見える前に、正しいコアで呼ばれる。
static void t07_invalidate_before_ack() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  FakeShadow::probe = [&](uint32_t core) {
    if (core == 1)
      CHECK(!d.done(t)); // core1 の ack はまだ公開されていない
  };
  run_handler(d, 0);
  run_handler(d, 1);
  CHECK(FakeShadow::calls.size() == 2);
  CHECK(FakeShadow::calls[0] == 0u);
  CHECK(FakeShadow::calls[1] == 1u);
  CHECK(d.done(t));
}

// 8. 最初の doorbell が落ちても、wait は鳴らし直しで成功する。
static void t08_lost_doorbell_rerung() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  const uint32_t t = d.request();
  FakePort::drop_rings = 1;
  FakePort::remote = [&](uint64_t) {
    service(d, 0);
    service(d, 1);
  };
  CHECK(d.wait(t));
  CHECK(FakePort::ring_count >= 2);
  CHECK(FakePort::fail_count == 0);
}

// 9. 遅れて join: join(1) の時点の番号で ack 済み扱い。core0 だけ待てばよい。
static void t09_late_joiner() {
  reset_all();
  Dom d;
  d.join(0);
  const uint32_t t = d.request();
  d.join(1);
  CHECK(FakePort::enabled == 3u); // join(1) で IRQ を有効化
  CHECK(!d.done(t));
  run_handler(d, 0);
  CHECK(d.done(t)); // core1 は応答していないが待たない
}

// 10. leave したコアは待たない。
static void t10_leave() {
  reset_all();
  Dom d;
  d.join(0);
  d.join(1);
  d.leave(1);
  CHECK(d.joined() == 1u);
  const uint32_t t = d.request();
  FakePort::remote = [&](uint64_t) { service(d, 0); }; // core1 は応答しない
  CHECK(d.wait(t));
  CHECK(FakePort::fail_count == 0);
}

// 11. 単一コア: join は IRQ を有効化せず、synchronize は即 true、doorbell を鳴らさない。
static void t11_single_core() {
  reset_all();
  using Single = q::domain<q::mode::SINGLE_CORE, 1, FakePort>;
  Single s;
  s.join(0);
  CHECK(FakePort::enable_calls == 0);
  CHECK(s.synchronize());
  CHECK(FakePort::ring_count == 0);
  CHECK(FakePort::fail_count == 0);
}

// 12. コンパイル時の要件。
using NoneDom = q::domain<q::mode::NONE, 2, FakePort>;
using SingleDom = q::domain<q::mode::SINGLE_CORE, 1, FakePort>;

// synchronize() が呼べるか (requires 節で SFINAE 判定)
template <class D>
concept can_synchronize = requires(D d) { d.synchronize(); };

// 板の形だけ見る最小の fake
struct BoardNoMode {
  static constexpr uint32_t CORE_COUNT = 2;
};
struct BoardSingleTwoCores {
  static constexpr q::mode QUIESCE_MODE = q::mode::SINGLE_CORE;
  static constexpr uint32_t CORE_COUNT = 2;
};
struct BoardDoorbellOneCore {
  static constexpr q::mode QUIESCE_MODE = q::mode::DOORBELL;
  static constexpr uint32_t CORE_COUNT = 1;
  static bool quiesce() { return true; }
};
struct BoardDoorbellNoQuiesce {
  static constexpr q::mode QUIESCE_MODE = q::mode::DOORBELL;
  static constexpr uint32_t CORE_COUNT = 2;
};
struct BoardSingleOk {
  static constexpr q::mode QUIESCE_MODE = q::mode::SINGLE_CORE;
  static constexpr uint32_t CORE_COUNT = 1;
};
struct BoardNoneOk {
  static constexpr q::mode QUIESCE_MODE = q::mode::NONE;
  static constexpr uint32_t CORE_COUNT = 2;
};
struct BoardDoorbellOk {
  static constexpr q::mode QUIESCE_MODE = q::mode::DOORBELL;
  static constexpr uint32_t CORE_COUNT = 2;
  static inline int quiesce_calls = 0;
  static uint32_t quiesce_request() { return 0; }
  static bool quiesce_done(uint32_t) { return true; }
  static bool quiesce_wait(uint32_t) { return true; }
  static bool quiesce() {
    ++quiesce_calls;
    return true;
  }
};

static void t12_compile_time() {
  // NONE の domain は synchronize を持たない
  static_assert(!can_synchronize<NoneDom>);
  static_assert(can_synchronize<Dom>);
  static_assert(can_synchronize<SingleDom>);

  using shizuku::concepts::board_quiescence;
  static_assert(!board_quiescence<BoardNoMode>);
  static_assert(!board_quiescence<BoardSingleTwoCores>);
  static_assert(!board_quiescence<BoardDoorbellOneCore>);
  static_assert(!board_quiescence<BoardDoorbellNoQuiesce>);
  static_assert(board_quiescence<BoardSingleOk>);
  static_assert(board_quiescence<BoardNoneOk>);
  static_assert(board_quiescence<BoardDoorbellOk>);
}

// 12b. 共通の呼び口: DOORBELL は Board::quiesce() を呼ぶ。
static void t12b_board_synchronize_calls_quiesce() {
  BoardDoorbellOk::quiesce_calls = 0;
  CHECK(q::synchronize<BoardDoorbellOk>());
  CHECK(BoardDoorbellOk::quiesce_calls == 1);
}

int main() {
  t01_ack_delay();
  t01b_preempted_after_done_check();
  t02_non_joined_not_waited();
  t03_two_requests_one_run();
  t04_timeout();
  t05_ticket_wraparound();
  t05b_seeded_near_half_range();
  t06_cannot_wait();
  t07_invalidate_before_ack();
  t08_lost_doorbell_rerung();
  t09_late_joiner();
  t10_leave();
  t11_single_core();
  t12_compile_time();
  t12b_board_synchronize_calls_quiesce();
  std::printf("quiescence_test: 14 test functions passed\n");
  return 0;
}
