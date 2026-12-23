#include "shizuku/kernel.hpp"

namespace shizuku {

// 構成で確定したカーネル実体。静的領域に置く (ヒープではない) のは、将来
// 非特権オブジェクトへ渡す MPU region から構造的に外すため — カーネル簿記が
// ヒープ側にあると region の穴あけが必要になり、PMSAv8 では実現できない。
KERNEL kernel_instance;

template <> void KERNEL::init() {
  // ★スレッド表はここでは作らない。**オブジェクトランドが用意して貸す**ものなので、
  //   set_thread_storage で渡されるまでスレッドは 1 本も存在しない。
  m_threads = nullptr;
  m_thread_count = 0;
  for (uintptr_t core = 0; core < CORE_COUNT; ++core) {
    m_current[core] = 0;
    m_current_thread[core] = nullptr; // set_thread_storage が渡されたら張る
    m_armed[core] = 0;
    m_table_held[core] = false;
  }
  m_step_target = NO_STEP_TARGET;
  m_object_svc_handler = 0;
  m_object_svc_handler_object = 0;
  m_recovery_thread = 0;
  m_faults = {};
  m_debug = {};
  cpu_manager.init();
  if (auto result = memory_manager.init(); !result)
    BOARD::panic("memory manager init failed");
}

template <> void KERNEL::bootstrap(
    void (*entry)(), uintptr_t stack_base, uintptr_t stack_bytes,
    KERNEL::call_ledger_entry *ledger, uint32_t ledger_capacity) {
  if (m_threads == nullptr)
    BOARD::panic("thread storage not provided before bootstrap");
  if (stack_base == 0 || stack_bytes < 256)
    BOARD::panic("thread0 stack not provided before bootstrap");
  const uintptr_t base = stack_base;
  const uintptr_t top = (base + stack_bytes) & ~(uintptr_t)7;
  const uintptr_t limit = (base + 7) & ~(uintptr_t)7;

  THREAD &thread = m_threads[0].thread;
  thread.context = &m_threads[0].context;
  set_thread_ledger(0, ledger, ledger_capacity, 1,
                    (uint32_t)object_kind::PLAIN,
                    m_object_svc_handler_object, m_object_svc_handler, 1);
  // ★ブートスレッドは一般オブジェクトとして走り出す。svc はトランポリンを通って
  //   ハンドラへ届く (ここを HANDLER にすると、ブート直後の svc がハンドラを
  //   経由せずプリミティブとして解釈されてしまう)。
  thread.set_state(THREAD::state_t::RUNNING);
  ARCH::stack_limit_set(*thread.context, limit);
  // boot thread の本物の stack 領域。set_stack_bounds が 8B 整列 ([base+7 & ~7, (base+bytes) & ~7)) をする。
  thread.set_stack_bounds(base, base + stack_bytes);
  if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
    const auto boot_stack_win = ARCH::encode_stack_window(base, base + stack_bytes);
    thread.stack_rbar = boot_stack_win.rbar;
    thread.stack_rlar = boot_stack_win.rlar;
  }
  ARCH::set_priv(*thread.context, true);
  set_current(BOARD::core_num(), 0);
  m_lend[0].owner = (uint8_t)(BOARD::core_num() + 1u); // claim を通らずに走り出すスレッド

  // スレッドスタックへ移って entry を呼ぶ (戻らない)。以後このスレッドは
  // 「フレームを 1 枚も積んでいない」= ハンドラの枠の外なので、撃った svc は
  // 他のオブジェクトと同じくオブジェクトランドのハンドラへ届く。
  ARCH::enter_thread_mode(top, limit, entry);
}

// 2 本目以降のコアが自分で呼ぶ。★このコアの例外結線と保護を**自分で**張ってから
// スレッドモードへ移る (優先度・MPU・SysTick は per-core banked)。
template <>
void KERNEL::bootstrap_secondary(uint32_t thread, void (*entry)(),
                                 uintptr_t stack_base, uintptr_t stack_bytes,
                                 KERNEL::call_ledger_entry *ledger,
                                 uint32_t ledger_capacity) {
  if (m_threads == nullptr || thread >= m_thread_count)
    BOARD::panic("secondary core has no thread to run");
  if (stack_base == 0 || stack_bytes < 256)
    BOARD::panic("secondary core stack not provided");
  cpu_manager.init(); // このコアの優先度・MPU・SysTick
  const uintptr_t top = (stack_base + stack_bytes) & ~(uintptr_t)7;
  const uintptr_t limit = (stack_base + 7) & ~(uintptr_t)7;

  THREAD &adopted = m_threads[thread].thread;
  adopted.context = &m_threads[thread].context;
  set_thread_ledger(thread, ledger, ledger_capacity, 1,
                    (uint32_t)object_kind::PLAIN,
                    m_object_svc_handler_object, m_object_svc_handler, 1);
  // ★このコアでしか走らせない。他コアが拾うと、今この CPU が走らせている文脈を
  //   別コアが同時に走らせることになる (claim の CAS は「READY を取る」ための
  //   ものであって、既に走っているものは守れない)。
  adopted.affinity = 1u << BOARD::core_num();
  adopted.set_state(THREAD::state_t::RUNNING);
  ARCH::stack_limit_set(*adopted.context, limit);
  adopted.set_stack_bounds(stack_base, stack_base + stack_bytes);
  if constexpr (ARCH::HAS_OBJECT_PROTECTION) {
    const auto sec_stack_win = ARCH::encode_stack_window(stack_base, stack_base + stack_bytes);
    adopted.stack_rbar = sec_stack_win.rbar;
    adopted.stack_rlar = sec_stack_win.rlar;
  }
  ARCH::set_priv(*adopted.context, true);
  set_current(BOARD::core_num(), thread);
  m_lend[thread].owner = (uint8_t)(BOARD::core_num() + 1u); // claim を通らずに走り出すスレッド

  ARCH::enter_thread_mode(top, limit, entry);
}

} // namespace shizuku
