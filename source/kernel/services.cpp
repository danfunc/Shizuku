#include "shizuku/kernel_services.hpp"
#include "shizuku/kernel.hpp"
#include "shizuku/object_api.hpp"
#include "shizuku/service_profile.hpp"

#if defined(__arm__)
#include "shizuku/armv8m_abi.hpp"
namespace shizuku::kernel_services {
using ARCH = KERNEL::ARCH;
using BOARD = KERNEL::BOARD;
static_assert(ARCH::HAS_KERNEL_SERVICE_PORT, "この arch は kernel_services の口を持たない");
bool in_isr() { return ARCH::in_exception(); }
// One protected resume PC identifies the internal V2 scheduling gate. Public
// raw SVC numbers, including those of a custom parent, remain uninterpreted.
template <class A> [[gnu::always_inline]] inline result invoke_svc(object_api api,
                                                                   uintptr_t a1,
                                                                   uintptr_t a2) {
  const auto r = A::service_call(api, a1, a2);
  return {r.error == 0 ? status::ok : status::operation_failed, r.value, r.error};
}
[[gnu::noinline, gnu::noclone]] static result invoke(object_api api, uintptr_t a1 = 0,
                                                    uintptr_t a2 = 0) {
  if (in_isr()) return {status::bad_context, 0, 0};
  if (!ARCH::current_priv()) return {status::not_privileged, 0, 0};
  return invoke_svc<ARCH>(api, a1, a2);
}
result yield() { return invoke(object_api::YIELD); }
result grant(uint32_t target, uint32_t cycles) { return invoke(object_api::RUN_FOR, target, cycles); }
result sleep_us(uintptr_t us) { return invoke(object_api::SLEEP_US, us); }
uint64_t time_us() { return BOARD::time_us(); }
bool cas(volatile uint32_t *p, uint32_t expected, uint32_t desired) {
  if (!in_isr() && !ARCH::current_priv()) return false;
  return ARCH::cas32(p, expected, desired);
}
irq_state irq_save() {
  uint32_t started = 0;
  if constexpr (service_profile::enabled) started = shizuku_service_profile_now();
  return {ARCH::irq_save(), started};
}
void irq_restore(irq_state state) {
  ARCH::irq_restore(state.primask);
  // Clock reads bracket the full interval; an IRQ after unmask can inflate it.
  if constexpr (service_profile::enabled)
    if ((state.primask & 1u) == 0) shizuku_service_mask_span(state.started);
}
} // namespace shizuku::kernel_services

#endif // ARM V2 backend; C6 definitions belong to its port
