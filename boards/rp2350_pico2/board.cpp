#include "shizuku/kernel_services.hpp"
#include "hardware/clocks.h"
#include "hardware/timer.h"
#include "hardware/regs/addressmap.h"
#include "hardware/exception.h"
#include "hardware/irq.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/scb.h"
#include "hardware/structs/sio.h"
#include "hardware/dma.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/stdlib.h"
#include "arch/armv8m/armv8m.hpp"
#include "boards/rp2350_pico2/rp2350_pico2.hpp"
#include "boards/rp2350_pico2/boot_diag.hpp"
#include "chips/rp2350/chip.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/objects/usb_cdc.hpp"
#include "shizuku/panic_out.hpp"
#include "tusb.h"

// board は「どの ISA の上に居るか」を知っている層でもある (region を張る機構は
// arch 側)。ここだけの別名にして、上位のテンプレート引数とは混ぜない。
// SoC の定数 (メモリ地図)。SDK の XIP_BASE / SRAM_END と同じ値 (chips/rp2350/chip.hpp)。
using SOC_TYPE = shizuku::chips::rp2350::chip;
using ARCH_TYPE = shizuku::archs::armv8m<SOC_TYPE::kMpuRegionCount, SOC_TYPE::kNvicPriorityBits>;
// SDK 側の値との一致を固定する (値の出所は SDK マクロのまま、上書きされたら止まる)。
static_assert(PICO_LOWEST_IRQ_PRIORITY == SOC_TYPE::kPriorityLowest,
              "PICO_LOWEST_IRQ_PRIORITY differs from chips/rp2350 kPriorityLowest");

// ★GDB が同じ CDC を使っている間は診断を黙らせる (board.cpp の diag_printf)。
//   CDC をストリーム化すれば、この旗ごと要らなくなる。
static bool g_diag_quiet = false;

// リンカが置く「静的データの終端 = ヒープの先頭」。名前空間の中で宣言すると
// 名前が飾られて別物になるので、必ずファイル先頭で C リンケージとして宣言する。
extern "C" char __end__[];
// リンカが置く「ファーム本体の終端」。flash_fs.cpp と同じ名前を同じ理由で
// ファイルスコープの extern "C" として受ける。
extern "C" char __flash_binary_end;
#if PICO_COPY_TO_RAM
extern "C" char __ram_text_start__[], __ram_text_end__[];
extern "C" char __shizuku_rodata_start__[], __shizuku_rodata_end__[];
#endif
#include <cstdarg>
#include <cstdio>

// USB の割り込みハンドラ。フォールト報告を「割り込みが走れない状況でも」外へ
// 出すために、ポーリングで呼べる形で握っておく (board::init が拾う)。
static void (*g_usb_irq_poll)() = nullptr;

namespace shizuku {
namespace boards {

extern "C" void shizuku_kernel_task_kicked();

// ---- 猶予期間 (shizuku/quiescence.hpp) の機械語部分 ------------------------
// ★doorbell は 1 本だけ claim する。SIO_IRQ_BELL は全 doorbell 共通の 1 本の
//   IRQ なので exclusive で登録する (他の利用者が現れたら起動時に panic して分かる。
//   pico-sdk / cyw43-driver は doorbell を使っていない)。
namespace {
uint32_t g_quiesce_bell_bit = 0;

struct quiesce_port {
  static void enable(uint32_t) {
    // 優先度は PendSV と同じ最低: SVC / fault / PendSV を追い越さない。
    irq_set_priority(SIO_IRQ_BELL, SOC_TYPE::kPriorityLowest);
    irq_set_enabled(SIO_IRQ_BELL, true); // level 要求なので張り済みの bell は残る
  }
  static void ring() {
    // 2 つの書込みの間に PendSV で別コアへ移ると片方を叩き損ねるので区切る。
    const uint32_t saved = save_and_disable_interrupts();
    __dsb(); // 状態と要求番号の書込みを doorbell より先に届ける
    sio_hw->doorbell_out_set = g_quiesce_bell_bit;
    sio_hw->doorbell_in_set = g_quiesce_bell_bit;
    restore_interrupts(saved);
  }
  static void clear() {
    sio_hw->doorbell_in_clr = g_quiesce_bell_bit;
    __dsb(); // この後の要求番号の load より先に消す
  }
  static bool can_wait() {
    uint32_t ipsr, primask, basepri;
    asm volatile("mrs %0, ipsr" : "=r"(ipsr));
    asm volatile("mrs %0, primask" : "=r"(primask));
    asm volatile("mrs %0, basepri" : "=r"(basepri));
    return ipsr == 0 && (primask & 1u) == 0 && basepri == 0;
  }
  static uint64_t now_us() { return rp2350_pico2::time_us(); }
  static void relax() { tight_loop_contents(); }
  static void fail(const char *message) { rp2350_pico2::panic(message); }
};

// ack の前に、このコアの MPU に張ってある object の窓と貸与窓を公開中のものへ書き直す。
struct object_window_shadow {
  static void invalidate(uint32_t core) {
    ARCH_TYPE::object_image_refresh(core);
    shizuku_armv8m_refresh_grant_window();
  }
};

quiescence::domain<rp2350_pico2::QUIESCE_MODE, rp2350_pico2::CORE_COUNT, quiesce_port,
                   object_window_shadow>
    g_quiescence;

void quiesce_bell_irq() {
  g_quiescence.on_doorbell(shizuku::chips::rp2350::chip::core_id());
  // 同じ doorbell を task の依頼の知らせにも使う。余分に鳴っても応答が 1 回増えるだけで
  // (wait() の鳴らし直しと同じ)、猶予期間の論証は変わらない。
  shizuku_kernel_task_kicked();
}

// このコアを参加させる。版を読む最初の SVC より前 (init の中) で呼ぶこと。
void quiesce_init(uint32_t core) {
  if (core == 0 && g_quiesce_bell_bit == 0) {
    const int bell = ::multicore_doorbell_claim_unused(0b11, true);
    g_quiesce_bell_bit = 1u << bell;
    irq_set_exclusive_handler(SIO_IRQ_BELL, quiesce_bell_irq);
  }
  g_quiescence.join(core);
  // 前提 (猶予期間の論証) を起動時に確かめる。
  if (!(g_quiescence.joined() & (1u << core)) ||
      irq_get_priority(SIO_IRQ_BELL) != exception_get_priority(PENDSV_EXCEPTION) ||
      exception_get_priority(SVCALL_EXCEPTION) >= irq_get_priority(SIO_IRQ_BELL))
    rp2350_pico2::panic("quiescence: core did not join with the expected priority");
}
} // namespace

bool rp2350_pico2::quiesce() { return g_quiescence.synchronize(); }
} // namespace boards
} // namespace shizuku
// arch が object 窓の表を書き換えた後に呼ぶ (arch は board を知らないので C の名前で結ぶ)。
extern "C" void shizuku_armv8m_object_image_quiesce() {
  shizuku::boards::rp2350_pico2::quiesce();
}
namespace shizuku {
namespace boards {
uint32_t rp2350_pico2::quiesce_request() { return g_quiescence.request(); }
bool rp2350_pico2::quiesce_done(uint32_t ticket) { return g_quiescence.done(ticket); }
bool rp2350_pico2::quiesce_wait(uint32_t ticket) { return g_quiescence.wait(ticket); }
uint32_t rp2350_pico2::quiesce_joined() { return g_quiescence.joined(); }
bool rp2350_pico2::quiesce_priority_ok() {
  return irq_get_priority(SIO_IRQ_BELL) == exception_get_priority(PENDSV_EXCEPTION);
}

// task の眠りと補充のアラーム。TIMER1 をコアごとに 1 本使う (TIMER0 は pico-sdk の既定の alarm pool と
// cyw43 が使う)。割り込みは張ったコアの NVIC だけで有効にする。
extern "C" void shizuku_kernel_task_alarm_fired();
extern "C" void shizuku_kernel_irq_fired(uint32_t irq);

namespace {
void task_irq_entry() { shizuku_kernel_irq_fired(__get_current_exception() - 16u); }
} // namespace

bool rp2350_pico2::irq_attach(uint32_t irq) {
  if (irq_get_exclusive_handler(irq) != nullptr || irq_has_shared_handler(irq))
    return false;
  irq_mask(irq);
  irq_clear_pending(irq);
  irq_set_exclusive_handler(irq, task_irq_entry);
  return true;
}
void rp2350_pico2::irq_detach(uint32_t irq) { irq_remove_handler(irq, task_irq_entry); }
// ★irq_set_enabled は有効化のときに保留を消すので使わない (エッジの 1 回が失われる)。
[[gnu::noinline]] void rp2350_pico2::irq_mask(uint32_t irq) {
  nvic_hw->icer[irq / 32u] = 1u << (irq % 32u);
  __dsb();
  __isb();
}
[[gnu::noinline]] void rp2350_pico2::irq_unmask(uint32_t irq) {
  nvic_hw->iser[irq / 32u] = 1u << (irq % 32u);
}
void rp2350_pico2::irq_clear_pending(uint32_t irq) {
  nvic_hw->icpr[irq / 32u] = 1u << (irq % 32u);
}
// quiescence と同じ doorbell (相手コアだけに鳴らす)。
// ★noinline: 像に板の実装が残っていることをビルド時に検査する (tools/check_elf_symbols.py)。
[[gnu::noinline]] void rp2350_pico2::task_kick(uint32_t) {
  __dsb();
  sio_hw->doorbell_out_set = g_quiesce_bell_bit;
}
namespace {
void task_alarm_irq() {
  const uint32_t core = shizuku::chips::rp2350::chip::core_id();
  hw_clear_bits(&timer1_hw->intf, 1u << core);
  timer1_hw->intr = 1u << core;
  shizuku_kernel_task_alarm_fired();
}
void task_alarm_init(uint32_t core) {
  timer_hardware_alarm_claim(timer1_hw, core);
  irq_set_exclusive_handler(TIMER1_IRQ_0 + core, task_alarm_irq);
  hw_set_bits(&timer1_hw->inte, 1u << core);
  irq_set_enabled(TIMER1_IRQ_0 + core, true);
}
} // namespace

// time_us (TIMER0) の時刻 deadline_us に撃つ。0 は取り消し。
[[gnu::noinline]] void rp2350_pico2::task_alarm(uint64_t deadline_us) {
  const uint32_t core = shizuku::chips::rp2350::chip::core_id();
  if (deadline_us == 0) {
    timer1_hw->armed = 1u << core; // 書くと解除
    return;
  }
  const uint64_t now = rp2350_pico2::time_us();
  uint64_t delta = deadline_us > now ? deadline_us - now : 0;
  if (delta > 0x7fffffffu)
    delta = 0x7fffffffu; // 遠い締切は途中で 1 回起きて張り直す
  const uint32_t target = timer1_hw->timerawl + (uint32_t)delta;
  timer1_hw->alarm[core] = target;
  // 書く間に通り過ぎると約 71 分後まで撃たないので、その場で割り込みを立てる。
  if ((int32_t)(target - timer1_hw->timerawl) <= 0)
    hw_set_bits(&timer1_hw->intf, 1u << core);
}

void rp2350_pico2::init(uint32_t core) {
#if PICO_COPY_TO_RAM
  if (core == 0) shizuku_rp2350_boot_stage(31);
#endif
  if (core == 0) {
    // RAM ベクタテーブルは両コア共有: 登録は core0 の 1 回だけ
    // (exclusive 登録は二重登録で panic するため、core1 で再登録しない)。
    exception_set_exclusive_handler(SVCALL_EXCEPTION, shizuku_armv8m_svc_handler);
    exception_set_exclusive_handler(PENDSV_EXCEPTION,
                                    shizuku_armv8m_pendsv_entry);
    exception_set_exclusive_handler(SYSTICK_EXCEPTION,
                                    shizuku_armv8m_systick_entry);
    // ★無言で固まらせないための最後の砦。ここを用意していなかったせいで、
    //   スタック枯渇 → HardFault → USB ごと停止 → 書き込みもできない、という
    //   一番情報の少ない壊れ方をした (PORT §7 が最初に用意しろと書いている項目)。
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION,
                                    shizuku_armv8m_fault_entry);
    // ★スタック下限違反や MPU 違反は本来「設定可能な優先度を持つ例外」なので、
    //   有効にしておけば HardFault へ落ちない。HardFault は優先度 -1 で**あらゆる
    //   割り込みを止める**ため、そこから USB へ何かを出すことが構造的にできない。
    //   有効化して優先度を USB より下に置けば、報告中も USB 割り込みが走れる。
    exception_set_exclusive_handler(MEMMANAGE_EXCEPTION,
                                    shizuku_armv8m_fault_entry);
    exception_set_exclusive_handler(BUSFAULT_EXCEPTION,
                                    shizuku_armv8m_fault_entry);
    exception_set_exclusive_handler(USAGEFAULT_EXCEPTION,
                                    shizuku_armv8m_fault_entry);
  }
  // ★このコアを「止められる側」として仕込む。FIFO 割り込みのハンドラは RAM に
  //   置かれており、止められている間 flash を 1 バイトも読まない。
  //   ★★**両方のコアで呼ぶ** (2026-08-24 修正)。以前は `core != 0` で core1
  //     だけ登録していたが、`flash_safe_execute()` が見るのは「**自分ではない
  //     方**のコアが victim 登録済みか」(pico_flash/flash.c:184)。core0 を
  //     登録しないと、**core1 から flash を書けない** —
  //     `assert(false)` (flash.c:190) で止まる。実際 OTA の受信スレッドが
  //     core1 に乗って踏んだ (`[PANIC] core=1 thread=8`)。bonding の書き込みが
  //     動いていたのは、それが core0 の BLE スレッドで走っていたからにすぎない。
  //   ★どちらのコアが書いても、書いている間もう片方は止まる (数十ms/セクタ)。
  //     それは flash 書き込みの性質そのものなので、コアの選び方では消せない。
  ::multicore_lockout_victim_init();
  // ★DebugMonitor (例外番号 12) は pico-sdk の exception_number に無いので、
  //   RAM ベクタへ直に据える。ベクタは両コア共有なので登録は core0 の 1 回だけ。
  if (core == 0) {
    ((void (**)())scb_hw->vtor)[12] = shizuku_armv8m_debugmon_entry;
  }
  // 優先度は banked なので各コアで設定する。SVC 最優先 = プリミティブの原子性、
  // PendSV 最低 = 全 IRQ が捌けてからのスレッド切替 (DESIGN §14.5.1)。
  // ★この順序が 1 コア内の相互排除を無償で与える (DESIGN §14.5.1)。
  //   syscall 最優先 → その中ではタイマにも切替にも割り込まれない。
  //   切替は最低優先度なので、ハンドラを抜けるまで走らない。
  exception_set_priority(SVCALL_EXCEPTION, SOC_TYPE::kPrioritySvc);
  exception_set_priority(SYSTICK_EXCEPTION, SOC_TYPE::kPrioritySysTick);
  exception_set_priority(PENDSV_EXCEPTION, SOC_TYPE::kPriorityLowest);
#if PICO_COPY_TO_RAM
  if (core == 0) shizuku_rp2350_boot_stage(32);
#endif
  protection_init(); // region は per-core banked なので各コアで張る
#if PICO_COPY_TO_RAM
  if (core == 0) shizuku_rp2350_boot_stage(33);
#endif

  // ---- 落ちたときに必ず声が出るようにする -------------------------------
  // ★診断が届くかどうかは優先度で決まる。報告している最中に USB の割り込みが
  //   走れなければ、書いた文字はデバイスの中に留まったまま出て行かない。
  //   そこで USB を上げ (0x20)、フォールト例外はそれより下 (0x80) に置く。
  //   こうすると報告中も USB が動けるので、**落ちた事実と場所が必ず外へ出る**。
  irq_set_priority(USBCTRL_IRQ, SOC_TYPE::kPriorityUsbCtrl);
  // 落ちたときに自分で回せるよう、USB の割り込みハンドラを控えておく。
  g_usb_irq_poll = (void (*)())irq_get_exclusive_handler(USBCTRL_IRQ);
  // ★DebugMon はフォールトより**下**に置く。デバッグ中に落ちたら、デバッグより
  //   先に落ちたことを報告できないと原因が分からなくなる。
  //   優先度はシステムハンドラ優先度レジスタ (SHPR) の 12 番目。
  ((volatile uint8_t *)(uintptr_t)0xE000ED18u)[12 - 4] = SOC_TYPE::kPriorityDebugMon;
  exception_set_priority(MEMMANAGE_EXCEPTION, SOC_TYPE::kPriorityFault);
  exception_set_priority(BUSFAULT_EXCEPTION, SOC_TYPE::kPriorityFault);
  exception_set_priority(USAGEFAULT_EXCEPTION, SOC_TYPE::kPriorityFault);
  // 設定可能なフォールトを有効化する (無効のままだと全部 HardFault へ落ちて
  // 優先度 -1 になり、上の工夫が効かなくなる)。SHCSR の該当ビット。
  scb_hw->shcsr |= (1u << 16) | (1u << 17) | (1u << 18); // MEM/BUS/USG FAULTENA

  quiesce_init(core); // 版を読む最初の SVC より前に参加する
  task_alarm_init(core);
}

// ★どこに何を張るかは board の知識 (SoC のメモリ地図を知っているのはここだけ)。
//   狙いは 2 つ:
//     (i)  データを実行させない / コードを書き換えさせない (W^X)
//     (ii) region の外を特権だけに閉じる (PRIVDEFENA) — 単一アドレス空間で
//          「カーネル空間」を作る唯一の方法 (DESIGN §11.1)
//   ★静的データ (.bss/.data) は region の外に落ちる。つまり**非特権オブジェクトは
//     自分のグローバルに触れない**。これは事故ではなく設計で、オブジェクトの状態は
//     ヒープ上 (= region1) に置けという圧力になる (§11.2.2)。
void rp2350_pico2::protection_init() {
  // region0: **ファーム本体の範囲だけ** = 読み+実行のみ。
  // ★★以前は XIP 全域を張っていたので、非特権オブジェクトが flash_fs の
  //   データ領域 (ファーム末尾〜flash 終端) もポインタ計算だけで読めた
  //   (docs/record/kernel_v2_record.typ Q8)。ファームのコードは誰が実行するにも
  //   読めて当然だが、ファイルの中身は**それを開いた者だけ**が読めるべきなので、
  //   region0 はコード範囲だけに絞り、ファイルの中身は
  //   GRANT_REGION (§11.3 / Q8) で対象オブジェクトへ動的に開く。
#if PICO_COPY_TO_RAM
  // SDK copy_to_ram: 公開コードの実行先だけを開く。.data / SVC / 台帳は含めない。
  // SDK の .text 終端は 4B 整列なので、次の .data と重ならないようリンカ側で 32B に揃える。
  const uintptr_t code_start = (uintptr_t)__ram_text_start__;
  const uintptr_t code_end = (uintptr_t)__ram_text_end__ - 1u;
  ARCH_TYPE::region_set(0, code_start, code_end, ARCH_TYPE::ACCESS_RO_ALL,
                        false, 0);
#else
  const uintptr_t code_end =
      ((uintptr_t)&__flash_binary_end + 31u) & ~(uintptr_t)31;
  ARCH_TYPE::region_set(0, SOC_TYPE::kXipBase, code_end, ARCH_TYPE::ACCESS_RO_ALL,
                        false, 0);
#endif
  // Region 1: SRAM 全域 RW は撤廃。SRAM は PRIVDEFENA (特権 RWX, 非特権 None) に委ね、
  // 非特権オブジェクトには Region 4(Stack), 5(Data), 6(MMIO), 7(貸与) を動的に張る。
  for (uint32_t index = 1; index < SOC_TYPE::kMpuRegionCount; ++index)
    ARCH_TYPE::region_disable(index);
#if PICO_COPY_TO_RAM
  // flash 時と同じ定数の読取り権を維持する。可変データや .time_critical は窓の外。
  if ((uintptr_t)__shizuku_rodata_end__ > (uintptr_t)__shizuku_rodata_start__)
    ARCH_TYPE::region_set(ARCH_TYPE::REGION_BOARD_FIXED, (uintptr_t)__shizuku_rodata_start__,
                         (uintptr_t)__shizuku_rodata_end__ - 1u,
                         ARCH_TYPE::ACCESS_RO_ALL, true, 0);
#endif
  ARCH_TYPE::protection_enable();
}

uintptr_t rp2350_pico2::unprivileged_floor() {
  return ((uintptr_t)__end__ + 31u) & ~(uintptr_t)31; // region1 の先頭と同じ
}

uint32_t rp2350_pico2::cycles_per_us() {
  // 実クロックから毎回引く (クロックを変えても追従する。PORT §2.3)。
  return (uint32_t)(::clock_get_hz(clk_sys) / 1000000u);
}

void rp2350_pico2::diag_printf(const char *format, ...) {
  // ★GDB が同じ CDC を使っている間は黙る。人間向けの文字を混ぜると相手の
  //   プロトコルが壊れる (CDC をストリーム化すれば、この旗は消える)。
  if (g_diag_quiet)
    return;
  // ★1 行をコアごとのバッファに整形してから、行単位で排他して書く。
  static char lines[2][384];
  const auto state = shizuku::kernel_services::irq_save();
  char *line = lines[shizuku::chips::rp2350::chip::core_id()];
  va_list args;
  va_start(args, format);
  int length = ::vsnprintf(line, sizeof(lines[0]), format, args);
  va_end(args);
  if (length > (int)sizeof(lines[0]) - 1)
    length = (int)sizeof(lines[0]) - 1;
  if (length > 0)
    objects::usb_cdc_diag_write_line(line, (uint32_t)length);
  shizuku::kernel_services::irq_restore(state);
}

void rp2350_pico2::diag_drain() {
  objects::usb_cdc_flush(0);
  ::sleep_ms(2);
}

void rp2350_pico2::panic(const char *message) {
  ::panic("%s", message);
}

// ---- panic の報告 ------------------------------------------------------------
// 入ったら割込みを止め、最後まで開けない。だから例外の中でもスレッドモードでも同じ動きになる。
// sleep は使わない (例外の中の sleep は SDK が panic にするので、panic が入れ子になる)。
static panic_gate g_panic_gate;
[[noreturn]] static void panic_halt() {
  objects::usb_cdc_panic_end();
  // ★焼き直し (picotool のリセット要求) に応えられるよう、USB だけは手で回し続ける。
  while (true)
    objects::usb_cdc_panic_poll();
}
// 本文を出すコアだけが戻る。
static void panic_enter() {
  (void)::save_and_disable_interrupts();
  switch (g_panic_gate.enter(shizuku::chips::rp2350::chip::core_id())) {
  case panic_gate::entry::FIRST:
    objects::usb_cdc_panic_begin();
    return;
  case panic_gate::entry::NESTED: {
    static const char again[] = "\n[PANIC] panicked again while reporting\n";
    objects::usb_cdc_panic_write(again, sizeof(again) - 1u);
    panic_halt();
  }
  case panic_gate::entry::STOP:
    break;
  }
  while (true) {
  }
}
static void panic_vprintf(const char *format, va_list args) {
  static char line[384];
  if (g_diag_quiet)
    return;
  int length = ::vsnprintf(line, sizeof(line), format, args);
  if (length > (int)sizeof(line) - 1)
    length = (int)sizeof(line) - 1;
  if (length > 0)
    objects::usb_cdc_panic_write(line, (uint32_t)length);
}
static void panic_printf(const char *format, ...) {
  va_list args;
  va_start(args, format);
  panic_vprintf(format, args);
  va_end(args);
}

// 相手のコアを止める。割込み禁止で固まっていれば答えないので、待ちは上限つき。
static volatile bool g_panic_other_stopped = false;
static void panic_lockout() {
  g_panic_other_stopped = ::multicore_lockout_start_timeout_us(100000);
}
static bool panic_stop_other_core();

// ★assert の本文も panic と同じ口から出す。newlib の既定 __assert_func は
//   fiprintf で一気に書いてから abort するので、CDC が満杯だと途中で捨てられ、
//   ファイル名の途中で切れる — これで実機の原因究明が二度止まった (2026-08-24)。
[[noreturn]] static void panic_report(const void *entry_sp, const char *fmt, va_list args);
[[noreturn]] static void panic_report_text(const void *entry_sp, const char *fmt, ...) {
  va_list args;
  va_start(args, fmt);
  panic_report(entry_sp, fmt, args);
}
extern "C" [[noreturn]] void __assert_func(const char *file, int line,
                                           const char *func,
                                           const char *expression) {
  panic_enter();
  panic_printf("\n[ASSERT] %s\n", expression ? expression : "(no expression)");
  panic_printf("[ASSERT] file %s\n", file ? file : "(no file)");
  panic_printf("[ASSERT] line %d\n", line);
  panic_printf("[ASSERT] func %s\n", func ? func : "(no func)");
  panic_report_text(__builtin_frame_address(0), "assertion failed");
}

// ★configs/pico_config_extra_headers.h.in の PICO_PANIC_FUNCTION から呼ばれる。
//   既定の panic() (pico_sdk の pico_platform_panic/panic.c) はメッセージを
//   出すだけで bkpt #0 に落ち、呼び出し元も系の状態も残らない。ここでは
//   「誰が (コア・スレッド)」「スタックに積まれた戻り先の並び (簡易
//   バックトレース)」まで診断へ残してから、自前で割り込みを止めて完全に
//   停止する。
//   ★★★既定 (stdio_init_all を呼んだ構成) は puts では死なずに後段の
//   vprintf だけ固まることがある — pico-sdk 自身が panic.c に書いている通り
//   print_mutex が未初期化だと起き得る罠で、stdio_init_all を呼ばずに
//   usb_cdc_init だけで組んでいるこのリポジトリでは尚更ありうる。
//   PICO_PANIC_FUNCTION を定義した時点で panic.c はその経路
//   (puts/vprintf を含む #else 分岐) を通らなくなるので、ここでは踏まない
//   (本文は vsnprintf で整形し、stdio を通さずに出す)。
//   ★止め方は panic() の既定 (bkpt #0) に**乗らない**。DEMCR.MON_EN は
//   GDB stub が起動時に立てっぱなしなので (gdb_stub.cpp)、bkpt は
//   デバッガが繋がっていなくても DebugMonitor に捕まる — すると
//   「そのスレッドだけ止めて他は継続する」という通常の debug_dispatch の
//   挙動になってしまい、panic の「系ごと止める」という意味が壊れる。
//   ここでは割り込みそのものを cpsi で落としてから無限ループするので、
//   DebugMonitor の入口にすら来ない。
extern "C" [[noreturn]] void shizuku_panic_dump(const char *fmt, ...) {
  // ★プロローグで潰れる前に、できるだけ早く SP を拾っておく。panic() 自身は
  //   `push {lr}; bl shizuku_panic_dump` という素の asm なので、押した lr
  //   (panic() を呼んだ側の戻り先) は __builtin_return_address では取れない
  //   — スタック上を直接探すしかない (下のバックトレース走査で拾う)。
  void *entry_sp;
  asm volatile("mov %0, sp" : "=r"(entry_sp));

  panic_enter();
  va_list args;
  va_start(args, fmt);
  panic_report(entry_sp, fmt, args);
}

[[noreturn]] static void panic_report(const void *entry_sp, const char *fmt, va_list args) {
  const uint32_t core = shizuku::chips::rp2350::chip::core_id();
  // ★kernel_instance がまだ組み立てられていない起動の最初期でも呼ばれ得る。
  //   current_thread_id() は配列参照をしない (m_current[core] を読むだけ) ので、
  //   その段階で呼んでも安全。
  const uint32_t thread = kernel_instance.current_thread_id();
  panic_printf("\n[PANIC] core=%lu thread=%lu\n", (unsigned long)core, (unsigned long)thread);
  if (fmt)
    panic_vprintf(fmt, args);
  panic_printf("\n");

  // ★簡易バックトレース。フレームポインタは維持していない (Thumb の既定) ので
  //   厳密な巻き戻しはできないが、通り抜けてきた bl の戻り先はスタック上に
  //   (Thumb なので bit0=1 で) 転がっている。フラッシュのコード範囲に見える
  //   語だけを「たぶんここを通った」として拾う — 判定を厳しくして見落とすより、
  //   多めに出して addr2line にかけてもらう方を選ぶ。
  panic_printf("[PANIC] possible return addresses (stack scan, addr2line these):\n");
  const uintptr_t code_start = shizuku::chips::rp2350::chip::kXipBase;
  const uintptr_t code_end = (uintptr_t)&__flash_binary_end;
  const uintptr_t scan = (uintptr_t)entry_sp & ~(uintptr_t)3;
  constexpr uint32_t SCAN_WORDS = 256; // 1KiB ぶん (スレッドスタックは 4KiB)。
  constexpr uint32_t SHOW_MAX = 24;    // 出しすぎない。
  uint32_t shown = 0;
  // 例外のスタックは SRAM の端にある。端を越えて読むと、報告の途中でまた落ちる。
  for (uint32_t index = 0; index < SCAN_WORDS && shown < SHOW_MAX && scan + index * 4 < SRAM_END;
       ++index) {
    const uint32_t word = ((const uint32_t *)scan)[index];
    if ((word & 1u) == 1u && (word - 1u) >= code_start &&
        (word - 1u) < code_end) {
      panic_printf("  sp+%-4lu %08lx\n", (unsigned long)(index * 4), (unsigned long)word);
      ++shown;
    }
  }
  panic_printf("[PANIC] stopping the other core\n");
  // ★★不変条件が壊れたカーネルの上で、もう一方のコアが何ごとも無かったように
  //   動き続けるのは panic の意味そのものを壊すので、系全体を止める (I-9 / D12)。
  if (!panic_stop_other_core())
    panic_printf("[PANIC] the other core did not answer\n");
  if (g_panic_gate.panicked(core ^ 1u))
    panic_printf("[PANIC] the other core panicked too\n");
  panic_printf("[PANIC] halting (only USB is still served)\n");
  panic_halt();
}

// ★もう一方のコアを起こす。起こされた側の入口は「自分で BOARD::init(core) を
//   呼んでからスレッドモードへ移る」責任を持つ — 優先度・MPU・SysTick は
//   per-core banked なので、起こす側から設定してやることができない。
//   ★pico-sdk の multicore_launch_core1 は core1 に自前のスタックを与えて C 関数を
//     呼ばせる。そのスタックは**起動の足場**にすぎず、スレッドとしてのスタックは
//     オブジェクトランドから借りたものへ移る (D18)。
void rp2350_pico2::diag_mute(bool quiet) { g_diag_quiet = quiet; }

void rp2350_pico2::launch_core(void (*entry)()) {
  ::multicore_launch_core1(entry);
}

// ★止め方は「イベントを送って相手をブロックさせる」。pico-sdk の lockout は
//   SIO の FIFO 割り込みで相手を**今やっていることから引き剥がし**、RAM 上に
//   置かれたハンドラの中で待たせる。割り込みで引き剥がすところが要点で、
//   「相手が自分から確認しに来るのを待つ」形にすると、相手が flash 上のコードを
//   回している間は永久に来ない。
//   ★被害者側の仕込み (multicore_lockout_victim_init) は init() で**両コア**が行う
//     (片方だけだと、登録されていない側を相手にする flash 書き込みが assert する)。
// ★「2 コア構成か」をビルド旗で判定しない。**実際に起きているかを実行時に見る** —
//   起こす前に呼ばれても、1 コア構成でも、同じコードで正しく振る舞う
//   (旗で分けると「旗は立っているがまだ起きていない」瞬間に固まる)。
static bool g_parked = false;
// ★入れ子にできるようにする。「外側で 1 回だけ呼ぶよう気をつける」形にすると、
//   いつか必ず 1 本落とす (落とすと相手が止まったまま戻らない)。数えておけば、
//   1 ページごとに呼ぼうが 1 操作でまとめて囲もうが、実際に止まるのは 1 回で済む。
static uint32_t g_park_depth = 0;
// ★止める側は同時に 1 コアだけ。**2 コアが互いを止めようとすると即デッドロック**
//   する (どちらも相手の応答を待つ)。錠を取ってから止めるので、負けた側は
//   相手に止められて待ち、解放後に自分の番になる — 待ちは相手の操作 1 つぶんで有界。
static volatile uint32_t g_park_lock = 0;

void rp2350_pico2::park_other_cores() {
  if (g_park_depth++ != 0)
    return; // 既に止めてある (入れ子)
  const uint32_t other = shizuku::chips::rp2350::chip::core_id() == 0 ? 1u : 0u;
  if (!::multicore_lockout_victim_is_initialized(other))
    return; // 相手はまだ居ない = 止めるものが無い
  while (!ARCH_TYPE::cas32(&g_park_lock, 0u, 1u)) {
  }
  ::multicore_lockout_start_blocking();
  g_parked = true;
}

// 止まった (または、もう止まっている) なら true。
static bool panic_stop_other_core() {
  const uint32_t core = shizuku::chips::rp2350::chip::core_id();
  if (g_panic_gate.panicked(core ^ 1u) || g_park_depth != 0 ||
      !::multicore_lockout_victim_is_initialized(core ^ 1u))
    return true;
  if (__get_current_exception() != 0) {
    panic_lockout();
    return g_panic_other_stopped;
  }
  // SDK の上限つきの待ちは、例外の外ではアラームの割込みを当てにして WFE で眠る。相手が固まって
  // いると起きられないので、例外の中 (時計を見て回る) で呼ぶ。task アラームの割込みを借り、
  // ほかの割込みと切替えを全部塞いでから、この 1 本だけを通す。
  const uint32_t irq = TIMER1_IRQ_0 + core;
  for (uint32_t word = 0; word < (NUM_IRQS + 31u) / 32u; ++word)
    nvic_hw->icer[word] = ~0u;
  ARCH_TYPE::timer_cancel();
  scb_hw->icsr = M33_ICSR_PENDSVCLR_BITS | M33_ICSR_PENDSTCLR_BITS;
  ((void (**)())scb_hw->vtor)[16u + irq] = panic_lockout;
  nvic_hw->iser[irq / 32u] = 1u << (irq % 32u);
  nvic_hw->ispr[irq / 32u] = 1u << (irq % 32u);
  __dsb();
  asm volatile("cpsie i\nisb\ncpsid i\nisb" ::: "memory");
  return g_panic_other_stopped;
}

void rp2350_pico2::resume_other_cores() {
  if (g_park_depth == 0)
    return; // 対になっていない呼び出し (何もしない)
  if (--g_park_depth != 0)
    return; // まだ外側が握っている
  if (!g_parked)
    return;
  g_parked = false;
  ::multicore_lockout_end_blocking();
  ARCH_TYPE::store_release32(&g_park_lock, 0u);
}

// ★転送幅は「揃っていれば 32bit、でなければ 8bit」。揃っていない場所へ 32bit で
//   投げると転送そのものがずれるので、幅を上げるのは条件が揃ったときだけ。
void rp2350_pico2::dma_copy(int channel, const void *from, void *to,
                            uint32_t bytes) {
  const bool wide = ((uintptr_t)from % 4 == 0) && ((uintptr_t)to % 4 == 0) &&
                    (bytes % 4 == 0);
  dma_channel_config config = ::dma_channel_get_default_config(channel);
  ::channel_config_set_transfer_data_size(
      &config, wide ? DMA_SIZE_32 : DMA_SIZE_8);
  ::channel_config_set_read_increment(&config, true);
  ::channel_config_set_write_increment(&config, true);
  ::dma_channel_configure(channel, &config, to, from,
                          wide ? bytes / 4 : bytes, true);
}

int rp2350_pico2::dma_claim() { return ::dma_claim_unused_channel(false); }

uint64_t rp2350_pico2::time_us() {
#if PICO_COPY_TO_RAM
  // pico-sdk timer_time_us_64 と同じ high/low/high の読み方。SDK の関数を呼ばない。
  uint32_t hi = timer_hw->timerawh;
  for (;;) {
    const uint32_t lo = timer_hw->timerawl;
    const uint32_t next_hi = timer_hw->timerawh;
    if (hi == next_hi) return (static_cast<uint64_t>(hi) << 32) | lo;
    hi = next_hi;
  }
#else
  return ::time_us_64();
#endif
}
bool rp2350_pico2::try_time_us(uint64_t &out) {
  for (unsigned attempt = 0; attempt < 4; ++attempt) {
    const uint32_t hi1 = timer_hw->timerawh;
    const uint32_t lo = timer_hw->timerawl;
    const uint32_t hi2 = timer_hw->timerawh;
    if (hi1 == hi2) {
      out = (static_cast<uint64_t>(hi1) << 32) | lo;
      return true;
    }
  }
  return false;
}

// ★掴んだチャネルを返す。接続を畳めるようにするために要る (無いとチャネルが
//   漏れ、詰まった接続を外す手段も無くなる)。呼ぶ側が「もう転送中でない」
//   ことを保証してから呼ぶこと。
void rp2350_pico2::dma_release(int channel) {
  if (channel >= 0)
    ::dma_channel_unclaim((uint)channel);
}

bool rp2350_pico2::dma_busy(int channel) {
  return ::dma_channel_is_busy(channel);
}

} // namespace boards
} // namespace shizuku
