// armv8m_fp_frame.hpp の host 試験 (拡張フレームの扱いの選択と語の移動)。
#include <cstdint>
#include <cstdio>
#include "shizuku/armv8m_fp_frame.hpp"

using namespace shizuku::armv8m_fp_frame;

static int failures = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++failures; } } while (0)

int main() {
  // 拡張フレーム (bit4=0) へ戻るときは、呼出し・戻りとも基本フレームにする。
  CHECK(choose(0xFFFFFFACu, false, false) == action::COMPACT);
  CHECK(choose(0xFFFFFFACu, false, true) == action::COMPACT);
  CHECK(choose(0xFFFFFFACu, true, false) == action::COMPACT);
  CHECK(choose(0xFFFFFFACu, true, true) == action::SCRUB_RESULT);
  // 基本フレーム (bit4=1) は書き換えない。
  CHECK(choose(0xFFFFFFBCu, false, false) == action::KEEP);
  CHECK(choose(0xFFFFFFBCu, true, true) == action::KEEP);

  uint32_t frame[30];
  for (unsigned i = 0; i < 30; ++i) frame[i] = 0xa000u + i;
  frame[7] = 0x01000200u; // xPSR bit9 (8 byte 詰め物あり) はそのまま移る
  uint32_t *basic = compact(frame);
  CHECK(basic == frame + 18);
  CHECK(basic + 8 == frame + 26); // 上端 (= 復帰後の SP) は変わらない
  for (unsigned i = 0; i < 7; ++i) CHECK(basic[i] == 0xa000u + i);
  CHECK(basic[7] == 0x01000200u);
  for (unsigned i = 0; i < 18; ++i) CHECK(frame[i] == 0); // FP の値も写し元も残らない
  for (unsigned i = 26; i < 30; ++i) CHECK(frame[i] == 0xa000u + i); // フレームの外は触らない

  for (unsigned i = 0; i < 30; ++i) frame[i] = 0xb000u + i;
  scrub_result(frame);
  for (unsigned i = 0; i < 10; ++i) CHECK(frame[i] == 0xb000u + i); // 整数の 8 語と s0 / s1 は残る
  for (unsigned i = 10; i < 26; ++i) CHECK(frame[i] == 0);          // s2-s15, FPSCR, 予約
  for (unsigned i = 26; i < 30; ++i) CHECK(frame[i] == 0xb000u + i);

  if (failures == 0) std::printf("armv8m_fp_frame_test: PASS\n");
  return failures != 0;
}
