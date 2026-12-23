#include "shizuku/kernel_services.hpp"
#include "hardware/timer.h"
#include <cstdarg>
#include <cstdio>
#include "hardware/clocks.h"
#include "hardware/dma.h"
#include "hardware/exception.h"
#include "hardware/irq.h"
#include "hardware/structs/systick.h"
#if defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
#include "hardware/structs/watchdog.h"
#include "hardware/watchdog.h"
#endif
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/platform.h"
#include "pico/stdlib.h"
#include "arch/armv6m/armv6m.hpp"
#include "boards/rp2040_pico_w/rp2040_pico_w.hpp"
#include "boards/rp2040_pico_w/task_alarm.hpp"
#include "hardware/structs/nvic.h"
#include "hardware/structs/timer.h"
#include "chips/rp2040/chip.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/objects/usb_cdc.hpp"
#include "shizuku/panic_out.hpp"
#include "tusb.h"
extern "C" char __end__[];
extern "C" char __flash_binary_end;
extern "C" char __data_start__[];
extern "C" char __data_end__[];
#if defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
#include "hardware/structs/watchdog.h"
#include "pico/bootrom.h"
#include "shizuku/objects/usb_cdc.hpp"
namespace {
struct selftest_fault_t {
  uint32_t magic, phase, count;
  uint32_t r0, r1, r2, r3, r12, lr, pc, xpsr;
  uint32_t exc_return, control, ipsr;
  uint32_t tick_pc, tick_lr, tick_xpsr, tick_hits, tick_stage, arg;
  uint32_t progress_magic, progress_stage, progress_a, progress_b;
  uint32_t tick_psp, tick_control, tick_frame, tick_frame_uses_psp;
};
volatile selftest_fault_t __uninitialized_ram(g_st_fault);
constexpr uint32_t kStFaultMagic = 0x53544654u; // "STFT"
constexpr uint32_t kStProgressMagic = 0x53545047u; // "STPG"
}
// 停止箇所の最後の進捗を、watchdog リセットをまたいで読めるように scratch レジスタへ
// 焼く (SRAM ではなく、USB/割込みが死んでいても書ける独立したレジスタ)。
extern "C" void shizuku_selftest_progress_mark(uint32_t stage, uint32_t a, uint32_t b) {
  const uint32_t run_id = a >> 8;
  if (g_st_fault.magic != kStFaultMagic) {
    g_st_fault.magic = kStFaultMagic;
    g_st_fault.phase = 0;
    g_st_fault.count = 0;
    g_st_fault.tick_hits = 0;
  } else if (run_id != 0 &&
             (g_st_fault.progress_a >> 8) != run_id) {
    g_st_fault.phase = 0;
    g_st_fault.count = 0;
    g_st_fault.tick_hits = 0;
  }
  // Preserve the latest checkpoint outside scratch[0..3] as the crash recorder
  // uses those registers for a fault snapshot.
  g_st_fault.progress_magic = 0;
  g_st_fault.progress_stage = stage;
  g_st_fault.progress_a = a;
  g_st_fault.progress_b = b;
  __asm volatile("dmb" ::: "memory");
  g_st_fault.progress_magic = kStProgressMagic;
  watchdog_hw->scratch[0] = 0x53505247u; // "SPRG"
  watchdog_hw->scratch[1] = stage;
  watchdog_hw->scratch[2] = a;
  watchdog_hw->scratch[3] = b;
}
namespace {
// fault と SysTick 標本の記録。watchdog リセットをまたいで残す (scratch は満杯)。
// 割込みは止めたまま、USB を手で回して待ってから BOOTSEL へ移る。
[[noreturn]] void selftest_progress_panic_pump(uint32_t ms) {
  static const char text[] = "\n[SELFTEST_PROG] panic, resetting to BOOTSEL\n";
  shizuku::objects::usb_cdc_panic_write(text, sizeof(text) - 1u);
  shizuku::objects::usb_cdc_panic_end();
  const uint32_t start = time_us_32();
  while (time_us_32() - start < ms * 1000u)
    shizuku::objects::usb_cdc_panic_poll();
  reset_usb_boot(0, 0);
  for (;;) {}
}
} // namespace
extern "C" void shizuku_selftest_fault_enter(const uint32_t *frame, uint32_t exc_return, uint32_t control) {
  if (g_st_fault.magic != kStFaultMagic) {
    g_st_fault.magic = kStFaultMagic;
    g_st_fault.count = 0;
    g_st_fault.tick_hits = 0;
  }
  uint32_t ipsr;
  __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
  g_st_fault.phase = 1;
  g_st_fault.count = g_st_fault.count + 1u;
  g_st_fault.r0 = frame[0]; g_st_fault.r1 = frame[1]; g_st_fault.r2 = frame[2];
  g_st_fault.r3 = frame[3]; g_st_fault.r12 = frame[4]; g_st_fault.lr = frame[5];
  g_st_fault.pc = frame[6]; g_st_fault.xpsr = frame[7];
  g_st_fault.exc_return = exc_return; g_st_fault.control = control; g_st_fault.ipsr = ipsr;
}
extern "C" void shizuku_selftest_fault_leave() { g_st_fault.phase = 2; }
extern "C" void shizuku_selftest_fault_phase(uint32_t phase, uint32_t arg) {
  g_st_fault.phase = phase;
  g_st_fault.arg = arg;
}
extern "C" void shizuku_selftest_tick_sample(const uint32_t *frame) {
  if (get_core_num() != 0) return;
  if (g_st_fault.magic != kStFaultMagic) {
    g_st_fault.magic = kStFaultMagic;
    g_st_fault.count = 0;
    g_st_fault.phase = 0;
    g_st_fault.tick_hits = 0;
  }
  g_st_fault.tick_pc = frame[6];
  g_st_fault.tick_lr = frame[5];
  g_st_fault.tick_xpsr = frame[7];
  g_st_fault.tick_stage = watchdog_hw->scratch[1];
  uint32_t current_psp;
  __asm volatile("mrs %0, PSP" : "=r"(current_psp));
  const bool frame_uses_psp = current_psp == (uintptr_t)frame;
  const uint32_t stack_align = (frame[7] >> 9) & 1u;
  // SysTick supplies a frame from PSP for Thread mode and MSP for Handler mode.
  // Record the interrupted thread's pre-exception PSP (or the current PSP if a
  // higher-priority handler was sampled) and the saved CONTROL for this thread.
  g_st_fault.tick_psp = frame_uses_psp
                            ? (uint32_t)(uintptr_t)frame + 32u + stack_align * 4u
                            : current_psp;
  g_st_fault.tick_control = shizuku::kernel_instance.current_context()->control;
  g_st_fault.tick_frame = (uint32_t)(uintptr_t)frame;
  g_st_fault.tick_frame_uses_psp = frame_uses_psp ? 1u : 0u;
  g_st_fault.tick_hits = g_st_fault.tick_hits + 1u;
}
extern "C" bool shizuku_selftest_fault_read(uint32_t *out) {
  if (g_st_fault.magic != kStFaultMagic) return false;
  out[0] = g_st_fault.phase; out[1] = g_st_fault.count;
  out[2] = g_st_fault.pc; out[3] = g_st_fault.lr; out[4] = g_st_fault.xpsr;
  out[5] = g_st_fault.r0; out[6] = g_st_fault.r1; out[7] = g_st_fault.r2; out[8] = g_st_fault.r3;
  out[9] = g_st_fault.exc_return; out[10] = g_st_fault.control; out[11] = g_st_fault.ipsr;
  out[12] = g_st_fault.tick_pc; out[13] = g_st_fault.tick_lr; out[14] = g_st_fault.tick_xpsr;
  out[15] = g_st_fault.tick_hits; out[16] = g_st_fault.tick_stage; out[17] = g_st_fault.arg;
  out[18] = g_st_fault.progress_magic; out[19] = g_st_fault.progress_stage;
  out[20] = g_st_fault.progress_a; out[21] = g_st_fault.progress_b;
  out[22] = g_st_fault.tick_psp; out[23] = g_st_fault.tick_control;
  out[24] = g_st_fault.tick_frame; out[25] = g_st_fault.tick_frame_uses_psp;
  g_st_fault.magic = 0;
  return true;
}
#endif
// SoC の定義 (メモリ地図・優先度・MPU 数)。値は chips/rp2040/chip.hpp が持つ。
using SOC = shizuku::chips::rp2040::chip;
extern "C" void shizuku_kernel_task_alarm_fired();
extern "C" void shizuku_kernel_irq_fired(uint32_t irq);
namespace shizuku::boards {
// ---- task の眠り・補充のアラームと IRQ の受付 --------------------------------
// TIMER の alarm はコアと同じ番号 (0 / 1) を使う。2 は cyw43 の async_context が空きから取り、
// 3 は pico-sdk の既定の alarm pool (USB CDC の 1ms タスク) が使う。0 と 1 は core0 の init で
// まとめて claim し、後から空きを探す利用者に取られないようにする。
namespace {
void task_irq_entry() { shizuku_kernel_irq_fired(__get_current_exception() - 16u); }
void task_alarm_irq() {
  const uint32_t core = shizuku::chips::rp2040::chip::core_id();
  hw_clear_bits(&timer_hw->intf, 1u << core);
  timer_hw->intr = 1u << core;
  // 締切でも別コアからの知らせでもここへ来る。どちらも「依頼を見直す」だけなので分けない。
  shizuku_kernel_task_alarm_fired();
}
struct alarm_port {
  void disarm(uint32_t core) { timer_hw->armed = 1u << core; } // 書くと解除
  uint32_t now32() { return timer_hw->timerawl; }
  void set_alarm(uint32_t core, uint32_t target) { timer_hw->alarm[core] = target; }
  void force(uint32_t core) { hw_set_bits(&timer_hw->intf, 1u << core); }
};
void task_alarm_init(uint32_t core) {
  if (core == 0) {
    hardware_alarm_claim(0);
    hardware_alarm_claim(1);
  }
  irq_set_exclusive_handler(TIMER_IRQ_0 + core, task_alarm_irq);
  hw_set_bits(&timer_hw->inte, 1u << core);
  irq_set_enabled(TIMER_IRQ_0 + core, true);
}
} // namespace

// ★noinline: 像に板の実装が残っていることをビルド時に検査する (tools/check_elf_symbols.py)。
[[gnu::noinline]] void rp2040_pico_w::task_alarm(uint64_t deadline_us) {
  alarm_port port;
  rp2040_task::program_alarm(port, shizuku::chips::rp2040::chip::core_id(), deadline_us,
                             rp2040_pico_w::time_us());
}
// alarm 割り込みは両コアの NVIC へ届き、有効にしたコアだけが受ける。
[[gnu::noinline]] void rp2040_pico_w::task_kick(uint32_t core) {
  __dsb(); // 依頼の旗を割り込みより先に見せる
  hw_set_bits(&timer_hw->intf, 1u << core);
}
bool rp2040_pico_w::irq_attach(uint32_t irq) {
  if (irq >= IRQ_COUNT || irq_get_exclusive_handler(irq) != nullptr || irq_has_shared_handler(irq))
    return false;
  irq_mask(irq);
  irq_clear_pending(irq);
  irq_set_priority(irq, PICO_DEFAULT_IRQ_PRIORITY); // SVC (0x40) より低い
  irq_set_exclusive_handler(irq, task_irq_entry);
  return true;
}
void rp2040_pico_w::irq_detach(uint32_t irq) { irq_remove_handler(irq, task_irq_entry); }
// ★irq_set_enabled は有効化のときに保留を消すので使わない (エッジの 1 回が失われる)。
[[gnu::noinline]] void rp2040_pico_w::irq_mask(uint32_t irq) {
  nvic_hw->icer = 1u << irq;
  __dsb();
  __isb();
}
[[gnu::noinline]] void rp2040_pico_w::irq_unmask(uint32_t irq) { nvic_hw->iser = 1u << irq; }
void rp2040_pico_w::irq_clear_pending(uint32_t irq) { nvic_hw->icpr = 1u << irq; }

void rp2040_pico_w::init(uint32_t core){
  if(core==0){
    exception_set_exclusive_handler(SVCALL_EXCEPTION,shizuku_armv6m_svc_entry);
    exception_set_exclusive_handler(PENDSV_EXCEPTION,shizuku_armv6m_pendsv_entry);
    exception_set_exclusive_handler(SYSTICK_EXCEPTION,shizuku_armv6m_systick_entry);
    exception_set_exclusive_handler(HARDFAULT_EXCEPTION,shizuku_armv6m_fault_entry);
  }
  multicore_lockout_victim_init();
  // A flash-safe lockout request arrives on SIO_FIFO_IRQ_NUM(core). Keep it
  // above SVC so the victim can be parked even if it is inside svc_dispatch.
  irq_set_priority(SIO_FIFO_IRQ_NUM(core), 0x00);
  // RP2040 has four configurable levels. SIO lockout uses 0x00; keep SVC
  // below it so a lockout can interrupt a victim in svc_dispatch. SysTick,
  // USB, and PendSV retain their existing priorities.
  exception_set_priority(SVCALL_EXCEPTION,0x40);
  exception_set_priority(SYSTICK_EXCEPTION,SOC::kPrioritySysTick);
  exception_set_priority(PENDSV_EXCEPTION,SOC::kPriorityPendSv);
  irq_set_priority(USBCTRL_IRQ,SOC::kPriorityUsbCtrl);
  protection_init();
  task_alarm_init(core);
}
void rp2040_pico_w::protection_init(){
  using A=shizuku::archs::armv6m<SOC::kMpuRegionCount,SOC::kNvicPriorityBits>;
  static_assert(A::GRANT_REGION_INDEX<SOC::kMpuRegionCount);
  const uintptr_t end=((uintptr_t)&__flash_binary_end+31u)&~(uintptr_t)31u;
  // PMSAv6 rounds out to a power-of-two region. Any surrounding flash can
  // become readable/executable; the exact excess depends on linked image size.
  if(!A::region_try_set(0,SOC::kXipBase,end,A::ACCESS_RO_ALL,false))
    panic("RP2040 code range cannot be represented by PMSAv6 MPU");
  // SRAM 全域の RW 窓は持たない。特権は PRIVDEFENA の背景領域で RAM (.data/.bss/RAM 実行コード
  // を含む) に触れ、非特権は stack(2)・data(3)・MMIO(4)・貸与(5) の窓の中だけに触れる。
  // 窓はスレッド作成/オブジェクト登録で前計算し、復帰時に書く (arch_glue_v6m.cpp)。
  for(uint32_t i=1;i<SOC::kMpuRegionCount;i++)A::region_disable(i);
  A::protection_enable();
}
#if defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
void rp2040_pico_w::boot_trace_stage(uint32_t stage){
  watchdog_hw->scratch[0]=0x53480000u;
  watchdog_hw->scratch[1]=stage&0xffffu;
  watchdog_hw->scratch[2]=0;
  watchdog_hw->scratch[3]=0;
  watchdog_hw->scratch[5]=0;
  watchdog_hw->scratch[6]=0;
  watchdog_hw->scratch[7]=0;
  watchdog_update();
}
#endif
static bool g_parked = false;

void rp2040_pico_w::launch_core(void(*entry)()){multicore_launch_core1(entry);}
void rp2040_pico_w::park_other_cores(){
  const uint32_t other = shizuku::chips::rp2040::chip::core_id() == 0 ? 1u : 0u;
#if defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_progress_mark(720, other, multicore_lockout_victim_is_initialized(other));
#endif
  if (!multicore_lockout_victim_is_initialized(other))
    return;
#if defined(SHIZUKU_CRASH_RECORD)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::MULTICORE_LOCKOUT_ENTRY);
#endif
#if defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  shizuku_selftest_progress_mark(721, other, 0);
#endif
  multicore_lockout_start_blocking();
  g_parked = true;
#if defined(SHIZUKU_CRASH_RECORD)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::MULTICORE_LOCKOUT_EXIT);
#endif
}
void rp2040_pico_w::resume_other_cores(){
  if (!g_parked)
    return;
  g_parked = false;
#if defined(SHIZUKU_CRASH_RECORD)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::MULTICORE_LOCKOUT_ENTRY);
#endif
  multicore_lockout_end_blocking();
#if defined(SHIZUKU_CRASH_RECORD)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::MULTICORE_LOCKOUT_EXIT);
#endif
}
void rp2040_pico_w::diag_mute(bool){}
int rp2040_pico_w::dma_claim(){return dma_claim_unused_channel(false);}
void rp2040_pico_w::dma_copy(int ch,const void*src,void*dst,uint32_t n){
  dma_channel_config cfg=dma_channel_get_default_config((uint)ch);
  channel_config_set_transfer_data_size(&cfg,DMA_SIZE_8);
  channel_config_set_read_increment(&cfg,true);channel_config_set_write_increment(&cfg,true);
  dma_channel_configure((uint)ch,&cfg,dst,src,n,true);
  dma_channel_wait_for_finish_blocking((uint)ch);
}
bool rp2040_pico_w::dma_busy(int ch){return dma_channel_is_busy((uint)ch);}
void rp2040_pico_w::dma_release(int ch){dma_channel_unclaim((uint)ch);}
uint32_t rp2040_pico_w::cycles_per_us(){return clock_get_hz(clk_sys)/1000000u;}
uint64_t rp2040_pico_w::time_us(){return time_us_64();}
bool rp2040_pico_w::try_time_us(uint64_t &out){
  for(unsigned attempt=0;attempt<4;++attempt){
    const uint32_t hi1=timer_hw->timerawh;
    const uint32_t lo=timer_hw->timerawl;
    const uint32_t hi2=timer_hw->timerawh;
    if(hi1==hi2){out=(static_cast<uint64_t>(hi1)<<32)|lo;return true;}
  }
  return false;
}
uintptr_t rp2040_pico_w::unprivileged_floor(){return ((uintptr_t)__end__+31u)&~(uintptr_t)31u;}
void rp2040_pico_w::diag_printf(const char*f,...){
  char line[384];
#if defined(SHIZUKU_BOOT_LOG_WAIT)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::DIAG_PRINTF_ENTRY);
#endif
  va_list a;va_start(a,f);
  int n=vsnprintf(line,sizeof(line),f,a);
  va_end(a);
#if defined(SHIZUKU_BOOT_LOG_WAIT)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::DIAG_FORMAT_DONE);
#endif
  if(n>(int)sizeof(line)-1)n=(int)sizeof(line)-1;
  if(n>0){
#if defined(SHIZUKU_BOOT_LOG_WAIT)
    shizuku::objects::usb_cdc_boot_diag_breadcrumb(
        shizuku::objects::boot_diag_breadcrumb::DIAG_CDC_WRITE);
#endif
    shizuku::objects::usb_cdc_diag_write_line(line,(uint32_t)n);
#if defined(SHIZUKU_BOOT_LOG_WAIT)
    shizuku::objects::usb_cdc_boot_diag_breadcrumb(
        shizuku::objects::boot_diag_breadcrumb::DIAG_CDC_WRITTEN);
#endif
  }
#if defined(SHIZUKU_BOOT_LOG_WAIT)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::DIAG_PRINTF_EXIT);
#endif
}
[[noreturn]] void rp2040_pico_w::panic(const char*m){::panic("PANIC: %s\n",m);}
}
// 入ったら割込みを止め、最後まで開けない。例外の中でもスレッドモードでも同じ動きになる。
// Referenced by PICO_PANIC_FUNCTION from pico_config_extra_headers.h.
extern "C" [[noreturn]] void shizuku_panic_dump(const char *format,...){
  using shizuku::panic_gate;
  static panic_gate gate;
  static char line[384];
  (void)save_and_disable_interrupts();
  const panic_gate::entry entry=gate.enter(get_core_num());
  if(entry==panic_gate::entry::STOP)for(;;)__wfi();
  if(entry==panic_gate::entry::NESTED){
    static const char again[]="\n[PANIC] panicked again while reporting\n";
    shizuku::objects::usb_cdc_panic_write(again,sizeof(again)-1u);
  }else{
    shizuku::objects::usb_cdc_panic_begin();
    va_list args;va_start(args,format);
    int n=vsnprintf(line,sizeof(line),format,args);
    va_end(args);
    if(n>(int)sizeof(line)-1)n=(int)sizeof(line)-1;
    if(n>0)shizuku::objects::usb_cdc_panic_write(line,(uint32_t)n);
  }
#if defined(SHIZUKU_CRASH_RECORD)
  shizuku::objects::usb_cdc_boot_diag_breadcrumb(
      shizuku::objects::boot_diag_breadcrumb::IRQ_DISABLE_ENTRY);
#endif
#if defined(SHIZUKU_SELFTEST_PROGRESS) && SHIZUKU_SELFTEST_PROGRESS > 0
  selftest_progress_panic_pump(3000);
#endif
  shizuku::objects::usb_cdc_panic_end();
  for(;;)__wfi();
}
#if defined(SHIZUKU_BOOT_STAGE_TRACE) && SHIZUKU_BOOT_STAGE_TRACE > 0
namespace {
constexpr uint32_t BOOT_FAULT_REGS_MAGIC=0x53465231u;
constexpr uint32_t BOOT_DIAG_MAGIC=0x53484449u; // "SHDI"
constexpr uintptr_t ADDR_POOLS=0x2000c97cu;
constexpr uintptr_t ADDR_DEFAULT_ALARM_POOL=0x20003db0u;

struct boot_fault_registers_t {
  uint32_t magic;
  uint32_t r0,r1,r2,r3,r12;
  uint32_t stack_base,stack_top;
};
volatile boot_fault_registers_t __uninitialized_ram(g_boot_fault_registers);

struct diag_ring_entry_t {
  uint32_t thread_id;
  uint32_t depth;
  uint32_t current_object;
  uint32_t current_kind;
  uint32_t current_handler_object;
  uint32_t callee_frame;
};

struct boot_diagnostic_data_t {
  uint32_t magic;
  uint32_t min_sp;
  uint32_t last_callee_frame;
  uint32_t near_bottom_hits;
  uint32_t last_primitive;
  uint32_t last_sp_before;
  uint32_t last_sp_after;
  uint32_t pools_raw[4];
  uint32_t default_pool_raw[6];
  uint32_t max_depth;
  uint32_t max_depth_sp;
  uint32_t ring_head;
  uint32_t ring_count;
  diag_ring_entry_t ring[24];
};
volatile boot_diagnostic_data_t __uninitialized_ram(g_boot_diag_data);
}
extern "C" void shizuku_boot_trace_stack(uint32_t base,uint32_t top){
  g_boot_fault_registers.magic=0;
  g_boot_fault_registers.stack_base=base;
  g_boot_fault_registers.stack_top=top;
}
extern "C" void shizuku_boot_trace_phase(uint32_t stage){
  watchdog_hw->scratch[0]=0x53480000u;
  watchdog_hw->scratch[1]=stage&0xffffu;
  watchdog_hw->scratch[5]=0;
  watchdog_hw->scratch[6]=0;
  watchdog_hw->scratch[7]=0;
}
extern "C" void shizuku_boot_trace_push_context(uint32_t callee_frame,
                                                uint32_t thread_id,
                                                uint32_t depth,
                                                uint32_t obj,
                                                uint32_t kind,
                                                uint32_t hobj){
  if(g_boot_diag_data.magic != BOOT_DIAG_MAGIC){
    g_boot_diag_data.magic = BOOT_DIAG_MAGIC;
    g_boot_diag_data.min_sp = callee_frame;
    g_boot_diag_data.last_callee_frame = callee_frame;
    g_boot_diag_data.near_bottom_hits = 0;
    g_boot_diag_data.last_primitive = 0;
    g_boot_diag_data.last_sp_before = 0;
    g_boot_diag_data.last_sp_after = 0;
    g_boot_diag_data.max_depth = depth;
    g_boot_diag_data.max_depth_sp = callee_frame;
    g_boot_diag_data.ring_head = 0;
    g_boot_diag_data.ring_count = 0;
    for(int i=0; i<24; ++i){
      g_boot_diag_data.ring[i].thread_id = 0;
      g_boot_diag_data.ring[i].depth = 0;
      g_boot_diag_data.ring[i].current_object = 0;
      g_boot_diag_data.ring[i].current_kind = 0;
      g_boot_diag_data.ring[i].current_handler_object = 0;
      g_boot_diag_data.ring[i].callee_frame = 0;
    }
  } else {
    if(callee_frame < g_boot_diag_data.min_sp)
      g_boot_diag_data.min_sp = callee_frame;
    g_boot_diag_data.last_callee_frame = callee_frame;
    if(depth > g_boot_diag_data.max_depth){
      g_boot_diag_data.max_depth = depth;
      g_boot_diag_data.max_depth_sp = callee_frame;
    }
  }

  uint32_t idx = g_boot_diag_data.ring_head;
  g_boot_diag_data.ring[idx].thread_id = thread_id;
  g_boot_diag_data.ring[idx].depth = depth;
  g_boot_diag_data.ring[idx].current_object = obj;
  g_boot_diag_data.ring[idx].current_kind = kind;
  g_boot_diag_data.ring[idx].current_handler_object = hobj;
  g_boot_diag_data.ring[idx].callee_frame = callee_frame;
  g_boot_diag_data.ring_head = (idx + 1u) % 24u;
  g_boot_diag_data.ring_count = g_boot_diag_data.ring_count + 1u;

  uint32_t base = g_boot_fault_registers.stack_base;
  if(base == 0) base = 0x2000c728u;
  if(callee_frame <= base + 256u){
    g_boot_diag_data.near_bottom_hits = g_boot_diag_data.near_bottom_hits + 1u;
    watchdog_hw->scratch[1] = 0xDEADu;
  }
}
extern "C" void shizuku_boot_trace_push(uint32_t callee_frame){
  shizuku_boot_trace_push_context(callee_frame, 0, 0, 0, 0, 0);
}
extern "C" void shizuku_boot_trace_primitive_number(uint32_t number){
  g_boot_diag_data.last_primitive = number;
}
extern "C" void shizuku_boot_trace_call_enter(uint32_t sp, uint32_t frame){
  (void)frame;
  g_boot_diag_data.last_primitive = 1;
  g_boot_diag_data.last_sp_before = sp;
  watchdog_hw->scratch[1] = 415u;
}
extern "C" void shizuku_boot_trace_call_leave(uint32_t sp, uint32_t frame){
  (void)frame;
  g_boot_diag_data.last_sp_after = sp;
}
extern "C" void shizuku_boot_trace_return_enter(uint32_t sp, uint32_t frame){
  (void)frame;
  g_boot_diag_data.last_primitive = 2;
  g_boot_diag_data.last_sp_before = sp;
  watchdog_hw->scratch[1] = 416u;
}
extern "C" void shizuku_boot_trace_return_leave(uint32_t sp, uint32_t frame){
  (void)frame;
  g_boot_diag_data.last_sp_after = sp;
}
extern "C" void shizuku_boot_trace_primitive_stage(uint32_t stage){
  watchdog_hw->scratch[1] = stage & 0xffffu;
}
extern "C" void shizuku_boot_hardfault_snapshot(const uint32_t *frame,
                                                    uint32_t exc_return){
  if(!frame)return;
  g_boot_fault_registers.magic=0;
  g_boot_fault_registers.r0=frame[0];
  g_boot_fault_registers.r1=frame[1];
  g_boot_fault_registers.r2=frame[2];
  g_boot_fault_registers.r3=frame[3];
  g_boot_fault_registers.r12=frame[4];
  g_boot_fault_registers.magic=BOOT_FAULT_REGS_MAGIC;

  const volatile uint32_t *p_pools = (const volatile uint32_t *)ADDR_POOLS;
  for(int i=0; i<4; ++i) g_boot_diag_data.pools_raw[i] = p_pools[i];
  const volatile uint32_t *p_def = (const volatile uint32_t *)ADDR_DEFAULT_ALARM_POOL;
  for(int i=0; i<6; ++i) g_boot_diag_data.default_pool_raw[i] = p_def[i];

  const uint32_t stage=watchdog_hw->scratch[1]&0xffffu;
  const uint32_t cause=0x80u|((exc_return&8u)?2u:0u)|((exc_return&4u)?1u:0u);
  watchdog_hw->scratch[0]=0x53480000u;
  watchdog_hw->scratch[1]=stage|(cause<<16);
  watchdog_hw->scratch[2]=frame[6];
  watchdog_hw->scratch[3]=frame[5];
  watchdog_hw->scratch[5]=frame[7];
  uint32_t primask;
  __asm volatile("mrs %0, primask" : "=r"(primask));
  // Stacked xPSR holds the interrupted IPSR; MRS IPSR here would report
  // HardFault itself (exception 3), which is not the interrupted context.
  watchdog_hw->scratch[6]=frame[7]&0x1ffu;
  watchdog_hw->scratch[7]=primask;
  watchdog_reboot(0,0,1);
  for(;;)__wfi();
}
extern "C" bool shizuku_boot_fault_registers(uint32_t *out){
  if(!out)return false;
  const bool valid=g_boot_fault_registers.magic==BOOT_FAULT_REGS_MAGIC;
  if(valid){
    out[0]=g_boot_fault_registers.r0;
    out[1]=g_boot_fault_registers.r1;
    out[2]=g_boot_fault_registers.r2;
    out[3]=g_boot_fault_registers.r3;
    out[4]=g_boot_fault_registers.r12;
    out[5]=g_boot_fault_registers.stack_base;
    out[6]=g_boot_fault_registers.stack_top;
  }
  g_boot_fault_registers.magic=0;
  return valid;
}
extern "C" bool shizuku_boot_diag_data(uint32_t *out, uint32_t max_words){
  if(!out || max_words < 16)return false;
  const bool valid=(g_boot_diag_data.magic==BOOT_DIAG_MAGIC);
  if(valid){
    out[0]=g_boot_diag_data.min_sp;
    out[1]=g_boot_diag_data.last_callee_frame;
    out[2]=g_boot_diag_data.near_bottom_hits;
    out[3]=g_boot_diag_data.last_primitive;
    out[4]=g_boot_diag_data.last_sp_before;
    out[5]=g_boot_diag_data.last_sp_after;
    for(int i=0; i<4; ++i) out[6+i]=g_boot_diag_data.pools_raw[i];
    for(int i=0; i<6; ++i) out[10+i]=g_boot_diag_data.default_pool_raw[i];
  }
  return valid;
}
extern "C" void shizuku_boot_diag_get_summary(uint32_t *max_depth,
                                              uint32_t *max_depth_sp,
                                              uint32_t *ring_count){
  if(g_boot_diag_data.magic != BOOT_DIAG_MAGIC){
    if(max_depth) *max_depth = 0;
    if(max_depth_sp) *max_depth_sp = 0;
    if(ring_count) *ring_count = 0;
    return;
  }
  if(max_depth) *max_depth = g_boot_diag_data.max_depth;
  if(max_depth_sp) *max_depth_sp = g_boot_diag_data.max_depth_sp;
  if(ring_count) *ring_count = g_boot_diag_data.ring_count;
}
extern "C" bool shizuku_boot_diag_get_ring_entry(uint32_t seq,
                                                 uint32_t *thr,
                                                 uint32_t *depth,
                                                 uint32_t *obj,
                                                 uint32_t *kind,
                                                 uint32_t *hobj,
                                                 uint32_t *sp){
  if(g_boot_diag_data.magic != BOOT_DIAG_MAGIC || seq >= 24u) return false;
  uint32_t total = g_boot_diag_data.ring_count;
  uint32_t start = (total < 24u) ? 0u : g_boot_diag_data.ring_head;
  uint32_t slot = (start + seq) % 24u;
  if(thr) *thr = g_boot_diag_data.ring[slot].thread_id;
  if(depth) *depth = g_boot_diag_data.ring[slot].depth;
  if(obj) *obj = g_boot_diag_data.ring[slot].current_object;
  if(kind) *kind = g_boot_diag_data.ring[slot].current_kind;
  if(hobj) *hobj = g_boot_diag_data.ring[slot].current_handler_object;
  if(sp) *sp = g_boot_diag_data.ring[slot].callee_frame;
  return true;
}
#endif
