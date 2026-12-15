// M33 の例外入口が積み先の線 (PSPLIM か MPU) をまたいだとき、何が残るかを記録する
// 実機プローブ。1 ケースごとに watchdog で再起動し、結果は .uninitialized_data に残す。
// 全ケースが終わったら USB CDC (と UART0) に表で出す。
// 進み具合は RAM (.uninitialized_data) に持ち、リセット理由や watchdog scratch に頼らない。
// LED: ケース中は再起動ごとに点滅、表を出す段階は 1 秒周期、panic は速い点滅。

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "hardware/exception.h"
#include "hardware/gpio.h"
#include "hardware/structs/watchdog.h"
#include "hardware/watchdog.h"
#include "pico/stdlib.h"

extern "C" {
struct trap_seen {
  uint32_t psp;
  uint32_t exc_return;
  uint32_t ipsr;
};
volatile trap_seen probe_trap_seen;

uint32_t probe_run_case(uint32_t psp, uint32_t flags);
void probe_trap_entry();
void probe_fault_entry();
[[noreturn]] void probe_fault_record(const uint32_t *saved_on_msp);

extern const uint32_t probe_tag_r0, probe_tag_r1, probe_tag_r2, probe_tag_r3,
    probe_tag_r12, probe_tag_lr;
extern const char probe_svc_site[], probe_after_svc[], probe_pendsv_store[],
    probe_after_pendsv_store[], probe_after_pendsv_end[], probe_sub_sp_site[],
    probe_store_below_site[];
}

namespace {

volatile uint32_t &reg(uintptr_t address) {
  return *reinterpret_cast<volatile uint32_t *>(address);
}

namespace scb {
constexpr uintptr_t icsr = 0xE000ED04, shpr1 = 0xE000ED18, shpr2 = 0xE000ED1C,
                    shpr3 = 0xE000ED20, shcsr = 0xE000ED24, cfsr = 0xE000ED28,
                    hfsr = 0xE000ED2C, mmfar = 0xE000ED34, bfar = 0xE000ED38,
                    cpacr = 0xE000ED88;
constexpr uint32_t shcsr_fault_enables = (1u << 16) | (1u << 17) | (1u << 18) | (1u << 19);
constexpr uint32_t cpacr_cp10_cp11_full = 0xFu << 20;
} // namespace scb

namespace mpu {
constexpr uintptr_t ctrl = 0xE000ED94, rnr = 0xE000ED98, rbar = 0xE000ED9C,
                    rlar = 0xE000EDA0, mair0 = 0xE000EDC0;
constexpr uint32_t ctrl_enable = 1u, ctrl_privdefena = 4u;
constexpr uint32_t rbar_read_only_privileged = 0b10u << 1, rbar_execute_never = 1u;
constexpr uint32_t rlar_enable = 1u;
constexpr uint32_t normal_non_cacheable = 0x44;
} // namespace mpu

constexpr uintptr_t fpccr = 0xE000EF34, fpcar = 0xE000EF38;

constexpr uint8_t svc_and_pendsv_priority = 0x40;
constexpr uint8_t masked_irq_priority = 0x80;

uint32_t read_ipsr() { uint32_t v; __asm volatile("mrs %0, ipsr" : "=r"(v)); return v; }
uint32_t read_psp() { uint32_t v; __asm volatile("mrs %0, psp" : "=r"(v)); return v; }
uint32_t read_msp() { uint32_t v; __asm volatile("mrs %0, msp" : "=r"(v)); return v; }
uint32_t read_psplim() { uint32_t v; __asm volatile("mrs %0, psplim" : "=r"(v)); return v; }
uint32_t read_control() { uint32_t v; __asm volatile("mrs %0, control" : "=r"(v)); return v; }
void write_psplim(uint32_t v) { __asm volatile("msr psplim, %0\n isb" ::"r"(v) : "memory"); }
void write_basepri(uint32_t v) { __asm volatile("msr basepri, %0\n isb" ::"r"(v) : "memory"); }

enum class line_kind : uint32_t { psplim, mpu };
enum class trigger : uint32_t { svc, pendsv, sub_sp };
const char *const line_names[] = {"psplim", "mpu"};
const char *const trigger_names[] = {"svc", "pendsv", "sub_sp"};

constexpr uint32_t distance_step = 4;
constexpr uint32_t distance_count = 31;
constexpr uint32_t trigger_count = 3;
constexpr uint32_t case_count = 2 * 2 * trigger_count * distance_count;

struct probe_case {
  line_kind line;
  bool uses_fp;
  trigger trig;
  uint32_t distance;
};

probe_case decode(uint32_t index) {
  probe_case c{};
  c.distance = (index % distance_count) * distance_step;
  index /= distance_count;
  c.trig = static_cast<trigger>(index % trigger_count);
  index /= trigger_count;
  c.uses_fp = (index % 2) != 0;
  index /= 2;
  c.line = static_cast<line_kind>(index);
  return c;
}

constexpr uint32_t probe_stack_bytes = 2048;
constexpr uint32_t mpu_guard_bytes = 512;
alignas(1024) uint32_t probe_stack[probe_stack_bytes / 4];

uintptr_t line_address() { return reinterpret_cast<uintptr_t>(probe_stack) + probe_stack_bytes / 2; }

constexpr int32_t window_begin = -192;
constexpr int32_t window_end = 160;
constexpr uint32_t window_words = (window_end - window_begin) / 4;

uint32_t pattern_at(uintptr_t address) { return 0x5A5A0000u ^ (address & 0xFFFFu); }

enum class outcome : uint32_t { never_recorded = 0, returned = 1, faulted = 2 };

struct case_record {
  uint32_t seal;
  outcome result;
  uint32_t ipsr, exc_return, psp, psplim, msp, control;
  uint32_t cfsr, hfsr, mmfar, bfar, shcsr, icsr, fpccr, fpcar;
  uint32_t regs_at_entry[5];
  trap_seen trap;
  uint32_t reset_reason_after;
  uint32_t scratch_after[4];
  uint32_t window[window_words];
};

constexpr uint32_t record_seal = 0x4D33C0DE;
case_record records[case_count] __attribute__((section(".uninitialized_data.m33_stacking_probe")));
volatile uint32_t running_index;

namespace progress {
constexpr uint32_t magic = 0x5354414Bu;
constexpr uint32_t version = 0x00020000u ^ case_count;
constexpr uint32_t boot_limit = case_count + 16;
struct state {
  uint32_t magic, version, next, boots, check;
};
state saved __attribute__((section(".uninitialized_data.m33_stacking_probe_progress")));
uint32_t check_of(const state &s) { return s.magic ^ s.version ^ s.next ^ s.boots ^ 0xA5A5A5A5u; }
void seal() { saved.check = check_of(saved); }
void restart() {
  saved.magic = magic;
  saved.version = version;
  saved.next = 0;
  saved.boots = 0;
  seal();
}
bool continuing_previous_run() {
  return saved.magic == magic && saved.version == version && saved.check == check_of(saved) &&
         saved.next <= case_count;
}
} // namespace progress

namespace led {
#ifdef PICO_DEFAULT_LED_PIN
void init() {
  gpio_init(PICO_DEFAULT_LED_PIN);
  gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
}
void set(bool on) { gpio_put(PICO_DEFAULT_LED_PIN, on); }
#else
void init() {}
void set(bool) {}
#endif
} // namespace led

bool reporting = false;

void fill_probe_stack() {
  for (auto &word : probe_stack) word = pattern_at(reinterpret_cast<uintptr_t>(&word));
}

void capture_window(case_record &r) {
  const uintptr_t base = line_address() + window_begin;
  for (uint32_t i = 0; i < window_words; ++i) r.window[i] = reg(base + 4 * i);
}

void capture_fault_status(case_record &r) {
  r.cfsr = reg(scb::cfsr);
  r.hfsr = reg(scb::hfsr);
  r.mmfar = reg(scb::mmfar);
  r.bfar = reg(scb::bfar);
  r.shcsr = reg(scb::shcsr);
  r.icsr = reg(scb::icsr);
  r.trap.psp = probe_trap_seen.psp;
  r.trap.exc_return = probe_trap_seen.exc_return;
  r.trap.ipsr = probe_trap_seen.ipsr;
}

void guard_below_line_with_mpu() {
  const uintptr_t guard_base = line_address() - mpu_guard_bytes;
  reg(mpu::mair0) = mpu::normal_non_cacheable;
  reg(mpu::rnr) = 0;
  reg(mpu::rbar) = guard_base | mpu::rbar_read_only_privileged | mpu::rbar_execute_never;
  reg(mpu::rlar) = ((line_address() - 1) & ~31u) | mpu::rlar_enable;
  reg(mpu::ctrl) = mpu::ctrl_enable | mpu::ctrl_privdefena;
  __asm volatile("dsb\n isb" ::: "memory");
}

void drop_lines() {
  reg(mpu::ctrl) = 0;
  __asm volatile("dsb\n isb" ::: "memory");
  write_psplim(0);
  write_basepri(0);
}

[[noreturn]] void reboot_into_next_case() {
  watchdog_reboot(0, 0, 1);
  for (;;) __asm volatile("nop");
}

void install_handlers() {
  exception_set_exclusive_handler(SVCALL_EXCEPTION, probe_trap_entry);
  exception_set_exclusive_handler(PENDSV_EXCEPTION, probe_trap_entry);
  const exception_number faults[] = {HARDFAULT_EXCEPTION, MEMMANAGE_EXCEPTION, BUSFAULT_EXCEPTION,
                                     USAGEFAULT_EXCEPTION, SECUREFAULT_EXCEPTION};
  for (auto fault : faults) exception_set_exclusive_handler(fault, probe_fault_entry);
  reg(scb::shcsr) |= scb::shcsr_fault_enables;
  reg(scb::shpr1) = 0;
  reg(scb::shpr2) = uint32_t{svc_and_pendsv_priority} << 24;
  reg(scb::shpr3) = (reg(scb::shpr3) & ~0x00FF0000u) | (uint32_t{svc_and_pendsv_priority} << 16);
  reg(scb::cpacr) |= scb::cpacr_cp10_cp11_full;
  __asm volatile("dsb\n isb" ::: "memory");
}

[[noreturn]] void run_one(uint32_t index) {
  const probe_case c = decode(index);
  case_record &r = records[index];
  std::memset(&r, 0, sizeof r);
  r.seal = record_seal ^ index;
  running_index = index;
  probe_trap_seen.psp = 0;
  probe_trap_seen.exc_return = 0;
  probe_trap_seen.ipsr = 0;
  fill_probe_stack();
  reg(scb::cfsr) = reg(scb::cfsr);
  reg(scb::hfsr) = reg(scb::hfsr);
  watchdog_enable(200, false);

  if (c.line == line_kind::psplim) write_psplim(line_address());
  else guard_below_line_with_mpu();
  write_basepri(masked_irq_priority);

  const uint32_t flags = (c.uses_fp ? 1u : 0u) | (static_cast<uint32_t>(c.trig) << 1);
  probe_run_case(line_address() + c.distance, flags);

  drop_lines();
  r.result = outcome::returned;
  r.psp = read_psp();
  r.fpccr = reg(fpccr);
  r.fpcar = reg(fpcar);
  capture_fault_status(r);
  capture_window(r);
  reboot_into_next_case();
}

struct named_value {
  uint32_t value;
  const char *name;
};

const char *name_of(uint32_t v) {
  const named_value names[] = {
      {probe_tag_r0, "r0"},
      {probe_tag_r1, "r1"},
      {probe_tag_r2, "r2"},
      {probe_tag_r3, "r3"},
      {probe_tag_r12, "r12"},
      {probe_tag_lr, "lr"},
      {reinterpret_cast<uint32_t>(probe_svc_site), "pc=svc_site"},
      {reinterpret_cast<uint32_t>(probe_after_svc), "pc=after_svc"},
      {reinterpret_cast<uint32_t>(probe_pendsv_store), "pc=pendsv_store"},
      {reinterpret_cast<uint32_t>(probe_after_pendsv_store), "pc=after_pendsv_store"},
      {reinterpret_cast<uint32_t>(probe_after_pendsv_end), "pc=after_pendsv_end"},
      {reinterpret_cast<uint32_t>(probe_sub_sp_site), "pc=sub_sp_site"},
      {reinterpret_cast<uint32_t>(probe_store_below_site), "pc=store_below_site"},
  };
  for (const auto &n : names)
    if (n.value == v) return n.name;
  return nullptr;
}

int32_t from_line(uint32_t address) {
  return static_cast<int32_t>(address - static_cast<uint32_t>(line_address()));
}

char outcome_letter(const case_record &r, uint32_t index) {
  if (r.seal != (record_seal ^ index)) return '?';
  switch (r.result) {
  case outcome::returned: return 'R';
  case outcome::faulted: return 'F';
  default: return 'L';
  }
}

void print_case(uint32_t index) {
  const probe_case c = decode(index);
  const case_record &r = records[index];
  printf("case %u %s fp=%u %s d=%u %c", index, line_names[static_cast<uint32_t>(c.line)],
         c.uses_fp ? 1u : 0u, trigger_names[static_cast<uint32_t>(c.trig)], c.distance,
         outcome_letter(r, index));
  if (r.seal != (record_seal ^ index)) {
    printf(" (no valid record)\n");
    return;
  }
  printf(" ipsr=%u excret=%08x psp=L%+d psplim=%08x msp=%08x control=%x"
         " cfsr=%08x hfsr=%08x mmfar=%08x bfar=%08x shcsr=%08x icsr=%08x"
         " fpccr=%08x fpcar=L%+d trap=(ipsr=%u psp=L%+d excret=%08x)"
         " next_reset=%08x scratch=%08x,%08x,%08x,%08x",
         r.ipsr, r.exc_return, from_line(r.psp), r.psplim, r.msp, r.control, r.cfsr, r.hfsr,
         r.mmfar, r.bfar, r.shcsr, r.icsr, r.fpccr, from_line(r.fpcar), r.trap.ipsr,
         from_line(r.trap.psp), r.trap.exc_return, r.reset_reason_after, r.scratch_after[0],
         r.scratch_after[1], r.scratch_after[2], r.scratch_after[3]);
  if (r.result == outcome::faulted) {
    const char *reg_names[] = {"r0", "r1", "r2", "r3", "r12"};
    const uint32_t tags[] = {probe_tag_r0, probe_tag_r1, probe_tag_r2, probe_tag_r3, probe_tag_r12};
    printf(" regs_kept=");
    for (int i = 0; i < 5; ++i)
      printf(r.regs_at_entry[i] == tags[i] ? "%s," : "%s!=%08x,", reg_names[i], r.regs_at_entry[i]);
  }
  printf(" written:");
  const uintptr_t base = line_address() + window_begin;
  for (uint32_t i = 0; i < window_words; ++i) {
    const uintptr_t address = base + 4 * i;
    const uint32_t v = r.window[i];
    if (v == pattern_at(address)) continue;
    const char *name = name_of(v);
    if (name) printf(" L%+d=%s", from_line(address), name);
    else printf(" L%+d=%08x", from_line(address), v);
  }
  printf("\n");
}

void print_report() {
  printf("# m33-stacking-probe version=%08x cases=%u line=%08x window=[L%+d,L%+d)\n",
         progress::version, case_count, static_cast<uint32_t>(line_address()), window_begin,
         window_end);
  printf("# labels svc_site=%08x after_svc=%08x pendsv_store=%08x after_pendsv_store=%08x"
         " after_pendsv_end=%08x sub_sp_site=%08x store_below_site=%08x\n",
         reinterpret_cast<uint32_t>(probe_svc_site), reinterpret_cast<uint32_t>(probe_after_svc),
         reinterpret_cast<uint32_t>(probe_pendsv_store),
         reinterpret_cast<uint32_t>(probe_after_pendsv_store),
         reinterpret_cast<uint32_t>(probe_after_pendsv_end),
         reinterpret_cast<uint32_t>(probe_sub_sp_site),
         reinterpret_cast<uint32_t>(probe_store_below_site));
  printf("# summary: one letter per d=0,4,...,%u  R=returned F=faulted L=lost(lockup) ?=no record\n",
         (distance_count - 1) * distance_step);
  for (uint32_t group = 0; group < case_count / distance_count; ++group) {
    const probe_case c = decode(group * distance_count);
    printf("# %-6s fp=%u %-6s ", line_names[static_cast<uint32_t>(c.line)], c.uses_fp ? 1u : 0u,
           trigger_names[static_cast<uint32_t>(c.trig)]);
    for (uint32_t k = 0; k < distance_count; ++k) {
      const uint32_t index = group * distance_count + k;
      putchar(outcome_letter(records[index], index));
    }
    printf("\n");
  }
  for (uint32_t index = 0; index < case_count; ++index) print_case(index);
  printf("# end\n");
}

[[noreturn]] void report_forever() {
  watchdog_disable();
  reporting = true;
  stdio_init_all();
  for (bool lit = true;; lit = !lit) {
    led::set(lit);
    printf("m33-stacking-probe: %u cases done in %u boots. any key = print, 'r' = rerun\n",
           case_count, progress::saved.boots);
    const int ch = getchar_timeout_us(1'000'000);
    if (ch == PICO_ERROR_TIMEOUT) continue;
    if (ch == 'r') {
      progress::restart();
      reboot_into_next_case();
    }
    print_report();
  }
}

} // namespace

extern "C" [[noreturn]] void probe_fault_record(const uint32_t *saved_on_msp) {
  case_record &r = records[running_index];
  r.fpccr = saved_on_msp[0];
  r.fpcar = saved_on_msp[1];
  for (int i = 0; i < 5; ++i) r.regs_at_entry[i] = saved_on_msp[2 + i];
  r.exc_return = saved_on_msp[7];
  r.ipsr = read_ipsr();
  r.psp = read_psp();
  r.psplim = read_psplim();
  r.msp = reinterpret_cast<uint32_t>(saved_on_msp + 8);
  r.control = read_control();
  capture_fault_status(r);
  drop_lines();
  capture_window(r);
  r.result = outcome::faulted;
  reboot_into_next_case();
}

// configs:pico_extra_config が SDK の panic をここへ向ける。ケース中なら次のケースへ進み、
// 表を出す段階なら速い点滅で止まる。
extern "C" [[noreturn]] void shizuku_panic_dump(const char *, ...) {
  if (!reporting) reboot_into_next_case();
  for (bool lit = true;; lit = !lit) {
    led::set(lit);
    busy_wait_us_32(100'000);
  }
}

void note_reset_into(uint32_t finished_index) {
  case_record &r = records[finished_index];
  r.reset_reason_after = watchdog_hw->reason;
  for (int i = 0; i < 4; ++i) r.scratch_after[i] = watchdog_hw->scratch[i];
}

int main() {
  if (!progress::continuing_previous_run()) progress::restart();
  led::init();
  install_handlers();
  const uint32_t next = progress::saved.next;
  if (next > 0 && next <= case_count) note_reset_into(next - 1);
  progress::saved.boots += 1;
  if (next < case_count && progress::saved.boots <= progress::boot_limit) {
    progress::saved.next = next + 1;
    progress::seal();
    led::set((next & 1) != 0);
    run_one(next);
  }
  progress::seal();
  report_forever();
}
