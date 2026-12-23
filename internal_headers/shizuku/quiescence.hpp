#ifndef SHIZUKU_QUIESCENCE_HPP
#define SHIZUKU_QUIESCENCE_HPP
#include <cstdint>

// 猶予期間 (quiescence)。管理側 (取消し・差替え) が「どのコアも古い版を読み終えた」
// ことを待つための部品。速い経路 (SVC / PendSV) は何もしない — 待つ費用は全部
// 管理側が払う。
//
// 前提 (DOORBELL):
//  (1) 版を読むのは doorbell IRQ より高い優先度の例外の中だけ。
//  (2) doorbell IRQ は最低優先度なので、その例外を追い越さない。
//  (3) join していないコアは、版を読む例外を 1 度も実行していない。
namespace shizuku::quiescence {

enum class mode : uint8_t {
  SINGLE_CORE, // 単一コアで trap が割込み禁止で走り切る。待つ相手が居ない
  DOORBELL,    // コア間 doorbell で ack を集める
  NONE,        // 仕組みが無い。呼び手は従来の版照合 (seqlock) を残すこと
};

inline constexpr uint64_t kTimeoutUs = 2'000'000; // 超えたら panic (未同期のまま返さない)
inline constexpr uint64_t kReringUs = 100;        // 届かなかった doorbell の鳴らし直し

// ack の直前に「そのコアが手元に持つ保護の写し」を捨てる口。今は空。
struct no_shadow {
  static void invalidate(uint32_t) {}
};

// PORT は機械語だけを持つ (判断はここ):
//   enable(core)  このコアの doorbell IRQ を有効にする (pending は消さない)
//   ring()        自コアを含む全コアの doorbell を叩く。それまでの書込みが先に届くこと
//   clear()       自コアの doorbell を消す。以後の load より先に完了すること
//   can_wait()    thread mode かつ割込みを mask していない
//   now_us() / relax() / fail(msg) (fail は本来戻らない)
template <mode MODE, uint32_t CORES, class PORT, class SHADOW = no_shadow>
class domain {
  static_assert(MODE != mode::SINGLE_CORE || CORES == 1,
                "SINGLE_CORE requires exactly one core");
  static_assert(MODE != mode::DOORBELL || (CORES > 1 && CORES <= 32),
                "DOORBELL requires 2..32 cores");

public:
  // 版を読む例外を最初に実行する前に、各コアが自分で呼ぶ。
  void join(uint32_t core) {
    if constexpr (MODE == mode::DOORBELL) {
      // ack を先に置く (bit が見えた書き手に前世の ack を読ませない)。
      __atomic_store_n(&m_acked[core], __atomic_load_n(&m_requested, __ATOMIC_ACQUIRE),
                       __ATOMIC_RELEASE);
      __atomic_fetch_or(&m_joined, 1u << core, __ATOMIC_RELEASE);
      // 対: request() の fence。書き手がこの bit を見落とすなら、このコアの
      // 以後の load は書き手の状態書込みを見る。
      __atomic_thread_fence(__ATOMIC_SEQ_CST);
      PORT::enable(core);
    }
  }

  // そのコアが版を読む例外を二度と実行しないと分かってから呼ぶ (reset 前など)。
  void leave(uint32_t core) {
    if constexpr (MODE == mode::DOORBELL)
      __atomic_fetch_and(&m_joined, ~(1u << core), __ATOMIC_RELEASE);
  }

  uint32_t joined() const { return __atomic_load_n(&m_joined, __ATOMIC_ACQUIRE); }

  // 要求番号を採る。状態を書いた後に呼ぶ (表の錠の中でよい。待ちは錠の外)。
  uint32_t request()
    requires(MODE == mode::DOORBELL)
  {
    // release: 対は on_doorbell() の acquire load。番号を見たコアは状態も見る。
    // RMW の連鎖なので、後の番号を見れば前の要求の書込みも見える。
    const uint32_t ticket = __atomic_add_fetch(&m_requested, 1u, __ATOMIC_ACQ_REL);
    __atomic_thread_fence(__ATOMIC_SEQ_CST); // 対: join() の fence
    return ticket;
  }

  // join している全コアが ticket 以降を ack したか (番号は桁あふれする)。
  bool done(uint32_t ticket) const
    requires(MODE == mode::DOORBELL)
  {
    const uint32_t mask = joined();
    for (uint32_t core = 0; core < CORES; ++core) {
      if (!(mask & (1u << core)))
        continue;
      // acquire: 対は on_doorbell() の release store。ack を見た後の旧面の再利用は、
      // そのコアが旧面を読み終えた後になる。
      const uint32_t ack = __atomic_load_n(&m_acked[core], __ATOMIC_ACQUIRE);
      if (static_cast<int32_t>(ack - ticket) < 0)
        return false;
    }
    return true;
  }

  // 表の錠を持たず、thread mode・割込み可で呼ぶ。false は PORT::fail が戻った時だけ
  // (= 同期できていない)。
  bool wait(uint32_t ticket)
    requires(MODE == mode::DOORBELL)
  {
    if (!PORT::can_wait()) {
      PORT::fail("quiescence: wait in handler mode or with interrupts masked");
      return false;
    }
    PORT::ring();
    const uint64_t start = PORT::now_us();
    uint64_t rung = start;
    while (!done(ticket)) {
      const uint64_t now = PORT::now_us();
      if (now - start >= kTimeoutUs) {
        // done() を読んでから時刻を読むまでに長く横取りされ得る。諦める前に読み直す。
        if (done(ticket))
          return true;
        PORT::fail("quiescence: a core did not acknowledge in time");
        return false;
      }
      if (now - rung >= kReringUs) {
        PORT::ring();
        rung = now;
      }
      PORT::relax();
    }
    return true;
  }

  bool synchronize()
    requires(MODE != mode::NONE)
  {
    if constexpr (MODE == mode::DOORBELL) {
      return wait(request());
    } else {
      // trap は割込み禁止で走り切る。要るのは compiler が書込みを越えないことだけ。
      __atomic_signal_fence(__ATOMIC_SEQ_CST);
      return true;
    }
  }

  // doorbell IRQ (最低優先度) の本体。
  void on_doorbell(uint32_t core)
    requires(MODE == mode::DOORBELL)
  {
    PORT::clear(); // 先に消す: この後に来た要求は IRQ を再び立てる
    const uint32_t seen = __atomic_load_n(&m_requested, __ATOMIC_ACQUIRE);
    SHADOW::invalidate(core);
    __atomic_store_n(&m_acked[core], seen, __ATOMIC_RELEASE);
  }

  // 試験が番号の桁あふれを作るための口。join の前にだけ呼ぶ。
  void seed_for_test(uint32_t value) { m_requested = value; }

private:
  uint32_t m_requested = 0;
  uint32_t m_joined = 0;
  uint32_t m_acked[CORES] = {};
};

// 共通側の呼び口。BOARD::QUIESCE_MODE は board concept が必須にしている。
// 管理側は「状態を書く → request() (表の錠の中でよい) → 錠を外す → wait()」の順で使う。
// SINGLE_CORE は待つ相手が居ないので、番号は使わず compiler の順序だけを固定する。
template <class BOARD>
inline uint32_t request()
  requires(BOARD::QUIESCE_MODE != mode::NONE)
{
  if constexpr (BOARD::QUIESCE_MODE == mode::DOORBELL) {
    return BOARD::quiesce_request();
  } else {
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    return 0;
  }
}
template <class BOARD>
inline bool done(uint32_t ticket)
  requires(BOARD::QUIESCE_MODE != mode::NONE)
{
  if constexpr (BOARD::QUIESCE_MODE == mode::DOORBELL)
    return BOARD::quiesce_done(ticket);
  else
    return true;
}
template <class BOARD>
inline bool wait(uint32_t ticket)
  requires(BOARD::QUIESCE_MODE != mode::NONE)
{
  if constexpr (BOARD::QUIESCE_MODE == mode::DOORBELL) {
    return BOARD::quiesce_wait(ticket);
  } else {
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    return true;
  }
}
template <class BOARD>
inline bool synchronize()
  requires(BOARD::QUIESCE_MODE != mode::NONE)
{
  if constexpr (BOARD::QUIESCE_MODE == mode::DOORBELL) {
    return BOARD::quiesce();
  } else {
    __atomic_signal_fence(__ATOMIC_SEQ_CST);
    return true;
  }
}

} // namespace shizuku::quiescence
#endif // SHIZUKU_QUIESCENCE_HPP
