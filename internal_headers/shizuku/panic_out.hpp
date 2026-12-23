#ifndef SHIZUKU_PANIC_OUT_HPP
#define SHIZUKU_PANIC_OUT_HPP

#include <cstdint>

// panic の本文を最後まで出して止まるための部品。例外の中・割込み禁止・錠を持ったままでも動くよう、
// 割込みも錠も sleep も使わない (待ちは時計を直に読む、上限つきのポーリングだけ)。
namespace shizuku {

// panic の本文を出すのは 1 回だけ。同じコアの 2 度目は入れ子にせず、相手のコアが先なら黙って止まる。
// 1 語の読み書きと順序だけで決める: RP2040 の CAS は SDK の錠を取るので、錠を持って落ちると固まる。
// 割込みを止めてから呼ぶ (決めている間に同じコアで割り込まれると、相手が待ち続ける)。
struct panic_gate {
  enum class entry : uint8_t {
    FIRST,  // 本文を出す
    NESTED, // 本文を出している途中でまた panic した。1 行だけ出して止まる
    STOP,   // 何も出さずに止まる
  };

  entry enter(uint32_t core) {
    const uint32_t before = load(m_state[core]);
    if (before == PRINTING) {
      store(m_state[core], STOPPED);
      return entry::NESTED;
    }
    if (before != NONE) return entry::STOP;
    store(m_state[core], DECIDING);
    // 名乗りの書込みと相手の読取りを入れ替えない。両方が相手を見落とすことは無くなる。
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    uint32_t other = load(m_state[core ^ 1u]);
    // 同時ならコア 0 が出す。コア 1 は待たずに譲るので、コア 0 の待ちは数命令で終わる。
    if (core == 0)
      while (other == DECIDING) other = load(m_state[1]);
    if (other == NONE || (core == 0 && other == YIELDED)) {
      store(m_state[core], PRINTING);
      return entry::FIRST;
    }
    store(m_state[core], other == DECIDING ? YIELDED : STOPPED);
    return entry::STOP;
  }
  bool panicked(uint32_t core) const { return load(m_state[core]) != NONE; }

private:
  enum : uint32_t { NONE, DECIDING, PRINTING, YIELDED, STOPPED };
  static uint32_t load(const uint32_t &word) { return __atomic_load_n(&word, __ATOMIC_ACQUIRE); }
  static void store(uint32_t &word, uint32_t value) { __atomic_store_n(&word, value, __ATOMIC_RELEASE); }
  uint32_t m_state[2] = {};
};

// 診断の口へ積んだ直近のバイトの写し。panic のとき、まだ送られていない分をここから出す。
template <uint32_t N> struct panic_tail {
  char bytes[N] = {};
  uint32_t count = 0;

  void push(char value) {
    bytes[count % N] = value;
    count = count + 1u;
  }
};

// USB の IN の口へパケットを直に積む。PORT が口の実体 (static 関数だけ):
//   ready()  口が開いているか          busy()  前のパケットがまだ送られていないか
//   last_data1()  最後に積んだ PID     start(data, length, data1)  1 パケットを積む
//   now_us()  時計 (32bit)
template <class PORT> class panic_writer {
public:
  static constexpr uint32_t kPacketBytes = 64;
  static constexpr uint32_t kTimeoutUs = 100000; // 相手が 1 パケットを読むまで待つ上限

  // 前に積んだパケットを待ってから始める。
  void begin() {
    m_dead = !PORT::ready();
    if (!wait_sent()) return;
    m_data1 = !PORT::last_data1();
    // 最初の 1 パケットは PID を合わせるための捨て石 (改行)。PID が食い違っていれば相手はこれを
    // 読み捨て、次から合う。合っていれば空行が 1 つ増えるだけ。
    put('\n');
    flush();
  }

  // \n は \r\n にする。読む相手がいなければ、上限まで 1 回だけ待って以後は捨てる。
  void write(const char *text, uint32_t length) {
    for (uint32_t index = 0; index < length; ++index) {
      if (text[index] == '\n' && m_last != '\r') put('\r');
      put(text[index]);
    }
    flush();
  }

  // 送られていない unsent バイトを写しから出す。
  template <uint32_t N> void write_tail(const panic_tail<N> &tail, uint32_t unsent) {
    if (unsent > N) unsent = N;
    if (unsent > tail.count) unsent = tail.count;
    for (uint32_t index = tail.count - unsent; index != tail.count; ++index)
      put(tail.bytes[index % N]);
    flush();
  }

  // 積んだ分を送り切る。
  void flush() {
    if (m_length != 0) {
      const bool full = m_length == kPacketBytes;
      send();
      if (full) send(); // 相手の読取りは短いパケットで終わる
    }
    wait_sent();
  }

private:
  void put(char value) {
    if (m_length >= kPacketBytes) send();
    m_packet[m_length++] = static_cast<uint8_t>(value);
    m_last = value;
  }
  void send() {
    const uint32_t length = m_length;
    m_length = 0;
    if (!wait_sent()) return;
    PORT::start(m_packet, length, m_data1);
    m_data1 = !m_data1;
  }
  bool wait_sent() {
    if (m_dead) return false;
    const uint32_t start = PORT::now_us();
    while (PORT::busy()) {
      if (PORT::now_us() - start > kTimeoutUs) {
        m_dead = true;
        return false;
      }
    }
    return true;
  }

  uint8_t m_packet[kPacketBytes] = {};
  uint32_t m_length = 0;
  char m_last = 0;
  bool m_data1 = false;
  bool m_dead = true;
};

} // namespace shizuku

#endif // SHIZUKU_PANIC_OUT_HPP
