#ifndef SHIZUKU_STACK_BUDGET_HPP
#define SHIZUKU_STACK_BUDGET_HPP

#include <concepts>
#include <cstdint>

// stack の余白の判定。arch が宣言するのは大きさ (例外フレーム、fault の退避、headroom、カーネルの記録) と
// 揃えだけで、足りるかはここの純粋な関数が決める。比較は順序の付いた値どうしの引き算で書き、どの sp でも
// 桁あふれしない。整列、下限や天井を知らないとき (0) の扱いは arch ごとに違うので呼び手に置く。
namespace shizuku {

// 余白の式に要る宣言。欠いた arch は下の関数を使えない (0 で黙って通らないように)。
template <class A>
concept stack_budget_arch = requires {
  { A::EXC_FRAME_MAX_BYTES } -> std::convertible_to<uint32_t>;
  { A::FAULT_CONTEXT_BYTES } -> std::convertible_to<uint32_t>;
  { A::CALL_HEADROOM } -> std::convertible_to<uint32_t>;
};

// 呼び先が少なくとも 1 回はカーネルを呼び返せるために、sp の下に要る量。extra は呼び手ごとの分
// (記録・フレーム・stack 引数)。
template <stack_budget_arch A>
[[gnu::always_inline]] constexpr uintptr_t kernel_reserve_bytes(uintptr_t extra) {
  return extra + A::EXC_FRAME_MAX_BYTES + A::FAULT_CONTEXT_BYTES + A::CALL_HEADROOM;
}

// sp の下に bytes を取っても下限 limit を割らないか (limit == 0 は下限が番地 0)。
[[gnu::always_inline]] constexpr bool stack_has_below(uintptr_t sp, uintptr_t limit, uintptr_t bytes) {
  return sp >= limit && sp - limit >= bytes;
}

// [sp, sp + bytes) が天井 ceiling の内側か。天井を知らない (0) なら断る。
[[gnu::always_inline]] constexpr bool stack_has_above(uintptr_t sp, uintptr_t ceiling, uintptr_t bytes) {
  return ceiling != 0 && sp <= ceiling && ceiling - sp >= bytes;
}

// カーネルが [sp, sp + record_bytes) を書き、同じ stack の sp の下に reserve_below を要するときの判定。
// 下限か天井を知らない stack は断る。
[[gnu::always_inline]] constexpr bool call_record_fits(uintptr_t sp, uintptr_t limit, uintptr_t ceiling,
                                                        uintptr_t record_bytes, uintptr_t reserve_below) {
  return limit != 0 && stack_has_above(sp, ceiling, record_bytes) &&
         stack_has_below(sp, limit, reserve_below);
}

// CALL の入口: 呼び先のフレームと、その戻りの dispatch が積む 1 枚ぶんの両方が limit の上に残るか。
// 1 枚の大きさはヘッダ + 例外フレーム + stack 引数を 8B に揃えたもの。
template <stack_budget_arch A>
  requires requires { { A::HANDLER_STACK_ARG_BYTES } -> std::convertible_to<uint32_t>; }
[[gnu::always_inline]] constexpr bool handler_return_room(uintptr_t sp, uintptr_t limit,
                                                           uintptr_t header_bytes, uintptr_t frame_bytes) {
  const uintptr_t unaligned = header_bytes + frame_bytes + A::HANDLER_STACK_ARG_BYTES;
  const uintptr_t total = (unaligned + 7u) & ~uintptr_t(7);
  return stack_has_below(sp, limit, 2u * total + kernel_reserve_bytes<A>(unaligned));
}

} // namespace shizuku

#endif // SHIZUKU_STACK_BUDGET_HPP
