#ifndef SHIZUKU_ARCH_RISCV_RV32_HPP
#define SHIZUKU_ARCH_RISCV_RV32_HPP

#include <cstddef>
#include <cstdint>
#include "arch/riscv/pmp.hpp"
#include "arch/riscv/rv32_frame.h"
#include "shizuku/concepts/arch.hpp"
#include "shizuku/rv32_abi.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/stack_budget.hpp"
#include "shizuku/stack_window.hpp"
#include "arch/riscv/zero_window.hpp"

// 共通の RV32 trap 経路 (arch/riscv/rv32_trap.S) の入口・戻り口。
// dispatch と failure は chips 側の C++ が定義する (shizuku_rv32_trap_dispatch / shizuku_rv32_return_failed)。
extern "C" {
void shizuku_rv32_return_stub();
[[noreturn]] void shizuku_rv32_first_return(void *frame);
}

namespace shizuku::archs {

// 保護ありの IntMode が宣言する image・行数を取り出す。保護なしの IntMode は何も宣言しなくてよい。
template <class IntMode, bool PROTECTED> struct rv32_object_image {
  struct type {};
  static constexpr type empty{};
  static constexpr size_t rows = 1;
};
template <class IntMode> struct rv32_object_image<IntMode, true> {
  using type = typename IntMode::protection_image;
  static constexpr type empty = IntMode::EMPTY_IMAGE;
  static constexpr size_t rows = IntMode::OBJECT_WINDOW_ROWS;
};

// RV32 の汎用 arch。チップ差は 3 つの型引数だけで決まる。
//   PMP_ENTRIES      : 物理 PMP エントリ数 (チップが決める。未確定のチップはここに値を置かない)
//   PMP_GRANULE_BYTES: PMP 粒度をバイト数で渡す (4 / 128)。仕様の cfg.G (ビット数) ではない
//   IntMode          : 割込み/タイマ/スレッド起動など、チップ・割込み方式に依る処理の policy
//                      (chips 側。このヘッダは chips を include しない)
template <unsigned PMP_ENTRIES, unsigned PMP_GRANULE_BYTES, class IntMode>
class rv32 {
  static_assert(PMP_ENTRIES > 0 && PMP_ENTRIES <= 64,
                "PMP entry count out of the RV32 range");
  static_assert(PMP_GRANULE_BYTES >= 4 && (PMP_GRANULE_BYTES & (PMP_GRANULE_BYTES - 1)) == 0,
                "PMP granule must be a power of two and at least 4 bytes");

public:
  static constexpr unsigned PMP_ENTRY_COUNT = PMP_ENTRIES;
  static constexpr unsigned PMP_GRANULE = PMP_GRANULE_BYTES;
  using pmp_codec_t = ports::riscv::pmp_codec<PMP_GRANULE_BYTES>;
  using interrupt_mode = IntMode;

  // Caller registers retain their old offsets. Full register image supports
  // nested M-mode traps; s0..s11 are mirrored into the V2 context at ECALL.
  struct exception_frame_t {
    uint32_t ra, t0, t1, t2;
    uint32_t a0, a1, a2, a3, a4, a5, a6, a7;
    uint32_t t3, t4, t5, t6, mepc, mstatus, mcause, mtval;
    uint32_t s0, s1, s2, s3, s4, s5, s6, s7, s8, s9, s10, s11;
    uint32_t gp, tp, reserved0, reserved1;
  };
  static_assert(sizeof(exception_frame_t) == RV32_FRAME_BYTES);
  static_assert(offsetof(exception_frame_t, ra) == RV32_F_RA);
  static_assert(offsetof(exception_frame_t, t0) == RV32_F_T0);
  static_assert(offsetof(exception_frame_t, t1) == RV32_F_T1);
  static_assert(offsetof(exception_frame_t, t2) == RV32_F_T2);
  static_assert(offsetof(exception_frame_t, a0) == RV32_F_A0);
  static_assert(offsetof(exception_frame_t, a1) == RV32_F_A1);
  static_assert(offsetof(exception_frame_t, a2) == RV32_F_A2);
  static_assert(offsetof(exception_frame_t, a3) == RV32_F_A3);
  static_assert(offsetof(exception_frame_t, a4) == RV32_F_A4);
  static_assert(offsetof(exception_frame_t, a5) == RV32_F_A5);
  static_assert(offsetof(exception_frame_t, a6) == RV32_F_A6);
  static_assert(offsetof(exception_frame_t, a7) == RV32_F_A7);
  static_assert(offsetof(exception_frame_t, t3) == RV32_F_T3);
  static_assert(offsetof(exception_frame_t, t4) == RV32_F_T4);
  static_assert(offsetof(exception_frame_t, t5) == RV32_F_T5);
  static_assert(offsetof(exception_frame_t, t6) == RV32_F_T6);
  static_assert(offsetof(exception_frame_t, mepc) == RV32_F_MEPC);
  static_assert(offsetof(exception_frame_t, mstatus) == RV32_F_MSTATUS);
  static_assert(offsetof(exception_frame_t, mcause) == RV32_F_MCAUSE);
  static_assert(offsetof(exception_frame_t, mtval) == RV32_F_MTVAL);
  static_assert(offsetof(exception_frame_t, s0) == RV32_F_S0);
  static_assert(offsetof(exception_frame_t, s1) == RV32_F_S1);
  static_assert(offsetof(exception_frame_t, s2) == RV32_F_S2);
  static_assert(offsetof(exception_frame_t, s3) == RV32_F_S3);
  static_assert(offsetof(exception_frame_t, s4) == RV32_F_S4);
  static_assert(offsetof(exception_frame_t, s5) == RV32_F_S5);
  static_assert(offsetof(exception_frame_t, s6) == RV32_F_S6);
  static_assert(offsetof(exception_frame_t, s7) == RV32_F_S7);
  static_assert(offsetof(exception_frame_t, s8) == RV32_F_S8);
  static_assert(offsetof(exception_frame_t, s9) == RV32_F_S9);
  static_assert(offsetof(exception_frame_t, s10) == RV32_F_S10);
  static_assert(offsetof(exception_frame_t, s11) == RV32_F_S11);
  static_assert(offsetof(exception_frame_t, gp) == RV32_F_GP);
  static_assert(offsetof(exception_frame_t, tp) == RV32_F_TP);
  static_assert(offsetof(exception_frame_t, reserved0) == RV32_F_RESERVED0);
  static_assert(offsetof(exception_frame_t, reserved1) == RV32_F_RESERVED1);

  // スレッド文脈 (callee-saved registers: sp, s0..s11)
  struct context_t {
    // 呼出しの記録は user stack 上のヘッダ枠にある (thread.hpp: identity 配列を縮める目印)。
    static constexpr bool CALL_HEADER_ON_STACK = true;
    // in-place call (記録を caller の stack 枠に置く)。thread.hpp の call_in_place_of。ARCH::CALL_IN_PLACE と一致させる。
    static constexpr bool CALL_IN_PLACE = true;
    // thread が U callee 用の stack 窓 (open/extend/zero) を持つか。C6 U-mode 構成だけ true。
    // (PMP が無い M-only 構成では窓は意味を持たない。)
    static constexpr bool HAS_STACK_WINDOW = IntMode::HAS_STACK_WINDOW;
    exception_frame_t *sp = nullptr;
    uintptr_t s0 = 0, s1 = 0, s2 = 0, s3 = 0;
    uintptr_t s4 = 0, s5 = 0, s6 = 0, s7 = 0;
    uintptr_t s8 = 0, s9 = 0, s10 = 0, s11 = 0;
    uintptr_t stack_limit = 0;
    bool privileged = true;
    uintptr_t region_base = 0;
    uintptr_t region_limit = 0;
  };

  using method_t = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                 uintptr_t);

  struct syscall_result {
    uintptr_t error;
    uintptr_t value;
  };

  // 以下の policy 値は IntMode (チップ・割込み方式側) から受ける。generic は値を持たない。
  static constexpr uint32_t CALL_HEADROOM = IntMode::CALL_HEADROOM;
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = sizeof(exception_frame_t);
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 0;

  static uintptr_t u_stack_pointer(const exception_frame_t &f) {
    if constexpr (sizeof(uintptr_t) > 4) {
      uint64_t val = static_cast<uint64_t>(f.reserved0) | (static_cast<uint64_t>(f.reserved1) << 32);
      return static_cast<uintptr_t>(val);
    } else {
      return f.reserved0;
    }
  }

  static void set_u_stack_pointer(exception_frame_t &f, uintptr_t sp) {
    f.reserved0 = static_cast<uint32_t>(sp);
    if constexpr (sizeof(uintptr_t) > 4) {
      f.reserved1 = static_cast<uint32_t>(static_cast<uint64_t>(sp) >> 32);
    }
  }
  static constexpr uint32_t FAULT_CONTEXT_BYTES = sizeof(context_t);
  static constexpr bool HAS_CYCLE_COUNTER = IntMode::HAS_CYCLE_COUNTER;
  static constexpr bool IS_ARMV8M = false;
  // 調整 API は port (board) が定義する。
  static constexpr bool HAS_KERNEL_SERVICE_PORT = false;
  static constexpr bool HAS_RESUME_SCRUB = false;
  static constexpr bool HAS_CFSR_FAULT_STATUS = false;
  // 内部の調整 SVC を持たない。
  static constexpr bool at_service_gate(const exception_frame_t &) { return false; }
  static constexpr uint32_t TIMER_MAX_CYCLES = IntMode::TIMER_MAX_CYCLES;
  static constexpr uint32_t TIMER_MIN_CYCLES = IntMode::TIMER_MIN_CYCLES;

  static uint32_t exc_frame_bytes(const context_t &) {
    return static_cast<uint32_t>(sizeof(exception_frame_t));
  }

  static uintptr_t psp_after_return(const context_t &context) {
    return reinterpret_cast<uintptr_t>(context.sp) + sizeof(exception_frame_t);
  }

  static void normalize_frame(exception_frame_t &) {
    // RV32 ではハードウェアによる SP の奇数ワード自動調整等は存在しない
  }

  // syscall ABI: a0..a4 = frame.a0..frame.a4 (source/kernel/dispatch.cpp:209, 218-239 と整合)
  static uintptr_t arg(const exception_frame_t &frame, unsigned index) {
    switch (index) {
    case 0: return frame.a0;
    case 1: return frame.a1;
    case 2: return frame.a2;
    case 3: return frame.a3;
    case 4: return frame.a4;
    case 5: return frame.a5;
    case 6: return frame.a6;
    case 7: return frame.a7;
    default: return 0;
    }
  }

  static void set_args(exception_frame_t &frame, const uintptr_t *args) {
    frame.a0 = args[0];
    frame.a1 = args[1];
    frame.a2 = args[2];
    frame.a3 = args[3];
    // a4 以降は書かない: レジスタは全部 caller からの入力として素通しする (callee は宣言した
    // 引数以外を信用しない)。5 引数目 (a4) が要る呼び先は set_handler_args が書く。
  }

  [[gnu::always_inline]] static inline void set_method_argument(exception_frame_t &frame,
                                                                uintptr_t argument) {
    frame.a0 = argument;
  }

  [[gnu::always_inline]] static inline void move_descriptor_arguments(exception_frame_t &frame) {
    frame.a0 = frame.a2;
    frame.a1 = frame.a3;
    frame.a2 = frame.a4;
    frame.a3 = frame.a5;
    frame.a4 = frame.a6;
    frame.a5 = frame.a7;
  }

  static void set_args_6(exception_frame_t &frame, const uintptr_t *args) {
    frame.a0 = args[0];
    frame.a1 = args[1];
    frame.a2 = args[2];
    frame.a3 = args[3];
    frame.a4 = args[4];
    frame.a5 = args[5];
  }

  // RV32's fifth AAPCS argument is a4, which is already in the saved trap frame.
  static void set_handler_args(exception_frame_t &frame,
                               const uintptr_t *args, uintptr_t) {
    set_args(frame, args);
    frame.a4 = args[4];
  }

  static void set_result(exception_frame_t &frame, uintptr_t error,
                         uintptr_t value) {
    // A replacement two-word reply must revoke a prior clock reply's a2
    // authority. Keep the scrub policy even when replacing after a switch.
    if (frame.mcause == RV32_TAG_TIME) frame.mcause = RV32_TAG_ECALL_SCRUB;
    else if (frame.mcause == RV32_TAG_U_TIME) frame.mcause = RV32_TAG_U_SCRUB;
    frame.a0 = error;
    frame.a1 = value;
  }

  static void set_time_result(exception_frame_t &frame, shizuku::object_error error, uint64_t value) {
    set_result(frame, (uintptr_t)error, uint32_t(value));
    frame.a2 = uint32_t(value >> 32);
    // These exits scrub every other scratch register, including after a switch.
    frame.mcause = (frame.mstatus & RV32_MSTATUS_MPP) == 0
                       ? RV32_TAG_U_TIME : RV32_TAG_TIME;
  }
  static void set_entry(exception_frame_t &frame, uintptr_t pc, uintptr_t lr) {
    frame.mepc = pc;
    frame.ra = lr;
    // 呼び先の入口: 戻りの出口は引数 (a0-a7) と ra だけを入れ、ほかは消さず素通しする
    // (s*/gp/tp は caller の値)。
    frame.mcause = RV32_TAG_ENTRY;
  }

  static uintptr_t return_stub() {
    return reinterpret_cast<uintptr_t>(&shizuku_rv32_return_stub);
  }

  // ---- 呼出しの記録 (design notes §5b、2026-10-22 ABI) ----------------------------
  // 全ての ecall (CALL_METHOD / descriptor call / kobj への dispatch) は caller の trap フレームを
  // コピーせず、そのまま呼び先の入口フレームにする。呼び先の SP は caller の ecall 時点の SP と
  // 同じ。caller を再開するのに要る最小限は、caller stub が ecall の前に空けた枠
  // [sp, sp + 32) (callee のスタックより上 = callee の窓の外) にカーネルが書く。
  // カーネルが持つのは先頭ヘッダへのポインタ (call_stack.top) と深さだけ。
  // 戻りでは caller の SP の直下に再開フレームを作る (a0/a1 以外は素通し。巻き戻しのときだけ消す)。
  static constexpr bool CALL_IN_PLACE = true;
  // 記録は caller の stack 枠にあり、U callee の窓と重なり得るので、戻りで鎖・深さ・call_count を照合する。
  static constexpr bool CALL_RECORDS_OUT_OF_CALLEE_REACH = false;
  static constexpr bool CALL_RECORD_HOLDS_RESUME_IMAGE = false;
  struct call_header_t {
    uintptr_t prev;            // 一つ外側のヘッダのアドレス (0 = 最外)
    uintptr_t pc;              // caller の再開 pc (ecall の次の命令)
    uint32_t caller_object;    // この段を積む前の caller_object / generation (call の段が戻すもの)
    uint32_t caller_generation;
    uintptr_t region_base;     // caller の軸 B の窓
    uintptr_t region_limit;
    uint16_t unwind_floor;     // 書かない (台帳 thread.ledger が持つ。ここの値は不定)
    uint8_t via;               // 書かない (同上)
    uint8_t privileged;        // caller の特権
    uint32_t reserved;         // 書かない (枠の大きさを 32B に保つ詰め物)
  };
  // 実機 (32bit) では枠にちょうど収まること。host 試験 (64bit) は uintptr_t が太いので検査しない。
  static_assert(sizeof(uintptr_t) != 4 || sizeof(call_header_t) == RV32_CALL_HEADER_BYTES);
  static_assert(RV32_CALL_HEADER_BYTES == rv32_abi::CALL_HEADER_BYTES);

  template <class Header, class Frame>
  [[gnu::always_inline]] static inline void set_call_header_extra(Header &header, const Frame &frame) {
    if constexpr (requires { header.reserved; frame.reserved0; }) {
      header.reserved = frame.reserved0;
    }
  }

  // ecall した caller の枠。M caller は trap frame の直上、U caller は trap entry が
  // RESERVED0 に保存した元の U SP (ABI wrapper が32B header分を空けた場所) に置く。
  // U trap frame は kernel stack 上なので、context.sp + frame size を使ってはならない。
  static call_header_t *call_header_slot(const context_t &context) {
#if defined(SHIZUKU_C6_UMODE)
    const uintptr_t header = context.privileged
        ? reinterpret_cast<uintptr_t>(context.sp) + sizeof(exception_frame_t)
        : u_stack_pointer(*context.sp);
#else
    const uintptr_t header = reinterpret_cast<uintptr_t>(context.sp) + sizeof(exception_frame_t);
#endif
    return reinterpret_cast<call_header_t *>(header);
  }

  // 枠の下端 = caller の ecall 時点の SP。
  static uintptr_t call_window_top(const call_header_t *header) {
    return reinterpret_cast<uintptr_t>(header);
  }

  // 呼び先の入口に要る余白: 返りの trap フレーム 1 枚ぶんに加え、呼び先がもう 1 回カーネルを
  // 呼び返せること (トランポリン 1 枚 + fault 入口の退避 + ハンドラ連鎖)。
  static bool call_header_has_room_in_user_stack(const context_t &context,
                                                   uintptr_t stack_base,
                                                   uintptr_t stack_limit) {
    if (context.privileged || stack_base == 0 || stack_limit <= stack_base) return false;
    const uintptr_t sp = u_stack_pointer(*context.sp);
    // 下限 stack_base と天井 stack_limit。base は 0 でないことを上で確かめた。
    return (sp & 0xFu) == 0u &&
           call_record_fits(sp, stack_base, stack_limit, RV32_CALL_HEADER_BYTES,
                            kernel_reserve_bytes<rv32>(2u * sizeof(exception_frame_t)));
  }

  static bool call_header_has_room(const context_t &context, uint32_t caller_object) {
    if constexpr (HAS_OBJECT_PROTECTION) {
      if (!context.privileged) {
        uintptr_t user_base = 0, user_limit = 0;
        if (!IntMode::user_stack_bounds(caller_object, user_base, user_limit)) return false;
        return call_header_has_room_in_user_stack(context, user_base, user_limit);
      }
    } else {
      (void)caller_object;
    }
    const uintptr_t limit = stack_limit(context);
    if (limit == 0) return true;
    const uintptr_t sp = reinterpret_cast<uintptr_t>(context.sp) + sizeof(exception_frame_t);
    return stack_has_below(sp, limit, kernel_reserve_bytes<rv32>(2u * sizeof(exception_frame_t)));
  }

  // 戻り: ヘッダの枠の直下に caller の再開フレームを作る。a0/a1 (戻り値) は呼び出し側が set_result で
  // 書く。出口が読むのは mepc / mstatus / a0 / a1 だけなので、フレームの残り (144B) は書かない
  // (旧: 全体を 0 で埋めていた)。呼び先が返ってきたときの trap フレームと重なることがある
  // (返りの SP が caller の SP のすぐ下のとき) ので、呼び出し側は戻り値などを先に読んでおくこと。
  // ヘッダ自身はフレームの上にあり、重ならない。
  //   scrub = false : 目印 RV32_TAG_ECALL (素通し)。callee が自分で戻った普通の戻り (1 段)。
  //   scrub = true  : 目印 RV32_TAG_ECALL_SCRUB。callee が自分の意思で戻らない巻き戻し (多段の
  //                   EXIT_METHOD / RETURN、FORWARD_CHILD_EXIT)。出口 (rv32_trap.S の
  //                   .Lrv32_exit_scrub) が ra・t*・a2–a7・s* をレジスタ上で 0 にする。
  [[gnu::always_inline]] static exception_frame_t *call_resume(context_t &context,
                                                                const call_header_t *header,
                                                                bool scrub) {
    auto *frame = call_resume_at(context, header->pc, reinterpret_cast<uintptr_t>(header),
                          header->privileged != 0, header->region_base, header->region_limit,
                          scrub);
    frame->reserved0 = header->reserved;
    frame->reserved1 = 0;
#if defined(SHIZUKU_C6_UMODE)
    if (!context.privileged) {
      set_unprivileged_resume_metadata(*frame, header->reserved, IntMode::kstack_top(), scrub);
      IntMode::switch_object_pmp(header->caller_object);
    }
#endif
    return frame;
  }

  // Metadata for a U-mode resume is rebuilt from protected ledger values. The caller SP
  // is ret_sp, and the trusted stack cursor is supplied by the active C6 trap path.
  static void set_unprivileged_resume_metadata(exception_frame_t &frame, uintptr_t caller_sp,
                                               uintptr_t trusted_stack_cursor, bool scrub) {
    frame.reserved0 = static_cast<uint32_t>(caller_sp);
    frame.reserved1 = static_cast<uint32_t>(trusted_stack_cursor);
    frame.mcause = scrub ? RV32_TAG_U_SCRUB : RV32_TAG_U_ECALL;
    frame.mstatus &= ~RV32_MSTATUS_MPP; // U-mode MPP = 0
  }

  static uintptr_t trusted_stack_top() {
    if constexpr (HAS_OBJECT_PROTECTION)
      return IntMode::kstack_top();
    return 0;
  }

  static constexpr bool HAS_OBJECT_PROTECTION = IntMode::HAS_OBJECT_PROTECTION;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES =
      HAS_OBJECT_PROTECTION ? PMP_GRANULE_BYTES : 0u;
  static constexpr bool HAS_OBJECT_CODE_RANGE = IntMode::HAS_OBJECT_CODE_RANGE;
  static constexpr bool HAS_OBJECT_USER_ENTRY = IntMode::HAS_OBJECT_USER_ENTRY;
  // object ごとの範囲の表 (共通側)。レジスタ値の型と書き方は IntMode (chip) が持つ。
  using object_image = rv32_object_image<IntMode, IntMode::HAS_OBJECT_PROTECTION>;
  using protection_image = typename object_image::type;
  static constexpr protection_image EMPTY_IMAGE = object_image::empty;
  using bounds_table = object_bounds_table<rv32, object_image::rows, 1>;
  static constexpr void (*DEFAULT_USER_ENTRY)() = nullptr;  // 入口は登録が必須
  // MMIO を許すかは属性 (BOUNDS_DEVICE_ACCESS) だけで決める。番地で断るものは無い。
  static constexpr bool mmio_permitted(const address_range &) { return true; }
  template <class Mode = IntMode>
  static bool encode_object_image(const object_bounds &value, typename Mode::protection_image &image) {
    return Mode::encode_object_image(value, image);
  }
  template <class Mode = IntMode>
  [[gnu::always_inline]] static inline void write_object_image(const typename Mode::protection_image &image,
                                                               uint32_t) {
    Mode::write_object_image(image);
  }
  // 非特権へ戻るフレームの特権 (MPP) と掃除の種別を台帳から作り直す (set_unprivileged_resume_metadata)。
  // PMP の有無に依らず、この frame 形式を使う限り必要。
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = true;
  static constexpr grant_access GRANT_ACCESS = IntMode::GRANT_ACCESS;
  static constexpr bool GRANT_ROUNDS_OUTWARD = IntMode::GRANT_ROUNDS_OUTWARD;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = false;
  static constexpr bool OBJECT_WINDOW_AT_RESUME = false;
  static constexpr bool HAS_STACK_WINDOW = context_t::HAS_STACK_WINDOW;
  static constexpr bool STACK_WINDOW_FIXED_BOTTOM = false;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = IntMode::RESTRICT_UNPRIVILEGED_CREATE;
  static constexpr bool CHECKS_USER_POINTERS = false;
  static constexpr bool HAS_SUPERVISOR_PROBE_ADDRESS = false;
  template <class Frame>
  [[gnu::always_inline]] static inline void set_entry_for_object(Frame &frame, uintptr_t pc,
                                                                 uint32_t) {
    set_entry(frame, pc, return_stub());
  }
  // 共通コードが arch を問わず呼べる窓の口。RISC-V の窓は chip 側 (PMP) が持つので、
  // thread に前計算する stack 窓は無く、非特権オブジェクトの数にも上限を課さない。
  struct stack_window {
    uint32_t rbar = 0;
    uint32_t rlar = 0;
  };
  static constexpr stack_window encode_stack_window(uintptr_t, uintptr_t) { return {}; }
  static constexpr uintptr_t kMaxObjectWindows = UINTPTR_MAX;
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 8;  // 追加の揃えは要らない

  // 窓 [lo, hi) のゼロ化 (戻りのたびに通る hot path)。32B 単位に展開した sw zero
  // (arch/riscv/zero_window.hpp の zero_window_unrolled32)。旧は volatile 1 語ずつの sw/addi/bltu
  // (取る分岐が 1 語ごと)。
  [[gnu::always_inline]] static inline void zero_stack_window(shizuku::stack_window win) noexcept {
    shizuku::zero_window_unrolled32(win);
  }

  static void switch_caller_protection(uint32_t caller_object) {
    if constexpr (HAS_OBJECT_PROTECTION) {
      IntMode::switch_object_pmp(caller_object);
    } else {
      (void)caller_object;
    }
  }

  // 呼出しの記録は caller の枠 [ret_sp + CALL_RECORD_OFFSET, +32) に置く。
  // 枠は呼び手 stub が ecall 前に 32B 下げて空ける (ret_sp = その時点の SP)。callee の窓の上端は ret_sp & ~15 なので
  // 記録は窓の外にある。
  static constexpr uintptr_t CALL_RECORD_OFFSET = 0;
  static constexpr uintptr_t CALL_RECORD_BYTES = 32;
  static constexpr uintptr_t record_return_sp(uintptr_t record) { return record - CALL_RECORD_OFFSET; }
  // 記録を書く前の検査 1 本 (return_sp で評価する版)。U caller は thread の stack 範囲の内側・整列・
  // 入口の余白の検査。M caller は call_header_has_room と同じ式を return_sp で評価する。
  // always_inline: 外に出ると CALL の経路に呼び出しが 1 つ増える。
  [[gnu::always_inline]] static bool call_record_room_at(const context_t &context, uintptr_t return_sp) {
    constexpr uintptr_t kRequired = kernel_reserve_bytes<rv32>(2u * sizeof(exception_frame_t));
    if constexpr (HAS_OBJECT_PROTECTION) {
      if (!context.privileged) {
        uintptr_t base = 0, limit = 0;
        if (!IntMode::thread_stack_bounds(base, limit)) return false;
        // call_record_fits に載せ替えていない: 下限・天井が 0 かの比較が増え、CALL の経路が伸びる。
        return (return_sp & 0xFu) == 0u && return_sp >= base && return_sp <= limit &&
               CALL_RECORD_BYTES <= limit - return_sp && return_sp - base >= kRequired;
      }
    }
    const uintptr_t limit = stack_limit(context);
    if (limit == 0) return true;
    return stack_has_below(return_sp, limit, kRequired);
  }

  // caller の ecall 時点の SP (= 再開フレームの上端。ヘッダ枠方式ではヘッダ枠のアドレスと同じ)。
#if defined(__riscv)
  // 割り込みの禁止 (mstatus.MIE)。task と割り込みの源の表を書く区間で使う。
  [[gnu::always_inline]] static inline uint32_t irq_save() {
    uint32_t previous;
    asm volatile("csrrci %0, mstatus, 8" : "=r"(previous)::"memory");
    return previous;
  }
  [[gnu::always_inline]] static inline void irq_restore(uint32_t previous) {
    if ((previous & 8u) != 0)
      asm volatile("csrsi mstatus, 8" ::: "memory");
  }
#endif

  static uintptr_t call_return_sp(const context_t &context) {
#if defined(SHIZUKU_C6_UMODE)
    if (!context.privileged) return u_stack_pointer(*context.sp);
#endif
    return reinterpret_cast<uintptr_t>(context.sp) + sizeof(exception_frame_t);
  }

  // 再開フレームを sp の直下に作って context を caller の状態へ戻す。戻り先の値 (pc・sp・特権・窓) は
  // 呼び出し側が権威のある所 (caller の stack 上の記録と、特権の表。STACK 方式) から読んで渡す。
  [[gnu::always_inline]] static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
                                                                  uintptr_t sp, bool privileged,
                                                                  uintptr_t region_base,
                                                                  uintptr_t region_limit,
                                                                  bool scrub) {
    auto *frame = reinterpret_cast<exception_frame_t *>(sp - sizeof(exception_frame_t));
    frame->mepc = pc;
    frame->mstatus = 0; // 呼び出し側が特権・MPIE を足す
    frame->mcause = scrub ? RV32_TAG_ECALL_SCRUB : RV32_TAG_ECALL;
    // M return needs the saved caller SP for the handler-stack switch. A U resume
    // replaces these fields below with the ledger's U SP and trusted stack cursor.
    frame->reserved0 = static_cast<uint32_t>(sp);
    frame->reserved1 = 0;
    context.sp = frame;
    context.privileged = privileged;
    context.region_base = region_base;
    context.region_limit = region_limit;
    return frame;
  }

  // 別のスレッドへ切り替わったあとの再開: 切り替わり先が ECALL で止まっていた (目印 RV32_TAG_ECALL)
  // なら、出口でレジスタを消す目印 (RV32_TAG_ECALL_SCRUB) に替える。素通しの出口のままだと、切り替わる
  // 前のスレッドの値 (s*・t*・a2–a7・ra) がそのスレッドに見えてしまう。それ以外の目印は変えない
  // (全レジスタを復元して戻るフレームは自分の値、入口 ENTRY は同じ trap の中で切り替わらない)。
  static void scrub_on_switch(context_t &resumed) {
    exception_frame_t *frame = resumed.sp;
    if (frame->mcause == RV32_TAG_ECALL)
      frame->mcause = RV32_TAG_ECALL_SCRUB;
#if defined(SHIZUKU_C6_UMODE)
    else if (frame->mcause == RV32_TAG_U_ECALL)
      frame->mcause = RV32_TAG_U_SCRUB;
#endif
  }

  // ---- ABI converter, callee 側 (shizuku/method_entry.hpp, shizuku/rv32_abi.hpp) ----
  // F の入口 stub (gp を自分の __global_pointer$ にしてから本体へ tail jump する)。
  template <auto F> static void (*method_stub())() {
#if defined(__riscv)
    return &rv32_abi::method_stub_body<F>;
#else
    return reinterpret_cast<void (*)()>(F); // host 試験: stub を作れない
#endif
  }
  // trap 深さの問い合わせは IntMode に委ねる。ECALL は割込みではない。
  static bool in_interrupt() { return IntMode::in_interrupt(); }

  [[gnu::always_inline]] static inline uintptr_t frame_pc(const exception_frame_t &frame) {
    return frame.mepc;
  }
  static uintptr_t frame_lr(const exception_frame_t &frame) {
    return frame.ra;
  }

  // 特権の判定は IntMode に委ねる (trap 内の保存 MPP など)。
  static bool current_priv() { return IntMode::current_priv(); }

  [[gnu::always_inline]] static inline bool context_privileged(const context_t &context) {
    return context.privileged;
  }

  static void set_priv(context_t &context, bool privileged) {
    context.privileged = privileged;
  }

  // ECALL handlers run in M-mode; preserve the trapped caller privilege from MPP.
  static void set_context_privilege_from_frame(context_t &context,
                                               const exception_frame_t &frame) {
    context.privileged = (frame.mstatus & RV32_MSTATUS_MPP) == RV32_MSTATUS_MPP;
  }

  static void stack_limit_set(context_t &context, uintptr_t limit) {
    context.stack_limit = limit;
  }

  [[gnu::always_inline]] static uintptr_t stack_limit(const context_t &context) {
#if defined(SHIZUKU_C6_UMODE)
    if (IntMode::is_kstack_address(reinterpret_cast<uintptr_t>(context.sp))) {
      return IntMode::kstack_limit();
    }
#endif
    return context.stack_limit;
  }
  // CALL 時に、戻りの dispatch が積む 1 枚ぶんの余白が残るか (dispatch.cpp の
  // do_call)。RV32 はハード検出が無くソフト検査のみなので、戻りの余白を CALL 時に
  // 先取りしないと、最深で return が NO_STACK に断られ止まる。
  // 式は call_frame_push と同じ構成要素 (ヘッダ・実フレーム・余白) から出す。
  static bool call_entry_has_return_room(const context_t &context,
                                         uint32_t header_bytes) {
    const uintptr_t limit = stack_limit(context);
    if (limit == 0)
      return true;
    const uintptr_t frame_bytes = exc_frame_bytes(context);
    return handler_return_room<rv32>(reinterpret_cast<uintptr_t>(context.sp), limit, header_bytes, frame_bytes);
  }

  static void set_region_window(context_t &context, uintptr_t base,
                                uintptr_t limit) {
    context.region_base = base;
    context.region_limit = limit;
  }

  template <class Frame>
  static void switch_callee_protection(context_t &context, Frame &frame, uint32_t callee_id, bool privileged) {
#if defined(SHIZUKU_C6_UMODE)
    if (!privileged) {
      IntMode::enter_u_object(context, frame, callee_id);
    }
#else
    (void)context;
    (void)frame;
    (void)callee_id;
    (void)privileged;
#endif
  }

#if defined(SHIZUKU_C6_UMODE)
  static void record_u_mode_ecall_diag(const exception_frame_t &frame,
                                       volatile uint32_t *u_ecall_diag,
                                       volatile uint32_t *u_mode_diag,
                                       uintptr_t *event_latch = nullptr) {
    if ((frame.mstatus & RV32_MSTATUS_MPP) != RV32_MSTATUS_MPP) {
      if (event_latch != nullptr) {
        const uintptr_t event_id = reinterpret_cast<uintptr_t>(&frame);
        if (*event_latch == event_id) {
          return;
        }
        *event_latch = event_id;
      }
      if (u_ecall_diag != nullptr) {
        if (u_ecall_diag[0] == 0u) {
          u_ecall_diag[0] = (frame.mcause == RV32_TAG_U_ECALL) ? 8u : frame.mcause;
          u_ecall_diag[1] = frame.mepc;
          u_ecall_diag[2] = frame.mtval;
        }
      }
      if (u_mode_diag != nullptr) {
        u_mode_diag[2] = u_mode_diag[2] + 1;
      }
    }
  }
#endif

  // RV32 A 拡張 (LR.W / SC.W) によるアトミック操作
  static bool cas32(volatile uint32_t *address, uint32_t expected,
                    uint32_t desired) {
    return __atomic_compare_exchange_n((uint32_t *)address, &expected, desired,
                                       false, __ATOMIC_ACQUIRE,
                                       __ATOMIC_RELAXED);
  }

  static void store_release32(volatile uint32_t *address, uint32_t value) {
    __atomic_store_n((uint32_t *)address, value, __ATOMIC_RELEASE);
  }

  // 貸与窓の番地と長さ (base, limit) は丸めて張るので、どの値も受け付ける。
  // always_inline: 呼ぶ側の条件を -Og でも呼出しにしない。
  [[gnu::always_inline]] static constexpr bool region_range_representable(uintptr_t, uintptr_t) {
    return true;
  }
  static uint32_t load_acquire32(volatile uint32_t *address) {
    return __atomic_load_n((uint32_t *)address, __ATOMIC_ACQUIRE);
  }

#if defined(__riscv)
  // caller 側 ABI converter (shizuku/rv32_abi.hpp): カーネルは sp / pc / a0 / a1 以外を
  // 保証しない。callee-saved・ra・gp・tp の退避と復元は ecall の中 (クラバー + 明示退避)。
  [[gnu::always_inline]] static rv32_abi::time_result get_time_us() {
    return rv32_abi::ecall<true>((uintptr_t)shizuku::object_api::GET_TIME_US, 0, 0, 0, 0);
  }
  [[gnu::always_inline]] static syscall_result syscall(uintptr_t number, uintptr_t a1 = 0,
                                uintptr_t a2 = 0, uintptr_t a3 = 0,
                                uintptr_t a4 = 0) {
    const auto result = rv32_abi::ecall(number, a1, a2, a3, a4);
    return {result.error, result.value};
  }

  [[gnu::always_inline]] static syscall_result syscall(uintptr_t number, uintptr_t a1,
                                uintptr_t a2, uintptr_t a3,
                                uintptr_t a4, uintptr_t a5,
                                uintptr_t a6, uintptr_t a7) {
    const auto result = rv32_abi::ecall(number, a1, a2, a3, a4, a5, a6, a7);
    return {result.error, result.value};
  }
#else
  // 非-RISC-V 環境でのホスト呼出しを成功に見せる no-op は禁止。未対応時リンク不能とする。
  static rv32_abi::time_result get_time_us();
  static syscall_result syscall(uintptr_t number, uintptr_t a1 = 0,
                                uintptr_t a2 = 0, uintptr_t a3 = 0,
                                uintptr_t a4 = 0);
  static syscall_result syscall(uintptr_t number, uintptr_t a1,
                                uintptr_t a2, uintptr_t a3,
                                uintptr_t a4, uintptr_t a5,
                                uintptr_t a6, uintptr_t a7);
#endif

  static void prepare_thread_entry(context_t &context, uintptr_t stack_top,
                                   uintptr_t entry_pc, uintptr_t return_pc,
                                   uintptr_t argument) {
    auto *frame = reinterpret_cast<exception_frame_t *>(
        (stack_top & ~static_cast<uintptr_t>(15)) - sizeof(exception_frame_t));
    *frame = {};
#if defined(__riscv)
    // New RV32 contexts retain the kernel's global-pointer/TLS ABI.
    asm volatile("mv %0, gp\n mv %1, tp" : "=r"(frame->gp), "=r"(frame->tp));
#endif
    frame->ra = return_pc;
    frame->mepc = entry_pc;
    frame->a0 = argument;
    frame->a1 = frame->a2 = frame->a3 = frame->a4 = 0;
    frame->mstatus = context.privileged ? RV32_MSTATUS_MPP : 0;
    // MPIE stays clear until the interrupt matrix and timer are owned.
    frame->reserved0 = static_cast<uint32_t>(stack_top & ~static_cast<uintptr_t>(15));
    frame->reserved1 = 0;
    context.sp = frame;
  }

  // タイマ・割込み方式の処理は IntMode (チップ側) に委ねる。
  static void timer_oneshot(uint32_t cycles) { IntMode::timer_oneshot(cycles); }
  static void timer_cancel() { IntMode::timer_cancel(); }
  static uint32_t timer_remaining(bool &wrapped) {
    return IntMode::timer_remaining(wrapped);
  }
  static void pend_context_switch() { IntMode::pend_context_switch(); }

  // サイクルカウンタの制御・読取りは IntMode (チップ側) に委ねる。
  static bool cycle_counter_enable() { return IntMode::cycle_counter_enable(); }
  static uint32_t cycle_counter_read() { return IntMode::cycle_counter_read(); }

  // デバッグおよびフォールト状態は IntMode に委ねる
  static uint32_t debug_reason_take() { return IntMode::debug_reason_take(); }
  static void debug_step(bool on) { IntMode::debug_step(on); }
  static bool faulted_in_thread_mode(const context_t &context) {
    return IntMode::faulted_in_thread_mode(context);
  }
  static uint32_t fault_status() { return IntMode::fault_status(); }
  static uintptr_t fault_address() { return IntMode::fault_address(); }
  static void fault_status_clear() { IntMode::fault_status_clear(); }

  [[noreturn]] static void enter_thread_mode(uintptr_t stack_top,
                                             uintptr_t stack_limit,
                                             void (*entry)()) {
    IntMode::enter_thread_mode(stack_top, stack_limit, entry);
  }
};

} // namespace shizuku::archs

#endif // SHIZUKU_ARCH_RISCV_RV32_HPP
