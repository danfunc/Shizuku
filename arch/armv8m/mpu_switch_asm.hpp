#ifndef SHIZUKU_ARMV8M_MPU_SWITCH_ASM_HPP
#define SHIZUKU_ARMV8M_MPU_SWITCH_ASM_HPP
// region 4..7 をまとめて書き換える命令列と、1 region を書く順序。
// 実機の inline asm と host 試験 (window_switch_test) は同じ文字列・同じ関数を使う (試験側に順序の写しは無い)。
// asm の operand: [mpu] = &MPU_RBAR (+0,+8,+16,+24 が RBAR、+4,+12,+20,+28 が RLAR)。
//
// ★有効な窓は直接上書きしない。RBAR → RLAR の順の store では途中で「新しい始点 + 古い終点」の有効な窓が
//   でき、実行中の code や stack にかかると (重なり・XN・RO で) fault する。まとめ書きは 4 region の RLAR を
//   先に 0 にする (region をまたぐ旧・新の重なりも残らない)。1 region の書込みもその region の RLAR を先に 0 にする。
// DSB / ISB は挟まない。PPB への store はプログラム順に効くので、どの瞬間の MPU も store 列の途中の状態のどれかで、
// そのすべてが安全。新しい窓を使い始める前の同期は呼び出し側の DSB + 例外復帰 (mpu_sync)。

#define SHIZUKU_ARMV8M_CLOSE_WINDOWS_ASM(zero)                                                    \
  "str " zero ", [%[mpu], #4]\n\t"                                                                 \
  "str " zero ", [%[mpu], #12]\n\t"                                                                \
  "str " zero ", [%[mpu], #20]\n\t"                                                                \
  "str " zero ", [%[mpu], #28]\n\t"

#define SHIZUKU_ARMV8M_WRITE_WINDOWS_ASM                                                          \
  SHIZUKU_ARMV8M_CLOSE_WINDOWS_ASM("%[zero]")                                                     \
  "stm %[mpu], {r1-r7, r12}\n\t"                                                                  \
  "stm %[shadow]!, {r1-r7, r12, lr}\n\t"                                                          \
  "movs r1, #0\n\t"                                                                               \
  "str r1, [%[shadow]]"

#define SHIZUKU_ARMV8M_RESTORE_WINDOWS_ASM                                                        \
  "movs r2, #0\n\t" SHIZUKU_ARMV8M_CLOSE_WINDOWS_ASM("r2")                                        \
  "ldm %[words]!, {r2, r3, r12}\n\t"                                                              \
  "stm %[mpu]!, {r1, r2, r3, r12}\n\t"                                                            \
  "stm %[shadow]!, {r1, r2, r3, r12}\n\t"                                                         \
  "ldm %[words]!, {r1, r2, r3, r12}\n\t"                                                          \
  "stm %[mpu], {r1, r2, r3, r12}\n\t"                                                             \
  "stm %[shadow]!, {r1, r2, r3, r12}\n\t"                                                         \
  "ldr r1, [%[words]]\n\t"                                                                        \
  "movs r2, #0\n\t"                                                                               \
  "stm %[shadow], {r1, r2}"

#include <cstdint>

namespace shizuku::archs::armv8m_detail {

// 1 region を (rbar, rlar) にする。counted はレジスタへの store 1 回ごとに呼ぶ。
template <class Pair, class Counted>
[[gnu::always_inline]] inline void write_region_pair(Pair &pair, uint32_t rbar, uint32_t rlar,
                                                     Counted counted) {
  if (rlar != 0) {
    pair.rlar = 0;
    counted();
    pair.rbar = rbar;
    counted();
    pair.rlar = rlar;
    counted();
  } else {
    pair.rlar = 0;
    counted();
  }
}

}  // namespace shizuku::archs::armv8m_detail
#endif
