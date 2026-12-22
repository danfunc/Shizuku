#ifndef SHIZUKU_ARCHS_ARMV8M_HPP
#define SHIZUKU_ARCHS_ARMV8M_HPP
#include <cstddef>
#include <cstdint>
#include "shizuku/object_api.hpp"
#include "arch/ppb.hpp"
#include "shizuku/concepts/arch.hpp"
#include "shizuku/kernel_abi.hpp"
#include "shizuku/hot.hpp"
#include "shizuku/freestanding_mem.hpp"
#include "shizuku/armv8m_abi.hpp"
#include "shizuku/core_num.hpp"
#include "shizuku/svc_inline_cnt.hpp"
#include "shizuku/object_bounds.hpp"
#include "shizuku/stack_budget.hpp"

// ARMv8-M mainline (Cortex-M33 / RP2350) の arch バックエンド。
// 文脈退避・復帰・戻り口・スレッドモード移行の実体は armv8m_ctx.S。
// レイアウトと退避規約は旧参照実装 (svc_asm_handler.S / kernel.hpp context_t) の
// 実機検証済みの形をそのまま移植した。

extern "C" {
// armv8m_ctx.S の例外入口。board 層がベクタへ登録する。
void shizuku_armv8m_svc_entry();
void shizuku_armv8m_svc_handler();
void shizuku_armv8m_call_entry();
void shizuku_armv8m_pendsv_entry();
// タイマ例外の入口。文脈は触らないので普通の C 関数でよい (切替を起票するだけ)。
void shizuku_armv8m_systick_entry();
// object 窓の表を書き換えた側が、全コアへの反映を待つ (board が定義する。thread mode・割込み可)。
void shizuku_armv8m_object_image_quiesce();
// doorbell のハンドラから、このコアで走っている activation の貸与窓を書き直す (kernel 側が定義する)。
void shizuku_armv8m_refresh_grant_window();
// フォールト入口 (退避 → 判断 → 復帰。普通の例外と同じ経路)。
void shizuku_armv8m_fault_entry();
struct shizuku_armv8m_context;
void shizuku_fault_dispatch(shizuku_armv8m_context *context);
// 呼び先が普通に return したときの戻り口 (RETURN プリミティブを 1 段ぶん発行)。
void shizuku_armv8m_return_stub();
// call_entry / return_stub / float / double と失敗口 literal を収めた、位置独立の連続領域
// (armv8m_ctx.S)。SRAM へコピーするとオブジェクト専用の stub になる。
extern const unsigned char shizuku_armv8m_stub_image_begin[];
extern const unsigned char shizuku_armv8m_stub_image_end[];
// スレッドスタック (PSP) へ移って entry を呼ぶ。戻らない。
void shizuku_armv8m_debugmon_entry();
[[noreturn]] void shizuku_armv8m_enter_thread_mode(uintptr_t stack_top,
                                                   uintptr_t stack_limit,
                                                   void (*entry)());
// asm から呼ばれるフック。実体は modules/pico_sdk_support/rp2350/arch_glue.cpp。
struct shizuku_armv8m_context;
shizuku_armv8m_context *shizuku_current_context();
void shizuku_svc_dispatch(shizuku_armv8m_context *context);
void shizuku_pendsv_dispatch(shizuku_armv8m_context *context);
}

extern "C" char shizuku_v2_service_resume;

namespace shizuku {
namespace archs {

// MpuRegionCount: PMSAv8 の region 数 (RP2350 は 8)。
// PrioBits: NVIC に実装された優先度 bit 数 (RP2350 は 4)。値は chips/ 側が渡す。
template <unsigned MpuRegionCount, unsigned PrioBits> class armv8m {
public:
  static constexpr unsigned MPU_REGION_COUNT = MpuRegionCount;
  static constexpr unsigned NVIC_PRIORITY_BITS = PrioBits;
  struct exception_frame_t {
    uint32_t r0, r1, r2, r3, r12, lr, pc, xPSR;
  };
  // CONTROL レジスタのキャッシュ値 (bit1=SPSEL=1 固定: スレッドは常に PSP、
  // bit0=nPRIV)。bit2(FPCA) はハードウェア管理なので、CTX_RESTORE は MRS で読んだ
  // 現在値の bit0 だけをこの値で置き換える read-modify-write を行う。
  static constexpr uint32_t CONTROL_PRIV_PSP = 0b10;   // nPRIV=0 (特権)
  static constexpr uint32_t CONTROL_UNPRIV_PSP = 0b11; // nPRIV=1 (非特権)
  // 呼び出しフレームを積むときスタック下限の手前に残す余白のうち、
  // **ISA では決まらない分** = カーネルオブジェクトのハンドラ連鎖が使う C フレーム。
  // ★これは「なんとなくの安全マージン」ではない。**呼び先が最低 1 回はカーネルを
  //   呼び返せる**ことを保証する量でなければならない — 呼び先は戻るためにも
  //   syscall を撃つので、ここが足りないと「戻ることすらできない」状態が作れて
  //   しまう。足りないと PSPLIM の UsageFault が先に出て無言で死ぬ。
  // ★★2026-09-05: 退避域 (ヘッダ + 例外フレーム) のぶんは**ここに書かない**。
  //   カーネル側が sizeof(call_frame_header) と EXC_FRAME_MAX_BYTES /
  //   FAULT_CONTEXT_BYTES から算術で足す (dispatch.cpp の call_frame_push)。ここへ数字で書き写していたせいで、ヘッダに 1 語足しただけで
  //   余白が痩せ、実機が無言で固まった (原因の特定に実機 6 往復を要した)。
  //   数えるべきものが増えたら、数字ではなく**式**を直すこと。
  static constexpr uint32_t CALL_HEADROOM = 512;
  static constexpr bool HAS_CYCLE_COUNTER = true;
  static constexpr bool IS_ARMV8M = true;
  // カーネルの調整 API (kernel_services) をこの arch の口で出す。
  static constexpr bool HAS_KERNEL_SERVICE_PORT = true;
  // 遅延した callee-saved の消去を PendSV が引き取る (scrub_on_resume が必須)。
  static constexpr bool HAS_RESUME_SCRUB = true;
  // fault_status() が CFSR の並び (cost_probe::classify_cfsr で分類できる)。
  static constexpr bool HAS_CFSR_FAULT_STATUS = true;
  static constexpr bool CALL_IN_PLACE = true;
#ifndef SHIZUKU_RP2350_SVC_BREAKDOWN
#define SHIZUKU_RP2350_SVC_BREAKDOWN 0
#endif
#ifndef SHIZUKU_RP2350_SVC_INLINE_CNT
#define SHIZUKU_RP2350_SVC_INLINE_CNT 0
#endif
  static constexpr bool SVC_BREAKDOWN_ENABLED = SHIZUKU_RP2350_SVC_BREAKDOWN != 0;
  static constexpr bool SVC_INLINE_CNT_ENABLED = SHIZUKU_RP2350_SVC_INLINE_CNT != 0;

  // SIO CPUID レジスタ (0xD0000000) からコア番号を取得するリーダーポリシー
  struct sio_cpuid_reader {
    static uint32_t read() noexcept {
      return *(volatile const uint32_t *)0xD0000000u & 1u;
    }
  };
  using core_num = shizuku::basic_core_num<sio_cpuid_reader>;

  // armv8m_ctx.S の .equ (CTX_*) と一致させること。下の static_assert が両縛りする。
  struct context_t {
    static constexpr bool COMPACT_LEDGER = true;
    static constexpr bool HAS_STACK_WINDOW = false;
    // in-place call (記録を caller の stack 枠に置く)。thread.hpp の call_in_place_of。ARCH::CALL_IN_PLACE と一致させる。
    static constexpr bool CALL_IN_PLACE = true;
    uint32_t r4 = 0, r5 = 0, r6 = 0, r7 = 0;   // offset 0..12
    uint32_t r8 = 0, r9 = 0, r10 = 0, r11 = 0; // offset 16..28
    exception_frame_t *sp = nullptr;           // offset 32
    // キャッシュした EXC_RETURN。bit4=0 なら拡張 (FP) フレーム。新規スレッドは
    // 基本フレームの Thread/PSP へ復帰する (0 のままだと初回復帰で即 HardFault)。
    uint32_t exc_return = 0xFFFFFFFD;    // offset 36
    uint32_t fp[16] = {};                // offset 40 (S16-S31 退避域)
    uint32_t psplim = 0;                 // offset 104 (0 = 制限なし)
    uint32_t control = CONTROL_PRIV_PSP; // offset 108
    // ★軸 B (Q8)。control と同じ扱い: ここは値を持つだけで、実際に MPU へ
    //   書くのは CTX_RESTORE 直前の shizuku_restore_region_window (offset は
    //   asm から触らないので .equ は要らない)。0/0 = 窓なし。
    uint32_t region_base = 0;  // offset 112
    uint32_t region_limit = 0; // offset 116
    uint32_t stack_ceiling = 0; // trusted activation limit; not supplied by PSP
  };
  // 余白の算術に使う、実際に積まれる量。
  // 例外 1 回でハードウェアが積む最大 (FPU 活性時の拡張フレーム 104B)。
  static constexpr uint32_t EXC_FRAME_MAX_BYTES = 104;
  // The fifth C argument is passed on the stack by AAPCS. Reserve an aligned
  // eight-byte slot in every call frame so dispatch can populate it safely.
  static constexpr uint32_t HANDLER_STACK_ARG_BYTES = 8;
  // fault 入口が CTX_SAVE でスレッドスタックへ退避する文脈の大きさ。
  static constexpr uint32_t FAULT_CONTEXT_BYTES = sizeof(context_t);
  // メソッド ABI (引数 4 本 + r12)。
  using method_t = uintptr_t (*)(uintptr_t, uintptr_t, uintptr_t, uintptr_t,
                                 uintptr_t);

  // ---- 例外フレームの幾何 -------------------------------------------------
  // 基本 32B / FP 拡張 104B。EXC_RETURN bit4 で判別する。
  static uint32_t exc_frame_bytes(const context_t &context) {
    return (context.exc_return & 0x10u) ? 32u : 104u;
  }
  // 例外復帰「後」のスレッド SP。xPSR bit9 (例外エントリ時の 8B 整列パディング) が
  // 立っていると、ハードウェアは復帰時に SP へ +4 余分に足す。ここで吸収しないと
  // 呼び出しフレームの退避域を踏み潰す (I-4。実機で実際に踏んだ落とし穴)。
  static uintptr_t psp_after_return(const context_t &context) {
    return (uintptr_t)context.sp + exc_frame_bytes(context) +
           ((context.sp->xPSR & (1u << 9)) ? 4u : 0u);
  }
  // カーネルが 8B 境界へ置き直した作業コピーには追加調整を入れさせない。
  static void normalize_frame(exception_frame_t &frame) {
    frame.xPSR &= ~(uint32_t)(1u << 9);
  }

  // ---- syscall ABI のスロット (a0..a4 = r0,r1,r2,r3,r12) -------------------
  static uintptr_t arg(const exception_frame_t &frame, unsigned index) {
    switch (index) {
    case 0:
      return frame.r0;
    case 1:
      return frame.r1;
    case 2:
      return frame.r2;
    case 3:
      return frame.r3;
    default:
      return frame.r12;
    }
  }
  static void set_args(exception_frame_t &frame, const uintptr_t *args) {
    frame.r0 = (uint32_t)args[0];
    frame.r1 = (uint32_t)args[1];
    frame.r2 = (uint32_t)args[2];
    frame.r3 = (uint32_t)args[3];
  }
  static void set_handler_args(exception_frame_t &frame, const uintptr_t *args,
                               uintptr_t stack_arg_address) {
    (void)stack_arg_address;
    set_args(frame, args);
    frame.r12 = static_cast<uint32_t>(args[4]);
  }
  static void set_result(exception_frame_t &frame, uintptr_t error,
                         uintptr_t value) {
    frame.r0 = (uint32_t)error;
    frame.r1 = (uint32_t)value;
  }
  static void set_time_result(exception_frame_t &frame, shizuku::object_error error, uint64_t value) {
    set_result(frame, (uintptr_t)error, uint32_t(value));
    frame.r2 = uint32_t(value >> 32);
  }
  static void set_entry(exception_frame_t &frame, uintptr_t pc, uintptr_t lr) {
    if (lr == return_stub()) {
      // The thread-mode veneer translates r12 to AAPCS's fifth stack argument.
      frame.pc = (uint32_t)(uintptr_t)&shizuku_armv8m_call_entry;
      frame.lr = (uint32_t)pc;
    } else {
      frame.pc = (uint32_t)pc;
      frame.lr = (uint32_t)lr;
    }
  }
  // 戻り口 (1 本だけ)。呼び先が普通に return するとここへ落ち、RETURN を撃つ。
  // ハンドラから出ればプリミティブとして巻き戻し、オブジェクトから出れば経路判定で
  // オブジェクトランドのハンドラへ「戻った」という知らせとして届く。
  static uintptr_t return_stub() {
    return (uintptr_t)&shizuku_armv8m_return_stub;
  }
  template <auto F> static void (*method_stub())() {
    return reinterpret_cast<void (*)()>(shizuku::armv8m_abi::entry_address<F>());
  }
  // ---- スレッドの最初の 1 回 -----------------------------------------------
  // 「例外から復帰してきた」ように見せかけた文脈を組み立てる。これで最初の実行も
  // 普通の復帰経路 (CTX_RESTORE) に一本化でき、入口だけ別扱いにならずに済む。
  static void prepare_thread_entry(context_t &context, uintptr_t stack_top,
                                   uintptr_t entry_pc, uintptr_t return_pc,
                                   uintptr_t argument) {
    exception_frame_t *frame =
        (exception_frame_t *)((stack_top - sizeof(exception_frame_t)) &
                              ~(uintptr_t)7);
    frame->r0 = (uint32_t)argument;
    frame->r1 = frame->r2 = frame->r3 = frame->r12 = 0;
    // Spawned methods use the same r12 -> AAPCS stack-argument veneer as
    // in-place calls. A direct five-word wrapper would read at stack_top.
    set_entry(*frame, entry_pc, return_pc);
    frame->xPSR = (1u << 24); // Thumb ビット。整列パディングは無し
    context.sp = frame;
    // 基本フレーム (FP 無し) の Thread/PSP へ復帰する。0 のままだと初回復帰で
    // bx 0 になって即 HardFault するので、必ず種を入れる。
    context.exc_return = 0xFFFFFFFD;
  }

  // ---- 時限つき実行権のためのタイマと遅延切替 --------------------------------
  // SysTick は per-core banked。24bit なので遠い期限は上位が刻んで継ぎ足す。
  static constexpr uint32_t TIMER_MAX_CYCLES = 0x00FFFFFF;
  static constexpr uint32_t TIMER_MIN_CYCLES = 100; // 装填直後発火を避ける下限
  static void timer_oneshot(uint32_t cycles) {
    ppb::systick->rvr = cycles;
    ppb::systick->cvr = 0;   // 書き込みでカウンタをクリア (rvr から数え直す)
    ppb::systick->csr = 0x7; // ENABLE | TICKINT | プロセッサクロック
  }
  static void timer_cancel() { ppb::systick->csr = 0; }

  // ---- ★自己ホスト型デバッグ (DebugMonitor) --------------------------------
  //  halting debug (SWD のプローブ) はコアを丸ごと止めるが、DebugMonitor は
  //  **優先度が設定できる普通の例外**。だから「ブレークポイントでそのスレッドだけ
  //  止め、他は走り続ける」ができる — I-9 とまっすぐ噛み合う。
  //  ★プローブが繋がっている間は MON_EN が効かない (C_DEBUGEN が勝つ)。両方は
  //    同時に使えないので、使う側がどちらかを選ぶ。
  static constexpr uintptr_t DEMCR_ADDRESS = 0xE000EDFCu;
  static constexpr uintptr_t DFSR_ADDRESS = 0xE000ED30u;
  static constexpr uintptr_t FP_CTRL_ADDRESS = 0xE0002000u;
  static constexpr uintptr_t FP_COMP_ADDRESS = 0xE0002008u;
  static constexpr uint32_t DEMCR_TRCENA = 1u << 24;
  static constexpr uint32_t DEMCR_MON_REQ = 1u << 19;
  static constexpr uint32_t DEMCR_MON_STEP = 1u << 18;
  static constexpr uint32_t DEMCR_MON_PEND = 1u << 17;
  static constexpr uint32_t DEMCR_MON_EN = 1u << 16;
  // DFSR: bit0 HALTED (1 命令実行の完了もこれ), bit1 BKPT, bit2 DWTTRAP
  static constexpr uint32_t DFSR_HALTED = 1u << 0;
  static constexpr uint32_t DFSR_BKPT = 1u << 1;
  static constexpr uint32_t DFSR_DWTTRAP = 1u << 2;

  static volatile uint32_t &at(uintptr_t address) {
    return *(volatile uint32_t *)address;
  }

  // DWT サイクルカウンタ。HAS_CYCLE_COUNTER が true の arch だけが持つ
  // (concepts/arch.hpp が条件付きで要求する)。TRCENA が元栓、DWT_CTRL bit0 が CYCCNT。
  static constexpr uintptr_t DWT_CTRL_ADDRESS = 0xE0001000u;
  static constexpr uintptr_t DWT_CYCCNT_ADDRESS = 0xE0001004u;
  static constexpr uint32_t DWT_CTRL_CYCCNTENA = 1u << 0;

  // 動いていることを確かめてから true を返す。実装されていない / 元栓が閉まって
  // いると 0 のままで、気づかないと「0 サイクルで呼べた」と報告してしまう。
  static bool cycle_counter_enable() {
    at(DEMCR_ADDRESS) = at(DEMCR_ADDRESS) | DEMCR_TRCENA;
    asm volatile("dsb" ::: "memory");
    asm volatile("isb" ::: "memory");
    at(DWT_CYCCNT_ADDRESS) = 0;
    at(DWT_CTRL_ADDRESS) = at(DWT_CTRL_ADDRESS) | DWT_CTRL_CYCCNTENA;
    asm volatile("dsb" ::: "memory");
    asm volatile("isb" ::: "memory");
    const uint32_t first = at(DWT_CYCCNT_ADDRESS);
    for (uint32_t spin = 0; spin < 64; ++spin)
      asm volatile("nop" ::: "memory");
    return at(DWT_CYCCNT_ADDRESS) != first;
  }

  static uint32_t cycle_counter_read() { return at(DWT_CYCCNT_ADDRESS); }

  static void debug_enable(bool on) {
    uint32_t demcr = at(DEMCR_ADDRESS);
    // TRCENA は DWT/FPB を動かすのに要る (デバッグ機能全体の元栓)。
    demcr = on ? (demcr | DEMCR_TRCENA | DEMCR_MON_EN)
               : (demcr & ~DEMCR_MON_EN);
    at(DEMCR_ADDRESS) = demcr;
    __asm__ volatile("dsb\n\tisb" ::: "memory");
  }
  // 有効になったか。★**プローブが繋がっていると MON_EN は立たない**ので、
  //   「立てた」ではなく「立ったか」を読んで確かめる。
  static bool debug_enabled() {
    return (at(DEMCR_ADDRESS) & DEMCR_MON_EN) != 0;
  }
  // 次の 1 命令だけ実行して、また DebugMon へ戻ってくるようにする。
  static void debug_step(bool on) {
    uint32_t demcr = at(DEMCR_ADDRESS);
    at(DEMCR_ADDRESS) = on ? (demcr | DEMCR_MON_STEP) : (demcr & ~DEMCR_MON_STEP);
    // ★★書いたら **dsb + isb** で効かせる。入れないと DEMCR への書き込みが後ろへ
    //   ずれ、「次の命令」ではなく数命令あとで止まる。実測で踏んだ: 直後に置いた
    //   nop では止まらず、その先で止まっていた (「事象は起きているのに狙った場所
    //   ではない」という一番読み違えやすい形で出る)。
    __asm__ volatile("dsb\n\tisb" ::: "memory");
  }
  // なぜ止まったか (DFSR)。★読んだら**書き戻して消す** — 消さないと次の判定に
  //   古い理由が混ざる (フォールトの CFSR で同じ罠を踏んでいる)。
  static uint32_t debug_reason_take() {
    const uint32_t reason = at(DFSR_ADDRESS);
    at(DFSR_ADDRESS) = reason; // 1 を書いたビットが消える
    return reason;
  }
  // ハードウェアブレークポイントの数。★実装依存なので**実行時に読む** (データ
  //   シートの数字を信じない)。FP_CTRL の NUM_CODE は 2 か所に分かれている。
  static uint32_t breakpoint_count() {
    const uint32_t control = at(FP_CTRL_ADDRESS);
    return (((control >> 12) & 0x7u) << 4) | ((control >> 4) & 0xFu);
  }
  static void breakpoint_enable(bool on) {
    // bit1 (KEY) を一緒に書かないと ENABLE の変更が無視される。
    at(FP_CTRL_ADDRESS) = (on ? 0x3u : 0x2u);
  }
  static void breakpoint_set(uint32_t index, uintptr_t address) {
    // FPBv2: [31:1] が比較するアドレス、bit0 が有効。
    at(FP_COMP_ADDRESS + 4u * index) = ((uint32_t)address & ~1u) | 1u;
    __asm__ volatile("dsb\n\tisb" ::: "memory");
  }
  static void breakpoint_clear(uint32_t index) {
    at(FP_COMP_ADDRESS + 4u * index) = 0;
    // ★breakpoint_set と同じ理由で要る。無いと「解除した」つもりの後も
    //   古い比較器の値がしばらく効いたままになり得る (実測で踏んだ:
    //   detach で resume したはずの相手が、次に繋いだときに同じ
    //   ブレークポイントの pc で止まったまま止まっていた)。
    __asm__ volatile("dsb\n\tisb" ::: "memory");
  }
  // 今の刻みで**まだ残っている**サイクル数。wrapped は「刻みを撃ち切った」印
  // (COUNTFLAG)。★svc は SysTick より優先度が高いので、発火が保留されたまま
  //   ここへ来ることがある。そのときカウンタは既に折り返して数え直しているので、
  //   残りをそのまま信じると**使った時間を取りこぼす**。折り返していたら
  //   「刻みは撃ち切った」と見なす (足りなく数えるより多く数えるほうが安全 —
  //   貸した実行権が予定より長く握られる側に倒れない)。
  static uint32_t timer_remaining(bool &wrapped) {
    const uint32_t csr = ppb::systick->csr; // ★読むと COUNTFLAG は落ちる。1 回だけ読む
    wrapped = (csr & (1u << 16)) != 0;
    if (!(csr & 0x1u)) { // 動いていない
      wrapped = false;
      return 0;
    }
    return ppb::systick->cvr & 0x00FFFFFFu;
  }
  // ★切替は最低優先度の遅延例外でしか起こさない (DESIGN §14.5.1 の規約)。
  //   これにより「syscall ハンドラの中にいる = そのコアでは切り替わらない」が
  //   取得コストゼロで手に入る。
  static void pend_context_switch() {
    asm volatile("dmb" ::: "memory");
    *ppb::scb_icsr = 1u << 28; // PENDSVSET
    asm volatile("dsb\nisb" ::: "memory");
  }

  // ---- メモリ保護 (機構だけ。どこに何を張るかは board の知識) ----------------
  // ★PMSAv8 は有効 region の重なりを許さない。「広い RW に穴を開ける」ことが
  //   できないので、配置で解くしかない (参照実装が PMSAv7 の知識を捨てろと
  //   書いているのはこの点)。base/limit は 32B 粒度で limit は内包。
  static constexpr uint32_t ACCESS_RW_ALL = 0b01; // 特権/非特権とも読み書き
  static constexpr uint32_t ACCESS_RO_ALL = 0b11; // 特権/非特権とも読みだけ
  // 以下 4 つは RNR を動かすので、抜けるときに DYNAMIC_REGION_BASE へ戻す (region_program の前提)。
  static void region_set(uint32_t index, uintptr_t base, uintptr_t limit,
                         uint32_t access, bool execute_never,
                         uint32_t attribute) {
    ppb::mpu->rnr = index;
    ppb::mpu->region_alias[0].rbar =
        ((uint32_t)base & ~0x1Fu) | (access << 1) | (execute_never ? 1u : 0u);
    ppb::mpu->region_alias[0].rlar = ((uint32_t)limit & ~0x1Fu) | (attribute << 1) | 1u;
    ppb::mpu->rnr = DYNAMIC_REGION_BASE;
  }
  static void region_disable(uint32_t index) {
    ppb::mpu->rnr = index;
    ppb::mpu->region_alias[0].rlar = 0;
    ppb::mpu->rnr = DYNAMIC_REGION_BASE;
  }
  // region の生の (RBAR, RLAR) を読む / 書き戻す。一時的に region を外して、あとで元の値へ戻す用
  // (u_cost の SRAM-only 計測が、全 U 共通の flash 実行窓 region 0 を測る間だけ外す)。
  static void region_get(uint32_t index, uint32_t &rbar, uint32_t &rlar) {
    ppb::mpu->rnr = index;
    rbar = ppb::mpu->region_alias[0].rbar;
    rlar = ppb::mpu->region_alias[0].rlar;
    ppb::mpu->rnr = DYNAMIC_REGION_BASE;
  }
  static void region_restore(uint32_t index, uint32_t rbar, uint32_t rlar) {
    ppb::mpu->rnr = index;
    ppb::mpu->region_alias[0].rbar = rbar;
    ppb::mpu->region_alias[0].rlar = rlar;
    ppb::mpu->rnr = DYNAMIC_REGION_BASE;
  }
  // attr0 = 通常メモリ (書き戻し), attr1 = 通常メモリ (キャッシュしない), attr2 = Device-nGnRE
  static void protection_enable() {
    *ppb::mpu_mair0 = 0xFFu | (0x44u << 8) | (0x04u << 16);
    // ★PRIVDEFENA: region で明示していない場所は「特権だけが触れる」。これが
    //   単一アドレス空間における「カーネル空間」の実体で、MMU が無くても
    //   非特権から見えない領域を作れる (DESIGN §11.1)。
    ppb::mpu->rnr = DYNAMIC_REGION_BASE;
    ppb::mpu->ctrl = ppb::MPU_CTRL_PRIVDEFENA | ppb::MPU_CTRL_ENABLE;
    asm volatile("dsb\nisb" ::: "memory");
  }
  static void protection_disable() {
    ppb::mpu->ctrl = 0;
    asm volatile("dsb\nisb" ::: "memory");
  }
  // 今の実行の CONTROL をそのまま返す。**状態は対象自身に申告させる** ための口
  // (DESIGN §16 / §11.2.0: 「非特権で動いた」は自己申告なしには言えない)。
  // 落ちたのがスレッドモードか (= そのスレッドを止めれば復帰できるか)。
  // ハンドラモードで落ちたならカーネル自身の破れなので、止めても直らない。
  static bool faulted_in_thread_mode(const context_t &context) {
    return (context.exc_return & 0x4u) != 0;
  }
  // 落ちた場所と、触ろうとした先。★診断は「読み出す場所を間違えると静かに嘘を
  //   吐く」ので、引数スロットの流用ではなく専用の口にする (実際 arg(6) は
  //   引数の既定枝に落ちて r12 を返しており、pc が 0 に見えていた)。
  static uintptr_t frame_pc(const exception_frame_t &frame) { return frame.pc; }
  static uintptr_t frame_lr(const exception_frame_t &frame) { return frame.lr; }
  static uintptr_t fault_address() { return *(volatile uint32_t *)0xE000ED34u; }
  // どの違反だったか (CFSR)。読んだら書き戻して消す (sticky なので残る)。
  static uint32_t fault_status() { return *(volatile uint32_t *)0xE000ED28u; }
  static void fault_status_clear() {
    *(volatile uint32_t *)0xE000ED28u = fault_status();
  }
  static uint32_t control_register() {
    uint32_t control;
    asm volatile("MRS %0, CONTROL" : "=r"(control));
    return control;
  }

  // ---- 特権とスタック上限 -------------------------------------------------
  // 「今の実行が特権か」の自己申告 (CONTROL.nPRIV を実際に読む)。
  static bool current_priv() {
    uint32_t control;
    asm volatile("MRS %0, CONTROL" : "=r"(control));
    return (control & 1u) == 0;
  }
  static void set_priv(context_t &context, bool privileged) {
    context.control = privileged ? CONTROL_PRIV_PSP : CONTROL_UNPRIV_PSP;
  }
  [[gnu::always_inline]] static inline bool context_privileged(const context_t &context) {
    return (context.control & 1u) == 0;
  }
  [[gnu::always_inline]] static inline void set_method_argument(exception_frame_t &frame,
                                                                uintptr_t argument) {
    frame.r0 = (uint32_t)argument;
  }
  [[gnu::always_inline]] static inline void move_descriptor_arguments(exception_frame_t &frame) {
    frame.r0 = frame.r2;
  }
  // Kept as a source-compatibility type for S1 fixture instantiations only.
  // No context/ledger payload is connected in the caller-clobber ABI.
  struct inplace_payload_t { uint32_t r4_r11[8] = {}; };
  // ★set_priv と同じ形 (Q8 / DESIGN §11.3)。ここでは値を持たせるだけで、
  //   実際に MPU region へ書くのは復帰の直前 (shizuku_restore_region_window)。
  //   limit==0 は「窓なし」。
  static void set_region_window(context_t &context, uintptr_t base,
                                uintptr_t limit) {
    context.region_base = (uint32_t)base;
    context.region_limit = (uint32_t)limit;
  }
  static constexpr bool HAS_OBJECT_PROTECTION = true;
  static constexpr uint32_t PROTECTION_GRANULE_BYTES = 32;
  static constexpr bool HAS_OBJECT_CODE_RANGE = false;
  static constexpr bool HAS_OBJECT_USER_ENTRY = true;
  static constexpr bool REBUILDS_UNPRIVILEGED_RESUME_FRAME = false;
  static constexpr grant_access GRANT_ACCESS = grant_access::READ_ONLY;
  static constexpr bool GRANT_ROUNDS_OUTWARD = true;
  static constexpr bool GRANT_CLEARED_BY_RESUME_FRAME = true;
  // Object MPU windows (data/MMIO) are programmed once in armv8m_prepare_resume,
  // not at native call entry/return.
  static constexpr bool OBJECT_WINDOW_AT_RESUME = true;
  static constexpr bool HAS_STACK_WINDOW = context_t::HAS_STACK_WINDOW;
  static constexpr bool RESTRICT_UNPRIVILEGED_CREATE = false;
  // The converter owns normal register preservation; only exception paths scrub.
  static constexpr bool SCRUB_CALLEE_SAVED_ON_CALL = false;

  static uintptr_t call_return_sp(const context_t &context) {
    return psp_after_return(context);
  }
  static constexpr bool call_stack_has_room(uintptr_t sp, uintptr_t limit,
                                             uintptr_t ceiling) {
    const uintptr_t reserve =
        kernel_reserve_bytes<armv8m>(armv8m_abi::max_reservation_bytes + HANDLER_STACK_ARG_BYTES);
    // stack_has_below と違い、下限を知らない (0) ときは sp >= reserve だけを見る。条件を変えない。
    return (sp & 31u) == 0 && sp >= reserve &&
           (ceiling == 0 || sp <= ceiling) && (limit == 0 || sp - reserve >= limit);
  }
  static bool call_header_has_room(const context_t &context, uint32_t) {
    return call_stack_has_room(call_return_sp(context), context.psplim, context.stack_ceiling);
  }
  // [STACK 方式] 呼出しの記録の位置: converter が空けた枠の上の半分 [ret_sp + 32, +32)。
  //   ret_sp は svc 時の SP なので callee の窓の上端 (shrink_stack_limit) と一致し、記録は callee から見えない。
  static constexpr uintptr_t CALL_RECORD_OFFSET = armv8m_abi::record_offset;
  // 記録は callee の stack 窓 (上端 = ret_sp) の外にあり、新しい記録は caller の天井 (= 先頭の記録の ret_sp) の
  // 内側にしか積めない (call_record_room_at)。U が記録を書けないので、戻りで記録を照合し直さない。
  static constexpr bool CALL_RECORDS_OUT_OF_CALLEE_REACH = true;
  static constexpr uintptr_t CALL_RECORD_BYTES = armv8m_abi::record_bytes;
  // 記録の上 32B に caller の再開の像 (resume_image) を置く。host (64bit) の試験は記録が 32B に
  // 収まらず像と重なるので、像を残さない (exit は毎回窓を計算し直す)。
  static constexpr bool CALL_RECORD_HOLDS_RESUME_IMAGE = sizeof(uintptr_t) == 4;
  static constexpr uintptr_t RESUME_IMAGE_OFFSET = armv8m_abi::resume_image_offset;
  // armv8m_ctx.S の return stub と selftest の stub は、この枠を sub sp, #96 で空ける。
  static_assert(armv8m_abi::trap_frame_bytes == 96);
  static constexpr uintptr_t record_return_sp(uintptr_t record) { return record - CALL_RECORD_OFFSET; }
  // 記録を書く前の検査 1 本: 枠 (ret_sp から 96B) が caller の天井 (信頼できる活動の上限) の内側にあり、
  // 整列し、PSPLIM との間に余白が残る。カーネルが特権で書くので PSPLIM のハード検査は効かず、この比較が要る。
  static bool call_record_room_at(const context_t &context, uintptr_t return_sp) {
    const uintptr_t ceiling = context.stack_ceiling;
    return stack_has_above(return_sp, ceiling, armv8m_abi::trap_frame_bytes) &&
           call_stack_has_room(return_sp, context.psplim, ceiling);
  }
  // 求めておいた戻り SP (call_return_sp(context)) で調べる版。例外フレームの読みを 1 回にするために使う。
  static bool call_stack_has_room_at(const context_t &context, uintptr_t return_sp) {
    return call_stack_has_room(return_sp, context.psplim, context.stack_ceiling);
  }
  struct lazy_fp_state {
    static void materialize() {
      uint32_t fpscr;
      asm volatile("vmrs %0, fpscr" : "=r"(fpscr) :: "memory");
      (void)fpscr;
    }
  };
  template <class FloatingPointState = lazy_fp_state>
  static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
      uintptr_t sp, bool privileged, uintptr_t base, uintptr_t limit, bool scrub,
      core_num core) {
    return call_resume_at<FloatingPointState>(context, pc, sp, privileged, base, limit, scrub, core.index());
  }

  template <class FloatingPointState = lazy_fp_state>
  static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
      uintptr_t sp, bool privileged, uintptr_t base, uintptr_t limit, bool scrub,
      core_num core, uintptr_t r0, uintptr_t r1) {
    return call_resume_at<FloatingPointState>(
        context, pc, sp, privileged, base, limit, scrub, core.index(), r0, r1);
  }

  // 例外フレーム 8 語を、語ごとのストアで全部ゼロにする (呼び先へ前のスタックの値を漏らさない)。
  //   `*next = exception_frame_t{}` は 32 バイトの memset 呼出しになるので、展開した直接ストアで書く。
  //   always_inline なので、直後の pc / xPSR の上書きで死ぬ 2 語のゼロ書きは消え、残るのは r0..lr の 6 語
  //   (フレーム全 8 語は、ゼロか呼び出し側の指定値のどちらかになる)。本番の操作そのものを host 試験できる。
  [[gnu::always_inline]] static inline void zero_exception_frame(exception_frame_t &frame) {
    frame.r0 = 0; frame.r1 = 0; frame.r2 = 0; frame.r3 = 0;
    frame.r12 = 0; frame.lr = 0; frame.pc = 0; frame.xPSR = 0;
  }

  // 再開フレームの 8 語を一度に構成する。r0/r1 は応答値で直接組み、r2/r3/r12/lr はゼロで消去する。
  [[gnu::always_inline]] static inline void init_resume_frame(
      exception_frame_t &frame, uintptr_t pc, uintptr_t r0, uintptr_t r1) {
    frame.r0 = (uint32_t)r0;
    frame.r1 = (uint32_t)r1;
    frame.r2 = 0;
    frame.r3 = 0;
    frame.r12 = 0;
    frame.lr = 0;
    frame.pc = (uint32_t)pc;
    frame.xPSR = 1u << 24;
  }

  static inline bool s_in_svc[2] = {};
  static inline bool s_deferred_svc[2] = {};
  static inline bool s_resume_scrub[2] = {};
  // 積まれた消去があれば、復帰する文脈の callee-saved と FP を 0 にする (PendSV が CTX_SAVE の後に呼ぶ)。
  [[gnu::always_inline]] static inline void scrub_on_resume(context_t &context, uint32_t core) {
    if (!s_resume_scrub[core]) return;
    s_resume_scrub[core] = false;
    context.r4 = context.r5 = context.r6 = context.r7 = 0;
    context.r8 = context.r9 = context.r10 = context.r11 = 0;
    // ★空 asm は、GCC がこの零詰めループを libc の memset (flash) 呼出しへ書き戻すのを止める。
    //   PendSV は SVC 経路なので SRAM で閉じる必要がある。消さないこと (freestanding_mem.hpp と同じ)。
    for (auto &word : context.fp) { word = 0; __asm__ volatile("" ::: "memory"); }
    if ((context.exc_return & 0x10u) == 0) {
      auto *fp = reinterpret_cast<uint32_t *>(context.sp + 1);
      for (unsigned i = 0; i < 18; ++i) { fp[i] = 0; __asm__ volatile("" ::: "memory"); }
    }
  }
  static bool defer_svc_switch(core_num core) {
    return defer_svc_switch(core.index());
  }
  static bool take_deferred_svc(core_num core) {
    return take_deferred_svc(core.index());
  }
  static constexpr uint32_t shrink_stack_limit(uint32_t original, uintptr_t ceiling) {
    return (uint32_t)((ceiling - 1) & ~uintptr_t(31)) | (original & 31u);
  }
  // 貸与窓の RLAR.LIMIT: 排他的な終端 end を含む最後の 32B ブロックの先頭 (end-1 を 32B に切り下げ)。
  static constexpr uint32_t grant_window_limit(uintptr_t end) {
    return (uint32_t)((end - 1u) & ~(uintptr_t)0x1Fu);
  }
  // stack 窓は 32B 境界。arena の stack はこの境界に置いて、窓が隣のブロックの header にかからないようにする。
  static constexpr uintptr_t STACK_WINDOW_ALIGN = 32;
  static bool context_unprivileged(const context_t &c) { return (c.control & 1u) != 0; }

  // Region 配置 (Plan §4.1)
  // Region 0: Flash コード固定
  // Region 1: 無効 (PRIVDEFENA でカーネルのみアクセス可)
  // Region 2, 3: board が起動時に張る固定窓 (copy_to_ram の rodata など)
  // Region 4: スレッドスタック窓
  // Region 5: オブジェクトデータ窓
  // Region 6: オブジェクト MMIO 窓
  // Region 7: 動的貸与窓 (GRANT_REGION_INDEX)
  // ★切替えで書き換える 4 つを 4 の倍数から並べ、RNR は常にこの 4 つのどれかを指しておく。
  //   RBAR/RLAR とその別名 RBAR_A1..A3 / RLAR_A1..A3 が region (RNR & ~3) + 0..3 を指すので、
  //   region_program は RNR を書かずに済む (U→U 往復で 4 ストア減)。
  static constexpr uint32_t REGION_FLASH = 0;
  static constexpr uint32_t REGION_UNUSED = 1;
  static constexpr uint32_t REGION_BOARD_FIXED = 2;
  static constexpr uint32_t DYNAMIC_REGION_BASE = 4;
  static constexpr uint32_t REGION_STACK = DYNAMIC_REGION_BASE + 0;
  static constexpr uint32_t REGION_DATA = DYNAMIC_REGION_BASE + 1;
  static constexpr uint32_t REGION_MMIO = DYNAMIC_REGION_BASE + 2;
  static constexpr uint32_t GRANT_REGION_INDEX = DYNAMIC_REGION_BASE + 3;
  static_assert(MpuRegionCount >= DYNAMIC_REGION_BASE + 4);
  static constexpr bool is_dynamic_region(uint32_t index) {
    return index - DYNAMIC_REGION_BASE < 4u;
  }

  // 閉じた窓 (RLAR = 0) の RBAR。STM は region を RBAR → RLAR の順に書くので、閉じる途中は「新しい RBAR +
  // 古い RLAR (有効)」になる。RBAR=0 だと 0 番地から旧 limit までの窓ができ、flash の region 0 と重なって
  // fault する。BASE を最後の 32B ブロックにすれば、旧 LIMIT がそのブロックでない限り BASE > LIMIT で空になる。
  // 属性 bit は 0 (空の region には効かない)。
  static constexpr uint32_t CLOSED_RBAR = 0xFFFFFFE0u;

  struct mpu_window_entry {
    uint32_t rbar = CLOSED_RBAR;
    uint32_t rlar = 0;
  };

  struct protection_image {
    mpu_window_entry data{};
    mpu_window_entry mmio{};
  };

  static inline constexpr bool is_dma_or_system_peripheral(uintptr_t base, uintptr_t limit) {
    if (base < 0xE0100000u && limit > 0xE0000000u) return true; // PPB / NVIC / SCB
    if (base < 0x50010000u && limit > 0x50000000u) return true; // RP2350 DMA コントローラ
    if (base < 0x50500000u && limit > 0x50200000u) return true; // RP2350 PIO0..2
    return false;
  }

  static inline constexpr mpu_window_entry encode_data_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u; // XN=1
    // RLAR.LIMIT は含む側の最後の 32B ブロック。排他的な終端 (limit) から 1 を引いてそのブロックを指す。
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (1u << 1) | 1u; // Attr 1 (Normal Non-cacheable), Enable=1
    return {rbar, rlar};
  }

  static inline constexpr mpu_window_entry encode_mmio_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {};
    if (is_dma_or_system_peripheral(base, limit)) return {};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u; // XN=1
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (2u << 1) | 1u; // Attr 2 (Device-nGnRE), Enable=1
    return {rbar, rlar};
  }

  static inline constexpr mpu_window_entry encode_stack_window(uintptr_t base, uintptr_t limit) {
    if (limit <= base || base == 0) return {};
    uint32_t rbar = ((uint32_t)base & ~0x1Fu) | (ACCESS_RW_ALL << 1) | 1u; // XN=1
    // RLAR.LIMIT は含む側の最後の 32B ブロック。排他的な終端 (limit) から 1 を引いてそのブロックを指す。
    uint32_t lim32 = (uint32_t)((limit - 1u) & ~31u);
    uint32_t rlar = lim32 | (1u << 1) | 1u; // Attr 1 (Normal Non-cacheable), Enable=1
    return {rbar, rlar};
  }

  static constexpr size_t kMaxObjectWindows = 72;  // OBJECT_COUNT (configs/kit.bzl) 以上にする
  // object の data / MMIO 窓の表 (版・張ってある object もそこ)。共通側の型に arch の値を入れる。
  // 2 コア + doorbell: image を 2 面公開し、切替えは版を見ない (object_bounds.hpp)。
  static constexpr bool OBJECT_IMAGE_TWO_FACES = true;
  // 全コアが猶予期間を終え、窓を書き直すまで待つ (board が定義する)。
  static void object_image_quiesce() { shizuku_armv8m_object_image_quiesce(); }
  // doorbell のハンドラが呼ぶ。このコアの窓を公開中の面にそろえ、例外復帰の前に完了させる。
  static void object_image_refresh(uint32_t core) {
    bounds_table::refresh(core);
    mpu_sync(core);
  }
  using bounds_table = object_bounds_table<armv8m, kMaxObjectWindows, 2>;
  static constexpr protection_image EMPTY_IMAGE{};
  // 登録できる MMIO は、DMA / PIO / PPB に 1 バイトもかからないもの。
  static constexpr bool mmio_permitted(const address_range &mmio) {
    return !is_dma_or_system_peripheral(mmio.base, mmio.limit);
  }
  // MPU は 32B 単位。端が揃わない範囲は外へ丸めると範囲外まで開くので、登録を断る。
  // (limit <= base と base == 0 は「窓なし」のまま。)
  static constexpr bool object_window_aligned(const address_range &range) {
    return range.limit <= range.base || range.base == 0 || ((range.base | range.limit) & 31u) == 0;
  }
  static bool encode_object_image(const object_bounds &bounds, protection_image &image) {
    if (!object_window_aligned(bounds.data) || !object_window_aligned(bounds.mmio)) return false;
    image.data = encode_data_window(bounds.data.base, bounds.data.limit);
    image.mmio = encode_mmio_window(bounds.mmio.base, bounds.mmio.limit);
    return true;
  }

  // ---- オブジェクトごとの U 側 stub (call_entry) --------------------------------
  // 呼び先オブジェクトが U で実行する call_entry を、既定の flash 版ではなく、そのオブジェクト専用の
  // SRAM 上の複製へ向けられる。登録のないオブジェクトは従来どおり flash の call_entry (初期値)。
  // return_stub のアドレスはカーネルは持たない: call_entry が同じ image 内の return_stub を自分で lr に置く
  // (戻りは RETURN_STUB_MARKER つきの svc で検出する。stub のアドレスでは判定しない)。
  // 表は共通側 (bounds_table の user_entry)。カーネルの SRAM にあり U からは見えない。
  static constexpr void (*DEFAULT_USER_ENTRY)() = &shizuku_armv8m_call_entry;

  // set_entry の「lr == return_stub()」枝と同じ書出し (pc = call_entry, lr = 本当の入口) を、呼び先 id の
  // 専用 call_entry で行う。呼び先を知っている呼び出し側 (enter_in_place / do_call) が使う。
  template <class Frame>
  [[gnu::always_inline]] static inline void set_entry_for_object(Frame &frame, uintptr_t pc,
                                                                 uint32_t callee_id) {
    frame.pc = (uint32_t)bounds_table::user_entry_of(callee_id);
    frame.lr = (uint32_t)pc;
  }
  static uintptr_t object_call_entry(uint32_t object_id) {
    return bounds_table::user_entry_of(object_id);
  }
  // image の大きさ (コピー先が最低限持つバイト数) と、image 内の call_entry / return_stub の位置。
  static size_t stub_image_bytes() {
    return (size_t)(shizuku_armv8m_stub_image_end - shizuku_armv8m_stub_image_begin);
  }
  static size_t stub_image_call_entry_offset() {
    return (size_t)(((uintptr_t)&shizuku_armv8m_call_entry & ~(uintptr_t)1u) -
                    (uintptr_t)shizuku_armv8m_stub_image_begin);
  }
  static size_t stub_image_return_stub_offset() {
    return (size_t)(((uintptr_t)&shizuku_armv8m_return_stub & ~(uintptr_t)1u) -
                    (uintptr_t)shizuku_armv8m_stub_image_begin);
  }
  // image を dest (4B 整列・bytes >= stub_image_bytes()) へ複製し、object_id の call_entry をそこへ向ける。
  // ★W^X: 呼び出し側は、dest が U から書けず (RO+X の窓の中)、書込み中はその窓がまだ開いていないことを
  //   保証する。ここでの書込みは特権で、終わったら dsb; isb で命令フェッチから見えるようにする。
  //   dest が SRAM であること・U の data/stack 窓と重ならないことも呼び出し側の検査 (selftest は
  //   u_cost_sram::check_code_window)。成功で true。
  //   コピー (copy_stub_image) と登録 (register_object_stubs) は分けて呼べる: RO の窓へ移ってからでも
  //   (コピーは窓を開ける前に済ませておき) 登録だけをあとから切り替えられる。
  static bool copy_stub_image(void *dest, size_t bytes) {
    if (dest == nullptr || ((uintptr_t)dest & 3u) != 0 || bytes < stub_image_bytes())
      return false;
    auto *out = static_cast<volatile unsigned char *>(dest);
    const size_t size = stub_image_bytes();
    for (size_t i = 0; i < size; ++i) out[i] = shizuku_armv8m_stub_image_begin[i];
    asm volatile("dsb\nisb" ::: "memory");
    return true;
  }
  // dest には copy_stub_image 済みの image が要る。以後、object_id への呼びはその call_entry を使う。
  static bool register_object_stubs(uint32_t object_id, const void *dest) {
    if (object_id >= kMaxObjectWindows || dest == nullptr || ((uintptr_t)dest & 3u) != 0)
      return false;
    return bounds_table::set_user_entry(
        object_id, ((uintptr_t)dest + stub_image_call_entry_offset()) | 1u);
  }
  static bool install_object_stubs(uint32_t object_id, void *dest, size_t bytes) {
    if (object_id >= kMaxObjectWindows) return false;
    return copy_stub_image(dest, bytes) && register_object_stubs(object_id, dest);
  }
  static void uninstall_object_stubs(uint32_t object_id) {
    bounds_table::set_user_entry(object_id, 0);
  }
#if SHIZUKU_RP2350_SVC_INLINE_CNT
  static bool register_inline_cnt_stub(uint32_t object_id, void (*call_entry)()) {
    return call_entry != nullptr &&
           bounds_table::set_user_entry(object_id, reinterpret_cast<uintptr_t>(call_entry));
  }
#endif
  // region 4..7 (stack / data / MMIO / 貸与窓) にいま張ってある (RBAR, RLAR) も core ごとに覚え、
  // 同じ値なら MPU へ書かない。無効な region は {0, 0} に正規化する (RLAR=0 のとき RBAR は意味を
  // 持たない)。初期値は「未知」(どの実値とも一致しない) で、最初の 1 回は必ず書く。
  // ★この 4 つの region への書込みは region_program だけを通すこと。直書きすると覚えた値と実機が
  //   ずれ、以後の「同じだから書かない」が誤る。
  struct region_shadow {
    uint32_t rbar = 0xFFFFFFFFu;
    uint32_t rlar = 0xFFFFFFFFu;
  };
  // resume_epoch: region 4..7 を program_unprivileged_resume で丸ごと張ったときの窓の世代
  // (bounds_table::window_epoch)。region_program が 1 つでも書き換えたら 0 (像として使えない) に戻す。
  // mpu_dirty: 書いたが DSB をまだ打っていない MPU 書込みがあるか (0/1)。
  // region 4..7 の 8 語・resume_epoch・mpu_dirty を続けて置き、再開は 1 度の STM で書く。
  // 1 core 分を 2 の冪 (128B) にし、core の添字を shift 1 回で引く。
  struct alignas(128) core_shadow {
    region_shadow region[MpuRegionCount];
    uint32_t resume_epoch = 0;
    uint32_t mpu_dirty = 0;
    constexpr region_shadow &operator[](uint32_t index) { return region[index]; }
    constexpr const region_shadow &operator[](uint32_t index) const { return region[index]; }
  };
  static_assert(DYNAMIC_REGION_BASE + 4 == MpuRegionCount,
                "region 4..7 の直後に resume_epoch が来る (save_resume_image が 8 語を続けて写す)");
  static inline core_shadow s_programmed_region[2] = {};

  static constexpr mpu_window_entry canonical_region(uint32_t rbar, uint32_t rlar) {
    return rlar == 0 ? mpu_window_entry{0, 0} : mpu_window_entry{rbar, rlar};
  }
  static constexpr bool region_matches(const region_shadow &shadow, uint32_t rbar, uint32_t rlar) {
    // 閉じた region の RBAR は比べない。影には STM が書いた {CLOSED_RBAR, 0} と、region_program が残す
    // {0, 0} の両方がある (後者は RLAR しか書かないので実機の RBAR ではなく、像にもならない:
    // region_program は resume_epoch を 0 に戻す)。
    return shadow.rlar == rlar && (rlar == 0 || shadow.rbar == rbar);
  }
  // 貸与窓 (GRANT_REGION_INDEX) の値。end==0 は窓なし。RLAR.LIMIT は排他的な終端 end を含む
  // 最後の 32B ブロック (grant_window_limit)。粒度の限界として、要求範囲の前後は最大 31B だけ
  // 同じブロックの道連れで読めてしまい得る — 隣接ファイルとの間に 32B 以上の余白を置くのは
  // 呼び出し側 (flash_fs のセクタ境界配置) の仕事。
  static constexpr mpu_window_entry grant_window_entry(uintptr_t base, uintptr_t end) {
    if (end == 0) return {};
    return {((uint32_t)base & ~0x1Fu) | (ACCESS_RO_ALL << 1),
            (grant_window_limit(end) & ~0x1Fu) | 1u};
  }
  [[gnu::always_inline]] static inline bool region_program(core_num core, uint32_t index,
                                                           uint32_t rbar, uint32_t rlar) {
    return region_program(core.index(), index, rbar, rlar);
  }
  // 例外復帰の直前に 1 度だけ呼ぶ。この呼び出しまでの MPU 書込み (入場・復帰の窓、貸与窓、stack 窓)
  // の完了を DSB で待つ。ISB は要らない (例外復帰が文脈同期イベント)。書込みが無ければ打たない。
  // 書込みが DSB なしで残るのは、同じ core の次の mpu_sync までに限られる: 窓を動かす経路
  // (SVC の入場・復帰、PendSV、スレッド復帰) はどれも armv8m_prepare_resume で終わる。
  [[gnu::always_inline]] static inline void mpu_sync(core_num core) {
    mpu_sync(core.index());
  }
  [[gnu::always_inline]] static inline bool apply_grant_window(uintptr_t base, uintptr_t end,
                                                               core_num core) {
    return apply_grant_window(base, end, core.index());
  }

  // 窓の書込みは例外復帰の前にしか呼ばれない。例外復帰は文脈同期イベントなので ISB は要らず、
  // 書込みの完了待ち (DSB) は例外復帰の直前に mpu_sync が 1 度だけ打つ。
  static void write_object_image(const protection_image &image, uint32_t core) {
    region_program(core, REGION_DATA, image.data.rbar, image.data.rlar);
    region_program(core, REGION_MMIO, image.mmio.rbar, image.mmio.rlar);
  }

  // 前回張った値と同じなら書かない (同じ thread へ戻る例外復帰は毎回ここを通る)。
  [[gnu::always_inline]] static inline void apply_stack_window(uint32_t rbar, uint32_t rlar,
                                                               core_num core) {
    apply_stack_window(rbar, rlar, core.index());
  }

  // 特権が走るときの stack 窓 (REGION_STACK) は「無効」(RLAR = 0) にする。特権は PRIVDEFENA で窓に制限されず、
  // stack 窓の中身は特権の stack アクセスに効かない。無効 (RLAR = 0) は region_matches が RBAR を問わず同じと見るので、
  // 特権 → 特権の再開は影と同じ値になり **書込みも DSB も起きない** (追跡用の状態も分岐も要らない)。
  // 非特権の再開は従来どおりその thread の窓 (呼び先なら shrink 済み) を張る = 非特権が絡む遷移では、
  // 影と違えば必ず書く。影の更新は region_program が書込みと一体で行うので、影は実機の値と常に一致する。
  static constexpr uint32_t PRIVILEGED_STACK_RBAR = CLOSED_RBAR;
  static constexpr uint32_t PRIVILEGED_STACK_RLAR = 0;

  // 非特権の窓 (region 3/4) を id のものにする。すでにそうなら何も書かない。特権は PRIVDEFENA で
  // 全域に触れ、窓に制限されないので、特権の呼び先/呼び元のときは窓を触らない (呼ばない)。
  [[gnu::always_inline]] static inline void ensure_object_window(uint32_t id, core_num core) {
    ensure_object_window(id, core.index());
  }

  template <class Frame>
  static void switch_callee_protection(context_t &context, Frame &frame, uint32_t callee_id,
                                       bool privileged, core_num core) {
    switch_callee_protection(context, frame, callee_id, privileged, core.index());
  }

  // 呼び元が非特権のときだけ呼ぶ (戻り先の窓を戻す)。
  [[gnu::always_inline]] static inline void switch_caller_protection(uint32_t caller_object,
                                                                     core_num core) {
    switch_caller_protection(caller_object, core.index());
  }
  static void stack_limit_set(context_t &context, uintptr_t limit) {
    context.psplim = (uint32_t)limit;
  }
  static uintptr_t stack_limit(const context_t &context) {
    return context.psplim;
  }
  // CALL 時に、戻りの dispatch が積む 1 枚ぶんの余白が残るか (dispatch.cpp の
  // do_call)。PSPLIM は実スタック下限の検出であり、call_frame_push の**ソフトな**
  // 余白判定 (NO_STACK) は別物なので、ハード検出の有無には頼らず同じ式で見る。
  // 式は call_frame_push と同じ構成要素 (ヘッダ・実フレーム・余白) から出す。
  static bool call_entry_has_return_room(const context_t &context,
                                         uint32_t header_bytes) {
    const uintptr_t limit = stack_limit(context);
    if (limit == 0)
      return true;
    const uintptr_t frame_bytes = exc_frame_bytes(context);
    return handler_return_room<armv8m>((uintptr_t)context.sp, limit, header_bytes, frame_bytes);
  }

  // ---- ★ARCH SEAM — マルチコア atomic (DESIGN §14.5.3) --------------------
  // RP2350 (ARMv8-M) は LDREX/STREX (= __atomic 系)。SIO ハードウェアスピンロックは
  // E2 erratum で使えない。RP2040 (ARMv6-M) では逆に LDREX/STREX が無い。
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

  // ---- kernel_services の口 (HAS_KERNEL_SERVICE_PORT) ------------------------
  // host で作る翻訳単位では実行できない。呼べば止まる (何もせず成功を装わない)。
  [[gnu::always_inline]] static inline bool in_exception() {
#if defined(__arm__)
    uint32_t ipsr;
    __asm__ volatile("mrs %0, ipsr" : "=r"(ipsr));
    return ipsr != 0;
#else
    __builtin_trap();
#endif
  }
  [[gnu::always_inline]] static inline uint32_t irq_save() {
#if defined(__arm__)
    uint32_t mask;
    __asm__ volatile("mrs %0, primask\ncpsid i" : "=r"(mask) :: "memory");
    return mask;
#else
    __builtin_trap();
#endif
  }
  [[gnu::always_inline]] static inline void irq_restore(uint32_t mask) {
#if defined(__arm__)
    __asm__ volatile("msr primask, %0" :: "r"(mask) : "memory");
#else
    (void)mask;
    __builtin_trap();
#endif
  }
  // 再開 PC が内部の調整 SVC のラベルか。公開の raw SVC 番号は解釈しない。
  [[gnu::always_inline]] static inline bool at_service_gate(const exception_frame_t &frame) {
#if defined(__arm__) || defined(__thumb__)
    return frame_pc(frame) == reinterpret_cast<uintptr_t>(&shizuku_v2_service_resume);
#else
    (void)frame;
    return false;
#endif
  }
  // 調整 SVC を 1 回出す (再開ラベルは converter の中)。
  template <class Api>
  [[gnu::always_inline]] static inline auto service_call(Api api, uintptr_t a1, uintptr_t a2) {
    return shizuku::armv8m_abi::syscall<true>(static_cast<uintptr_t>(api), a1, a2);
  }

  // ---- syscall の発行口 ---------------------------------------------------
  // a0 = 番号 (Q1: 即値でなくレジスタ渡し。RISC-V の ecall に即値が無いため)。
  // レジスタを明示束縛するので、最適化レベルによらずオペランド割付が壊れない。
  using syscall_result = shizuku::armv8m_abi::result;
  [[gnu::always_inline]] static inline shizuku::armv8m_abi::time_result get_time_us() {
    return shizuku::armv8m_abi::syscall<false, false, false, true>(
        (uintptr_t)shizuku::object_api::GET_TIME_US);
  }
  [[gnu::always_inline]] static inline syscall_result syscall(uintptr_t number, uintptr_t a1 = 0,
                                       uintptr_t a2 = 0, uintptr_t a3 = 0,
                                       uintptr_t a4 = 0) {
    return shizuku::armv8m_abi::syscall<>(number, a1, a2, a3, a4);
  }

  [[noreturn]] static void enter_thread_mode(uintptr_t stack_top,
                                             uintptr_t stack_limit_address,
                                             void (*entry)()) {
    shizuku_armv8m_enter_thread_mode(stack_top, stack_limit_address, entry);
  }

private:
  template <class FloatingPointState = lazy_fp_state>
  static exception_frame_t *call_resume_at(context_t &context, uintptr_t pc,
      uintptr_t sp, bool privileged, uintptr_t base, uintptr_t limit, bool scrub,
      uint32_t core, uintptr_t r0 = 0, uintptr_t r1 = 0) {
    const uint32_t bytes = exc_frame_bytes(context);
    auto *next = reinterpret_cast<exception_frame_t *>(sp - bytes);
    if (bytes != sizeof(exception_frame_t)) {
      // Materialize any lazy FP frame before relocating its return-value slots.
      FloatingPointState::materialize();
      // libc の memmove (flash) を SVC 経路から呼ばない。インラインの重なり可複写を使う。
      shizuku_memmove(reinterpret_cast<uint8_t *>(next) + sizeof(exception_frame_t),
                      reinterpret_cast<uint8_t *>(context.sp) + sizeof(exception_frame_t),
                      bytes - sizeof(exception_frame_t));
    }
    init_resume_frame(*next, pc, r0, r1);
    context.sp = next;
    set_priv(context, privileged);
    set_region_window(context, base, limit);
    if (scrub) s_resume_scrub[core] = true;
    return next;
  }

  static bool defer_svc_switch(uint32_t core) {
    if (!s_in_svc[core]) return false;
    s_deferred_svc[core] = true;
    return true;
  }

  static bool take_deferred_svc(uint32_t core) {
    const bool pending = s_deferred_svc[core];
    s_deferred_svc[core] = false;
    return pending;
  }

  [[gnu::always_inline]] static inline bool region_program(uint32_t core, uint32_t index,
                                                           uint32_t rbar, uint32_t rlar) {
    auto &shadow = s_programmed_region[core][index];
    if (region_matches(shadow, rbar, rlar)) return false;
    // Each MPU register store is counted where it is executed (not from a per-call constant).
    auto &pair = ppb::mpu->region_alias[index - DYNAMIC_REGION_BASE];
    if (rlar != 0) {
      pair.rbar = rbar;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
      svc_inline_cnt::count_mpu_writes(core, 1u);
#endif
      pair.rlar = rlar;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
      svc_inline_cnt::count_mpu_writes(core, 1u);
#endif
    } else {
      pair.rlar = 0;
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
      svc_inline_cnt::count_mpu_writes(core, 1u);
#endif
    }
    const auto want = canonical_region(rbar, rlar);
    shadow.rbar = want.rbar;
    shadow.rlar = want.rlar;
    s_programmed_region[core].resume_epoch = 0;
    s_programmed_region[core].mpu_dirty = 1;
    return true;
  }

  [[gnu::always_inline]] static inline void mpu_sync(uint32_t core) {
    if (!s_programmed_region[core].mpu_dirty) return;
    s_programmed_region[core].mpu_dirty = 0;
    asm volatile("dsb" ::: "memory");
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
    svc_inline_cnt::count_dsb(core);
#endif
  }

  [[gnu::always_inline]] static inline bool apply_grant_window(uintptr_t base, uintptr_t end,
                                                               uint32_t core) {
    const auto entry = grant_window_entry(base, end);
    return region_program(core, GRANT_REGION_INDEX, entry.rbar, entry.rlar);
  }

  static void apply_stack_window(uint32_t rbar, uint32_t rlar, uint32_t core) {
    region_program(core, REGION_STACK, rbar, rlar);
  }

  // 速い経路の切替え。SRAM へ置く実体 (svc_ram_instances.hpp) はこの関数。
  static void ensure_object_window(uint32_t id, uint32_t core) {
    bounds_table::activate(id, core);
  }

public:
  // 非特権の再開: stack / data / MMIO / 貸与の 4 region を影と比べずに 1 度の STM で書き、
  // 同じ 8 語を影へも STM で写す。data / MMIO は object の公開中の面 (bounds_table::take_image)、
  // 貸与窓は呼び出し側が context に読んだ値。書込みの完了は DSB で待つ (例外復帰が文脈同期なので ISB は要らない)。
  [[gnu::noinline]] static void program_unprivileged_resume(
      core_num core, uint32_t stack_rbar, uint32_t stack_rlar, uint32_t object,
      uintptr_t grant_base, uintptr_t grant_end) {
    const uint32_t core_index = core.index();
    // 世代を先に読む: 面を読んだ後に書き手が来たら、この像は古い世代を名乗り、使われない。
    const uint32_t epoch = bounds_table::window_epoch();
    const protection_image &image = bounds_table::take_image(object, core_index);
    const auto grant = grant_window_entry(grant_base, grant_end);
    write_dynamic_regions(&s_programmed_region[core_index][DYNAMIC_REGION_BASE], stack_rbar,
                          stack_rlar, image.data.rbar, image.data.rlar, image.mmio.rbar,
                          image.mmio.rlar, grant.rbar, grant.rlar, epoch);
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
    svc_inline_cnt::count_mpu_writes(core_index, 8u);
#endif
    asm volatile("dsb" ::: "memory");
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
    svc_inline_cnt::count_dsb(core_index);
#endif
  }

  // 呼出しの記録の上の 32B: caller が svc の時点で張っていた region 4..7 と、それを張ったときの窓の世代。
  // 影の region[4].rlar から resume_epoch までの 8 語をそのまま写した形 (stack の RBAR は thread が持つ)。
  // exit はこれを書き戻すだけで caller を再開できる。
  // ★前提: 像は記録と同じく callee の stack 窓の外にあり、U からは書けない (CALL_RECORDS_OUT_OF_CALLEE_REACH)。
  //   この前提が崩れると、像から任意の MPU 窓を張れる (記録の改ざんより影響が大きい)。
  struct resume_image {
    uint32_t stack_rlar;
    uint32_t data_rbar, data_rlar;
    uint32_t mmio_rbar, mmio_rlar;
    uint32_t grant_rbar, grant_rlar;
    uint32_t window_epoch;
  };
  static_assert(sizeof(resume_image) == armv8m_abi::resume_image_bytes);
  static_assert(CALL_RECORDS_OUT_OF_CALLEE_REACH);

  static resume_image *resume_image_at_record(uintptr_t record) {
    return reinterpret_cast<resume_image *>(record - CALL_RECORD_OFFSET + RESUME_IMAGE_OFFSET);
  }
  // exit の直後の context->sp は caller の ret_sp の真下に組んだ再開フレーム (call_resume_at)。
  static const resume_image &resume_image_of_returned(const context_t &context) {
    return *reinterpret_cast<const resume_image *>(
        (uintptr_t)context.sp + exc_frame_bytes(context) + RESUME_IMAGE_OFFSET);
  }

  // 積んだ記録の像を「なし」にする (dispatch 段・特権 caller)。同じ番地に前の像が残っていても使われない。
  static void clear_resume_image(uintptr_t record) { resume_image_at_record(record)->window_epoch = 0; }

  // 非特権の caller が積んだ記録へ、今のコアの影 (= caller が走っていた窓) とその世代を写す。
  [[gnu::always_inline]] static inline void save_resume_image(uintptr_t record, uint32_t core_index) {
    static_assert(offsetof(core_shadow, resume_epoch) ==
                  offsetof(core_shadow, region) + sizeof(region_shadow) * (DYNAMIC_REGION_BASE + 4));
    const uint32_t *from = &s_programmed_region[core_index].region[DYNAMIC_REGION_BASE].rlar;
#if defined(__ARM_ARCH_8M_MAIN__)
    uint32_t a, b;
    asm volatile("ldrd %[a], %[b], [%[from]]\n\t"
                 "strd %[a], %[b], [%[to], %[o]]\n\t"
                 "ldrd %[a], %[b], [%[from], #8]\n\t"
                 "strd %[a], %[b], [%[to], %[o] + 8]\n\t"
                 "ldrd %[a], %[b], [%[from], #16]\n\t"
                 "strd %[a], %[b], [%[to], %[o] + 16]\n\t"
                 "ldrd %[a], %[b], [%[from], #24]\n\t"
                 "strd %[a], %[b], [%[to], %[o] + 24]"
                 : [a] "=&r"(a), [b] "=&r"(b)
                 : [from] "r"(from), [to] "r"(record),
                   [o] "i"(RESUME_IMAGE_OFFSET - CALL_RECORD_OFFSET)
                 : "memory");
#else
    auto *to = reinterpret_cast<uint32_t *>(resume_image_at_record(record));
    for (unsigned i = 0; i < 8; ++i) to[i] = from[i];
#endif
  }

  // 像を張ったあと窓表も貸与窓も公開し直されていなければ、像をそのまま MPU と影へ書き戻し、
  // caller_object をこのコアに張った object として覚える。世代が違えば false (呼び出し側が再計算する)。
  [[gnu::noinline]] static bool restore_unprivileged_resume(core_num core, uint32_t stack_rbar,
                                                            const resume_image &image,
                                                            uint32_t caller_object) {
    if (image.window_epoch != bounds_table::window_epoch()) return false;
    const uint32_t core_index = core.index();
    bounds_table::mark_programmed(caller_object, core_index);
    static_assert(offsetof(core_shadow, mpu_dirty) == offsetof(core_shadow, resume_epoch) + 4);
    uint32_t *shadow = &s_programmed_region[core_index].region[DYNAMIC_REGION_BASE].rbar;
#if defined(__ARM_ARCH_8M_MAIN__)
    // 2 region 分 (4 語) ずつ caller 保存レジスタだけで写し、影の後ろの 2 語
    // (resume_epoch・mpu_dirty = 0) も 1 度の STM で書く。
    register uint32_t w0 asm("r1") = stack_rbar;
    register uint32_t w1 asm("r2");
    register uint32_t w2 asm("r3");
    register uint32_t w3 asm("r12");
    const uint32_t *words = &image.stack_rlar;
    volatile uint32_t *mpu = &ppb::mpu->region_alias[0].rbar;
    asm volatile("ldm %[words]!, {r2, r3, r12}\n\t"
                 "stm %[mpu]!, {r1, r2, r3, r12}\n\t"
                 "stm %[shadow]!, {r1, r2, r3, r12}\n\t"
                 "ldm %[words]!, {r1, r2, r3, r12}\n\t"
                 "stm %[mpu], {r1, r2, r3, r12}\n\t"
                 "stm %[shadow]!, {r1, r2, r3, r12}\n\t"
                 "ldr r1, [%[words]]\n\t"
                 "movs r2, #0\n\t"
                 "stm %[shadow], {r1, r2}"
                 : "+r"(w0), "=&r"(w1), "=&r"(w2), "=&r"(w3), [words] "+&r"(words),
                   [mpu] "+&r"(mpu), [shadow] "+&r"(shadow)
                 :
                 : "memory", "cc");
#else
    const uint32_t words[10] = {stack_rbar,     image.stack_rlar, image.data_rbar, image.data_rlar,
                                image.mmio_rbar, image.mmio_rlar, image.grant_rbar, image.grant_rlar,
                                image.window_epoch, 0};
    for (unsigned i = 0; i < 4; ++i) {
      ppb::mpu->region_alias[i].rbar = words[2 * i];
      ppb::mpu->region_alias[i].rlar = words[2 * i + 1];
    }
    for (unsigned i = 0; i < 10; ++i) shadow[i] = words[i];
#endif
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
    svc_inline_cnt::count_mpu_writes(core_index, 8u);
#endif
    asm volatile("dsb" ::: "memory");
#if SHIZUKU_RP2350_SVC_INLINE_CNT && defined(__ARM_ARCH_8M_MAIN__)
    svc_inline_cnt::count_dsb(core_index);
#endif
    return true;
  }

private:
  static_assert(REGION_DATA == REGION_STACK + 1 && REGION_MMIO == REGION_STACK + 2 &&
                GRANT_REGION_INDEX == REGION_STACK + 3 && REGION_STACK == DYNAMIC_REGION_BASE);
  [[gnu::always_inline]] static inline void write_dynamic_regions(
      region_shadow *shadow, uint32_t stack_rbar, uint32_t stack_rlar, uint32_t data_rbar,
      uint32_t data_rlar, uint32_t mmio_rbar, uint32_t mmio_rlar, uint32_t grant_rbar,
      uint32_t grant_rlar, uint32_t epoch) {
#if defined(__ARM_ARCH_8M_MAIN__)
    register uint32_t w0 asm("r1") = stack_rbar;
    register uint32_t w1 asm("r2") = stack_rlar;
    register uint32_t w2 asm("r3") = data_rbar;
    register uint32_t w3 asm("r4") = data_rlar;
    register uint32_t w4 asm("r5") = mmio_rbar;
    register uint32_t w5 asm("r6") = mmio_rlar;
    register uint32_t w6 asm("r7") = grant_rbar;
    register uint32_t w7 asm("r12") = grant_rlar;
    register uint32_t w8 asm("lr") = epoch;
    // 影には 8 語に続けて resume_epoch と mpu_dirty = 0 も書く (DSB はこの後すぐ打つ)。
    asm volatile("stm %[mpu], {r1-r7, r12}\n\t"
                 "stm %[shadow]!, {r1-r7, r12, lr}\n\t"
                 "movs r1, #0\n\t"
                 "str r1, [%[shadow]]"
                 : [shadow] "+&r"(shadow), "+r"(w0)
                 : [mpu] "r"(&ppb::mpu->region_alias[0]), "r"(w1), "r"(w2), "r"(w3), "r"(w4),
                   "r"(w5), "r"(w6), "r"(w7), "r"(w8)
                 : "memory");
#else
    const uint32_t words[8] = {stack_rbar, stack_rlar, data_rbar, data_rlar,
                               mmio_rbar,  mmio_rlar,  grant_rbar, grant_rlar};
    for (unsigned i = 0; i < 4; ++i) {
      ppb::mpu->region_alias[i].rbar = words[2 * i];
      ppb::mpu->region_alias[i].rlar = words[2 * i + 1];
      shadow[i] = {words[2 * i], words[2 * i + 1]};
    }
    auto *tail = reinterpret_cast<uint32_t *>(shadow + 4);
    tail[0] = epoch;
    tail[1] = 0;
#endif
  }

  template <class Frame>
  static void switch_callee_protection(context_t &context, Frame &frame, uint32_t callee_id,
                                       bool privileged, uint32_t core) {
    (void)context;
    (void)frame;
    if (!privileged) ensure_object_window(callee_id, core);
  }

  [[gnu::always_inline]] static inline void switch_caller_protection(uint32_t caller_object,
                                                                     uint32_t core) {
    ensure_object_window(caller_object, core);
  }
};

// context_t のレイアウトは region 数・優先度 bit 数に依らないので、RP2350 の実体で代表して検査する。
using armv8m_rp2350 = armv8m<8, 4>;
// armv8m_ctx.S の .equ と一致させる (ズレたら文脈が黙って壊れる)。
#if UINTPTR_MAX == 0xFFFFFFFFu  // asm のオフセットは 32bit の実機の配置。host (64bit) では検査しない
static_assert(offsetof(armv8m_rp2350::context_t, sp) == 32,
              "context_t layout mismatch: sp offset (asm CTX_SP)");
static_assert(offsetof(armv8m_rp2350::context_t, exc_return) == 36,
              "context_t layout mismatch: exc_return offset (asm CTX_EXC_RETURN)");
static_assert(offsetof(armv8m_rp2350::context_t, fp) == 40,
              "context_t layout mismatch: fp offset (asm CTX_FP)");
static_assert(offsetof(armv8m_rp2350::context_t, psplim) == 104,
              "context_t layout mismatch: psplim offset (asm CTX_PSPLIM)");
static_assert(offsetof(armv8m_rp2350::context_t, control) == 108,
              "context_t layout mismatch: control offset (asm CTX_CONTROL)");
static_assert(offsetof(armv8m_rp2350::context_t, region_base) == 112,
              "context_t layout mismatch: region_base offset");
static_assert(offsetof(armv8m_rp2350::context_t, region_limit) == 116,
              "context_t layout mismatch: region_limit offset");
#endif
// 戻り口 (armv8m_ctx.S) が即値で埋め込んでいる ABI 定数との一致。
static_assert((uintptr_t)shizuku::primitive::RETURN == 2,
              "armv8m_ctx.S の return stub が撃つ番号と一致させること");
static_assert(shizuku::concepts::arch_requires<armv8m_rp2350>,
              "armv8m does not satisfy the arch concept");
static_assert(shizuku::protection_backend<armv8m_rp2350>,
              "armv8m must satisfy protection_backend");
static_assert(shizuku::protection_config_ok<armv8m_rp2350, true>,
              "armv8m must satisfy protection_config_ok<true>");
static_assert(armv8m_rp2350::HAS_OBJECT_PROTECTION == true);
static_assert(armv8m_rp2350::PROTECTION_GRANULE_BYTES == 32u);
static_assert(armv8m_rp2350::HAS_OBJECT_CODE_RANGE == false);
static_assert(armv8m_rp2350::HAS_OBJECT_USER_ENTRY == true);
static_assert(armv8m_rp2350::REBUILDS_UNPRIVILEGED_RESUME_FRAME == false);
static_assert(armv8m_rp2350::GRANT_ACCESS == shizuku::grant_access::READ_ONLY);
static_assert(armv8m_rp2350::GRANT_ROUNDS_OUTWARD == true);
static_assert(armv8m_rp2350::GRANT_CLEARED_BY_RESUME_FRAME == true);
static_assert(armv8m_rp2350::OBJECT_WINDOW_AT_RESUME == true);
static_assert(armv8m_rp2350::HAS_STACK_WINDOW == false);
static_assert(armv8m_rp2350::STACK_WINDOW_ALIGN == 32u);
static_assert(armv8m_rp2350::RESTRICT_UNPRIVILEGED_CREATE == false);

} // namespace archs
} // namespace shizuku
#endif // SHIZUKU_ARCHS_ARMV8M_HPP
