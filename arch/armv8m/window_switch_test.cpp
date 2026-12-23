// MPU の窓を書き換える途中の状態を、1 語の store ごとに全部見る。
// 書込み列は実機と同じもの: まとめ書きは inline asm の文字列を下の小さな解釈器で実行し、1 region の書込みは
// write_region_pair を記録する型で実体化する。
//
// 前提: STM は番号の小さいレジスタから順に (= RBAR → RLAR → 次の region) 書く。
#include "arch/armv8m/mpu_switch_asm.hpp"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <functional>
#include <map>
#include <sstream>
#include <string>
#include <vector>

namespace {

struct Window {
  uint32_t rbar, rlar;
};
struct Mpu {
  Window region[4];
};

// 有効な番地の区間 [begin, end]。閉じている (EN=0、または BASE > LIMIT) なら空。
bool range_of(const Window &w, uint32_t &begin, uint32_t &end) {
  if ((w.rlar & 1u) == 0) return false;
  begin = w.rbar & ~31u;
  end = w.rlar | 31u;
  return begin <= end;
}
bool closed(const Window &w) {
  uint32_t b, e;
  return !range_of(w, b, e);
}
bool same(const Window &a, const Window &b) { return a.rbar == b.rbar && a.rlar == b.rlar; }
bool overlap(const Window &a, const Window &b) {
  uint32_t ab, ae, bb, be;
  return range_of(a, ab, ae) && range_of(b, bb, be) && ab <= be && bb <= ae;
}

int failures = 0;
void report(const char *what, const char *name, int region, const Window &w) {
  if (++failures <= 8)
    std::printf("FAIL %s [%s] region %d: rbar=%08x rlar=%08x\n", what, name, 4 + region,
                (unsigned)w.rbar, (unsigned)w.rlar);
}

// 途中の 1 状態: どの region も「旧・新・閉じた」のどれかで、有効な region どうしは重ならない。
void check(const Mpu &now, const Mpu &from, const Mpu &to, const char *name) {
  for (int i = 0; i < 4; ++i) {
    const Window &w = now.region[i];
    if (!closed(w) && !same(w, from.region[i]) && !same(w, to.region[i]))
      report("mixed window", name, i, w);
    for (int j = i + 1; j < 4; ++j)
      if (overlap(w, now.region[j])) report("overlapping regions", name, i, w);
  }
}

// --- asm の解釈器 ------------------------------------------------------------
constexpr uint32_t MPU_AT = 0x1000, SHADOW_AT = 0x2000, WORDS_AT = 0x3000;

struct Machine {
  std::map<std::string, uint32_t> reg;
  std::map<uint32_t, uint32_t> mem;
  Mpu mpu;
  const Mpu *from, *to;
  const char *name;
  int mpu_stores = 0;

  uint32_t *mpu_word(uint32_t at) {
    const uint32_t i = (at - MPU_AT) / 4;
    if (i >= 8) std::abort();
    Window &w = mpu.region[i / 2];
    return (i & 1) ? &w.rlar : &w.rbar;
  }
  void store(uint32_t at, uint32_t value) {
    if (at >= MPU_AT && at < SHADOW_AT) {
      *mpu_word(at) = value;
      ++mpu_stores;
      check(mpu, *from, *to, name);
    } else {
      mem[at] = value;
    }
  }
};

// "%[mpu]!" → "mpu" (writeback = true)、"r12" → "r12"。
std::string operand(std::string token, bool *writeback = nullptr) {
  if (writeback) *writeback = token.find('!') != std::string::npos;
  std::string out;
  for (char c : token)
    if (c != '%' && c != '[' && c != ']' && c != '!' && c != ',' && c != '{' && c != '}' && c != '#')
      out += c;
  return out;
}

std::vector<std::string> register_list(std::istringstream &in) {
  std::vector<std::string> list;
  std::string token;
  while (in >> token) {
    token = operand(token);
    const auto dash = token.find('-');
    if (dash == std::string::npos) {
      list.push_back(token);
      continue;
    }
    const int first = std::stoi(token.substr(1, dash - 1)), last = std::stoi(token.substr(dash + 2));
    for (int r = first; r <= last; ++r) list.push_back("r" + std::to_string(r));
  }
  return list;
}

void execute(Machine &m, const char *text) {
  std::istringstream lines(text);
  std::string line;
  while (std::getline(lines, line)) {
    std::istringstream in(line);
    std::string op, first;
    if (!(in >> op)) continue;
    in >> first;
    if (op == "stm" || op == "ldm") {
      bool writeback = false;
      const std::string base = operand(first, &writeback);
      uint32_t at = m.reg.at(base);
      for (const auto &r : register_list(in)) {
        if (op == "stm")
          m.store(at, m.reg.at(r));
        else
          m.reg[r] = m.mem.at(at);
        at += 4;
      }
      if (writeback) m.reg[base] = at;
    } else if (op == "movs") {
      std::string value;
      in >> value;
      m.reg[operand(first)] = std::stoul(operand(value));
    } else if (op == "str" || op == "ldr") {
      std::string base, offset;
      in >> base >> offset;
      const uint32_t at = m.reg.at(operand(base)) + (offset.empty() ? 0 : std::stoul(operand(offset)));
      if (op == "str")
        m.store(at, m.reg.at(operand(first)));
      else
        m.reg[operand(first)] = m.mem.at(at);
    } else {
      std::printf("unknown instruction: %s\n", line.c_str());
      std::abort();
    }
  }
}

// レジスタの割付は armv8m.hpp の register 変数と同じ (stack_rbar .. grant_rlar = r1-r7, r12)。
void run_write(const Mpu &from, const Mpu &to, const char *name) {
  Machine m{{}, {}, from, &from, &to, name};
  const char *names[8] = {"r1", "r2", "r3", "r4", "r5", "r6", "r7", "r12"};
  uint32_t words[8];
  for (int i = 0; i < 4; ++i) {
    words[2 * i] = to.region[i].rbar;
    words[2 * i + 1] = to.region[i].rlar;
  }
  for (int i = 0; i < 8; ++i) m.reg[names[i]] = words[i];
  m.reg["lr"] = 7;
  m.reg["zero"] = 0;
  m.reg["mpu"] = MPU_AT;
  m.reg["shadow"] = SHADOW_AT;
  execute(m, SHIZUKU_ARMV8M_WRITE_WINDOWS_ASM);
  for (int i = 0; i < 4; ++i)
    if (!same(m.mpu.region[i], to.region[i])) report("final state", name, i, m.mpu.region[i]);
  for (int i = 0; i < 8; ++i)
    if (m.mem.at(SHADOW_AT + 4 * i) != words[i]) std::abort();
  if (m.mem.at(SHADOW_AT + 32) != 7 || m.mem.at(SHADOW_AT + 36) != 0) std::abort();
}

void run_restore(const Mpu &from, const Mpu &to, const char *name) {
  Machine m{{}, {}, from, &from, &to, name};
  // 像: stack_rlar, data, mmio, grant, window_epoch (stack の RBAR はレジスタで渡る)。
  const uint32_t image[8] = {to.region[0].rlar, to.region[1].rbar, to.region[1].rlar,
                             to.region[2].rbar, to.region[2].rlar, to.region[3].rbar,
                             to.region[3].rlar, 7};
  for (int i = 0; i < 8; ++i) m.mem[WORDS_AT + 4 * i] = image[i];
  m.reg["r1"] = to.region[0].rbar;
  m.reg["words"] = WORDS_AT;
  m.reg["mpu"] = MPU_AT;
  m.reg["shadow"] = SHADOW_AT;
  execute(m, SHIZUKU_ARMV8M_RESTORE_WINDOWS_ASM);
  for (int i = 0; i < 4; ++i) {
    if (!same(m.mpu.region[i], to.region[i])) report("final state", name, i, m.mpu.region[i]);
    if (m.mem.at(SHADOW_AT + 8 * i) != to.region[i].rbar ||
        m.mem.at(SHADOW_AT + 8 * i + 4) != to.region[i].rlar)
      std::abort();
  }
  if (m.mem.at(SHADOW_AT + 32) != 7 || m.mem.at(SHADOW_AT + 36) != 0) std::abort();
}

// --- 1 region の書込み (region_program) --------------------------------------
struct RecordingPair {
  struct Field {
    uint32_t *word;
    const std::function<void()> *after;
    void operator=(uint32_t value) {
      *word = value;
      (*after)();
    }
  };
  Field rbar, rlar;
};

void run_pair(const Window &from, const Window &to, const char *name) {
  Window now = from;
  int stores = 0, counted = 0;
  const std::function<void()> after = [&] {
    ++stores;
    if (!closed(now) && !same(now, from) && !same(now, to)) report("mixed window", name, 0, now);
  };
  RecordingPair pair{{&now.rbar, &after}, {&now.rlar, &after}};
  shizuku::archs::armv8m_detail::write_region_pair(pair, to.rbar, to.rlar, [&] { ++counted; });
  if (to.rlar != 0 ? !same(now, to) : !closed(now)) report("final state", name, 0, now);
  if (stores != counted) report("store count", name, 0, now);
}

// --- 窓の組 ------------------------------------------------------------------
constexpr Window open(uint32_t base, uint32_t last) { return {base | 3u, (last & ~31u) | 1u}; }

struct Pair {
  const char *name;
  Window from, to;
};
// 番地は region ごとに 1 MiB ずつずらすので、旧どうし・新どうしは重ならない。
const Pair kPairs[] = {
    {"disjoint: new above old", open(0x1000, 0x1fff), open(0x8000, 0x8fff)},
    {"disjoint: new below old", open(0x8000, 0x8fff), open(0x1000, 0x1fff)},
    {"partial: new above old", open(0x1000, 0x2fff), open(0x2000, 0x3fff)},
    {"partial: new below old", open(0x2000, 0x3fff), open(0x1000, 0x2fff)},
    {"new contains old", open(0x3000, 0x3fff), open(0x1000, 0x8fff)},
    {"old contains new", open(0x1000, 0x8fff), open(0x3000, 0x3fff)},
    {"same", open(0x1000, 0x1fff), open(0x1000, 0x1fff)},
    {"open to closed", open(0x1000, 0x8fff), {0xFFFFFFE0u, 0}},
    {"closed to open", {0xFFFFFFE0u, 0}, open(0x1000, 0x8fff)},
    {"disabled with stale rbar to open", {0x1003u, 0}, open(0x8000, 0x8fff)},
    {"closed to closed", {0xFFFFFFE0u, 0}, {0xFFFFFFE0u, 0}},
};

Window shifted(Window w, uint32_t by) {
  if (w.rlar == 0) return w;
  return {w.rbar + by, w.rlar + by};
}
}  // namespace

int main() {
  std::setvbuf(stdout, nullptr, _IONBF, 0);  // abort しても診断を失わない
  for (const Pair &p : kPairs) {
    run_pair(p.from, p.to, p.name);
    // 4 region を同じ形で動かす場合と、1 region だけが動く場合。
    Mpu from, to;
    for (int i = 0; i < 4; ++i) {
      from.region[i] = shifted(p.from, 0x100000u * (i + 1));
      to.region[i] = shifted(p.to, 0x100000u * (i + 1));
    }
    run_write(from, to, p.name);
    run_restore(from, to, p.name);
    for (int moving = 0; moving < 4; ++moving) {
      Mpu only = from;
      only.region[moving] = to.region[moving];
      run_write(from, only, p.name);
      run_restore(from, only, p.name);
    }
  }
  // region をまたぐ入れ替わり: ある region の新しい窓が、別の region の旧い窓と同じ番地を使う。
  const Window a = open(0x1000, 0x1fff), b = open(0x8000, 0x8fff), c = open(0x10000, 0x10fff),
               d = open(0x18000, 0x18fff);
  const Mpu before{{a, b, c, d}};
  for (const Mpu &after : {Mpu{{b, a, d, c}}, Mpu{{d, c, b, a}}, Mpu{{c, d, a, b}}}) {
    run_write(before, after, "regions swap addresses");
    run_restore(before, after, "regions swap addresses");
  }
  if (failures != 0) {
    std::printf("window_switch_test: %d FAIL\n", failures);
    return 1;
  }
  std::puts("window_switch_test: PASS");
}
