// panic の本文が、例外の中・割込み禁止・錠を持ったままでも最後まで出て止まることの host 試験。
// 本物の部品 (panic_gate / panic_writer / panic_tail) を、USB の口と相手 (PC) の模型の上で動かす。
#include "shizuku/panic_out.hpp"

#include <cstdint>
#include <cstdio>
#include <string>
#include <thread>

namespace {
int g_failed = 0;
void check(bool ok, const char *name) {
  std::printf("%s %s\n", ok ? "PASS" : "FAIL", name);
  if (!ok) ++g_failed;
}

using gate_t = shizuku::panic_gate;

// USB の口と PC の模型。PC は期待する PID と違うパケットを受け取るが捨てる。
struct usb {
  static inline bool open, reading, full, data1, host_expects;
  static inline uint32_t clock, sent_at, overwrites, waited, empty_packets;
  static inline std::string wire, received;

  static void reset() {
    open = reading = true;
    full = data1 = host_expects = false;
    clock = sent_at = overwrites = waited = empty_packets = 0;
    wire.clear();
    received.clear();
  }
  static void step() {
    ++clock;
    if (!full || !reading || clock - sent_at < 50) return;
    full = false;
    if (data1 != host_expects) return;
    host_expects = !host_expects;
    if (wire.empty()) ++empty_packets;
    received += wire;
  }
  static bool ready() { return open; }
  static bool busy() { step(); ++waited; return full; }
  static bool last_data1() { return data1; }
  static uint32_t now_us() { step(); return clock; }
  static void start(const uint8_t *bytes, uint32_t length, bool pid) {
    if (full) ++overwrites;
    wire.assign(reinterpret_cast<const char *>(bytes), length);
    data1 = pid;
    full = true;
    sent_at = clock;
  }
};
using writer_t = shizuku::panic_writer<usb>;

void write(writer_t &writer, const std::string &text) {
  writer.write(text.data(), static_cast<uint32_t>(text.size()));
}
std::string crlf(const std::string &text) {
  std::string out;
  for (char c : text) {
    if (c == '\n') out += '\r';
    out += c;
  }
  return out;
}

// 例外の中の panic。drain が「sleep してから次を書く」作り (修正前) なら、sleep がまた panic を呼ぶ。
struct machine {
  bool in_exception = true;
  uint32_t panics = 0, deepest = 0, depth = 0;
  std::string printed;
  static constexpr uint32_t kGiveUp = 1000; // RAM を潰し切るまで止まらない代わりの打切り

  void old_panic(const std::string &message) {
    ++panics;
    if (++depth > deepest) deepest = depth;
    if (depth < kGiveUp) {
      old_drain();
      if (panics < kGiveUp) printed += message;
    }
    --depth;
  }
  void old_drain() {
    if (in_exception) old_panic("Attempted to sleep inside of an exception handler");
  }
  void panic(gate_t &gate, writer_t &writer, const std::string &message, bool again) {
    ++panics;
    if (++depth > deepest) deepest = depth;
    switch (gate.enter(0)) {
    case gate_t::entry::FIRST:
      writer.begin();
      write(writer, "[PANIC] core=0\n");
      if (again) return panic(gate, writer, "second", again);
      write(writer, message);
      write(writer, "[PANIC] halting\n");
      return;
    case gate_t::entry::NESTED:
      write(writer, "[PANIC] again\n");
      if (again) return panic(gate, writer, "third", again);
      return;
    case gate_t::entry::STOP:
      return;
    }
  }
};

void run_body(machine &m, const std::string &message, std::string &out) {
#if defined(SHIZUKU_PANIC_OUT_OLD)
  m.old_panic(message);
  out = m.printed;
#else
  static gate_t gate;
  gate = {};
  writer_t writer;
  m.panic(gate, writer, message, false);
  out = usb::received;
#endif
}

void test_body_in_exception() {
  usb::reset();
  machine m;
  std::string out;
  std::string message;
  for (int line = 0; line < 40; ++line) message += "line " + std::to_string(line) + " of the body\n";
  run_body(m, message, out);
  check(m.panics == 1 && m.deepest == 1, "a panic inside an exception does not nest");
  check(out.find(crlf(message)) != std::string::npos, "the whole body reaches the host");
  check(out.size() >= 17 && out.compare(out.size() - 17, 17, "[PANIC] halting\r\n") == 0,
        "the last line is the halt line");
}

void test_second_panic_stops() {
  usb::reset();
  usb::host_expects = true; // PID は合っている
  gate_t gate;
  writer_t writer;
  machine m;
  m.panic(gate, writer, "body", true);
  check(m.panics == 3, "a panic inside a panic stops at once");
  check(usb::received == "\n[PANIC] core=0\r\n[PANIC] again\r\n",
        "the second panic adds one line and the third adds nothing");
}

void test_two_cores() {
  gate_t gate;
  check(gate.enter(1) == gate_t::entry::FIRST, "the first core prints");
  check(gate.enter(0) == gate_t::entry::STOP, "the other core stops silently");
  check(gate.enter(0) == gate_t::entry::STOP, "and stays silent if it panics again");
  check(gate.panicked(0) && gate.panicked(1), "both cores are known to have panicked");
  check(gate.enter(1) == gate_t::entry::NESTED, "the owner still gets its one extra line");
}

void test_two_cores_at_once() {
  uint32_t wrong = 0;
  for (int round = 0; round < 3000; ++round) {
    gate_t gate;
    gate_t::entry got[2];
    std::thread first([&] { got[0] = gate.enter(0); });
    std::thread second([&] { got[1] = gate.enter(1); });
    first.join();
    second.join();
    if ((got[0] == gate_t::entry::FIRST) == (got[1] == gate_t::entry::FIRST)) ++wrong;
  }
  check(wrong == 0, "exactly one core prints when both panic at once");
}

void test_pid() {
  for (int wrong = 0; wrong < 2; ++wrong) {
    usb::reset();
    usb::data1 = false;
    usb::host_expects = wrong == 0; // 正しければ次は DATA1
    writer_t writer;
    writer.begin();
    write(writer, "first\n");
    write(writer, "second\n");
    const std::string want = wrong == 0 ? "\nfirst\r\nsecond\r\n" : "first\r\nsecond\r\n";
    check(usb::received == want, wrong ? "a wrong PID costs only the leading newline"
                                       : "a right PID loses nothing");
  }
}

void test_packet_in_flight() {
  usb::reset();
  usb::host_expects = false;
  const uint8_t before[] = {'o', 'l', 'd', '|'};
  usb::start(before, 4, false);
  writer_t writer;
  writer.begin();
  write(writer, "new\n");
  check(usb::overwrites == 0, "a packet in flight is not overwritten");
  check(usb::received == "old|\nnew\r\n", "the packet in flight arrives before the body");
}

void test_unsent_tail() {
  usb::reset();
  usb::host_expects = true;
  shizuku::panic_tail<256> tail;
  std::string all;
  for (int i = 0; i < 1000; ++i) {
    const char c = static_cast<char>('a' + i % 26);
    tail.push(c);
    all += c;
  }
  writer_t writer;
  writer.begin();
  writer.write_tail(tail, 200);
  check(usb::received == "\n" + all.substr(800), "unsent diagnostics come out before the body");
  usb::received.clear();
  writer.write_tail(tail, 100000);
  check(usb::received == all.substr(1000 - 256), "a broken count is cut to the copy");
  shizuku::panic_tail<256> fresh;
  fresh.push('x');
  usb::received.clear();
  writer.write_tail(fresh, 256);
  check(usb::received == "x", "bytes never written are not sent");
}

void test_full_packet() {
  usb::reset();
  usb::host_expects = true;
  writer_t writer;
  writer.begin();
  write(writer, std::string(128, 'z'));
  check(usb::received == "\n" + std::string(128, 'z') && usb::empty_packets == 1,
        "a body ending on a full packet is closed by an empty one");
}

void test_no_reader() {
  usb::reset();
  usb::reading = false;
  writer_t writer;
  writer.begin();
  for (int i = 0; i < 100; ++i) write(writer, "nobody reads this\n");
  check(usb::clock < 2 * writer_t::kTimeoutUs + 1000, "without a reader the wait is taken once");
  usb::reset();
  usb::open = false;
  writer_t closed;
  closed.begin();
  write(closed, "x\n");
  check(usb::waited == 0 && usb::overwrites == 0 && !usb::full, "a closed port is not touched");
}
} // namespace

int main() {
  test_body_in_exception();
  test_second_panic_stops();
  test_two_cores();
  test_two_cores_at_once();
  test_pid();
  test_packet_in_flight();
  test_unsent_tail();
  test_full_packet();
  test_no_reader();
  std::printf("%s\n", g_failed == 0 ? "ALL PASS" : "FAILED");
  return g_failed == 0 ? 0 : 1;
}
