#include "boards/x86_64_qemu/selftest.hpp"

#include <stdint.h>

#include "arch/x86_64/cpu.hpp"
#include "arch/x86_64/frame_allocator.hpp"
#include "arch/x86_64/gdt.hpp"
#include "arch/x86_64/idt.hpp"
#include "arch/x86_64/lapic.hpp"
#include "arch/x86_64/paging.hpp"
#include "arch/x86_64/serial_com1.hpp"

extern "C" {
uint64_t st_probe_int3(shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                       shizuku::arch::x86_64::idt::ExceptionRecord* rec,
                       uint64_t* out_after_rip);
uint64_t st_probe_ud2(shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                      shizuku::arch::x86_64::idt::ExceptionRecord* rec,
                      uint64_t* out_fault_rip);
uint64_t st_probe_read64(uint64_t addr,
                         shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                         shizuku::arch::x86_64::idt::ExceptionRecord* rec,
                         uint64_t* out_fault_rip);
uint64_t st_probe_write64(uint64_t addr,
                          uint64_t val,
                          shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                          shizuku::arch::x86_64::idt::ExceptionRecord* rec,
                          uint64_t* out_fault_rip);
uint64_t st_probe_call_nx(uint64_t addr,
                          shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                          shizuku::arch::x86_64::idt::ExceptionRecord* rec);
uint64_t st_probe_double_fault(shizuku::arch::x86_64::idt::ExceptionExpectation* exp,
                               shizuku::arch::x86_64::idt::ExceptionRecord* rec);
uint64_t st_probe_gpr_preserve();

extern const uint8_t st_text_write_target[];
extern const uint64_t st_rodata_write_target;
}

namespace shizuku::boards::x86_64_qemu::selftest {
namespace {

namespace com1 = shizuku::arch::x86_64::com1;
namespace cpu = shizuku::arch::x86_64::cpu;
namespace frames = shizuku::arch::x86_64::frames;
namespace gdt = shizuku::arch::x86_64::gdt;
namespace idt = shizuku::arch::x86_64::idt;
namespace lapic = shizuku::arch::x86_64::lapic;
namespace paging = shizuku::arch::x86_64::paging;

struct Stats {
    uint64_t total = 0;
    uint64_t passed = 0;
    uint64_t failed = 0;
};

void pass(Stats& s, const char* name) {
    ++s.total;
    ++s.passed;
    com1::write_str("[ST] PASS ");
    com1::write_str(name);
    com1::write_str("\n");
}

void fail_kv(Stats& s,
             const char* name,
             const char* k1,
             uint64_t v1,
             const char* k2 = nullptr,
             uint64_t v2 = 0,
             const char* k3 = nullptr,
             uint64_t v3 = 0) {
    ++s.total;
    ++s.failed;
    com1::write_str("[ST] FAIL ");
    com1::write_str(name);
    com1::write_str(" ");
    com1::write_str(k1);
    com1::write_str("=");
    com1::write_hex64(v1);
    if (k2 != nullptr) {
        com1::write_str(" ");
        com1::write_str(k2);
        com1::write_str("=");
        com1::write_hex64(v2);
    }
    if (k3 != nullptr) {
        com1::write_str(" ");
        com1::write_str(k3);
        com1::write_str("=");
        com1::write_hex64(v3);
    }
    com1::write_str("\n");
}

void fail_exc(Stats& s, const char* name, const idt::ExceptionRecord& rec) {
    ++s.total;
    ++s.failed;
    com1::write_str("[ST] FAIL ");
    com1::write_str(name);
    com1::write_str(" caught=");
    com1::write_dec64(rec.caught);
    com1::write_str(" vec=");
    com1::write_dec64(rec.vector);
    com1::write_str(" err=");
    com1::write_hex64(rec.error_code);
    com1::write_str(" rip=");
    com1::write_hex64(rec.rip);
    com1::write_str(" cr2=");
    com1::write_hex64(rec.cr2);
    com1::write_str("\n");
}

void test_bp_return(Stats& s) {
    idt::ExceptionRecord rec{};
    uint64_t after_rip = 0;
    const uint64_t before_cnt = idt::breakpoint_count();
    const uint64_t caught = st_probe_int3(idt::expectation_slot(), &rec, &after_rip);
    const uint64_t after_cnt = idt::breakpoint_count();
    if (caught == 1 &&
        rec.vector == 3 &&
        rec.error_code == 0 &&
        rec.rip == after_rip &&
        after_cnt == before_cnt + 1) {
        pass(s, "bp_return");
    } else {
        fail_exc(s, "bp_return", rec);
    }
}

void test_ud2_exception(Stats& s) {
    idt::ExceptionRecord rec{};
    uint64_t fault_rip = 0;
    const uint64_t caught = st_probe_ud2(idt::expectation_slot(), &rec, &fault_rip);
    if (caught == 1 &&
        rec.vector == 6 &&
        rec.error_code == 0 &&
        rec.rip == fault_rip) {
        pass(s, "ud2_exception");
    } else {
        fail_exc(s, "ud2_exception", rec);
    }
}

void test_null_read_pf(Stats& s) {
    idt::ExceptionRecord rec{};
    uint64_t fault_rip = 0;
    const uint64_t caught = st_probe_read64(0, idt::expectation_slot(), &rec, &fault_rip);
    /* #PF error code 0x00: P=0, W=0, U=0, I/D=0 */
    if (caught == 1 &&
        rec.vector == 14 &&
        rec.error_code == 0x00 &&
        rec.cr2 == 0 &&
        rec.rip == fault_rip) {
        pass(s, "null_read_pf");
    } else {
        fail_exc(s, "null_read_pf", rec);
    }
}

void test_text_write_pf(Stats& s) {
    idt::ExceptionRecord rec{};
    uint64_t fault_rip = 0;
    const uint64_t target = reinterpret_cast<uint64_t>(st_text_write_target);
    const uint64_t caught = st_probe_write64(
        target, 0x9090909090909090ULL, idt::expectation_slot(), &rec, &fault_rip);
    /* #PF error code 0x03: P=1, W=1, U=0, I/D=0 */
    if (caught == 1 &&
        rec.vector == 14 &&
        rec.error_code == 0x03 &&
        rec.cr2 == target &&
        rec.rip == fault_rip) {
        pass(s, "text_write_pf");
    } else {
        fail_exc(s, "text_write_pf", rec);
    }
}

void test_rodata_write_pf(Stats& s) {
    idt::ExceptionRecord rec{};
    uint64_t fault_rip = 0;
    const uint64_t target = reinterpret_cast<uint64_t>(&st_rodata_write_target);
    const uint64_t caught = st_probe_write64(
        target, 0xDEADBEEFDEADBEEFULL, idt::expectation_slot(), &rec, &fault_rip);
    /* #PF error code 0x03: P=1, W=1, U=0, I/D=0 */
    if (caught == 1 &&
        rec.vector == 14 &&
        rec.error_code == 0x03 &&
        rec.cr2 == target &&
        rec.rip == fault_rip) {
        pass(s, "rodata_write_pf");
    } else {
        fail_exc(s, "rodata_write_pf", rec);
    }
}

void test_nx_exec_pf(Stats& s) {
    const uint64_t nx_page = frames::alloc_frame();
    if (nx_page == 0) {
        fail_kv(s, "nx_exec_pf", "oom", 1);
        return;
    }
    /* Place 'ret' (0xC3) at page start so broken NX returns cleanly with caught=0. */
    *reinterpret_cast<volatile uint8_t*>(static_cast<uintptr_t>(nx_page)) = 0xC3;

    idt::ExceptionRecord rec{};
    const uint64_t caught = st_probe_call_nx(nx_page, idt::expectation_slot(), &rec);
    frames::free_frame(nx_page);

    /* #PF error code 0x11: P=1, W=0, U=0, I/D=1 */
    if (caught == 1 &&
        rec.vector == 14 &&
        rec.error_code == 0x11 &&
        rec.cr2 == nx_page &&
        rec.rip == nx_page) {
        pass(s, "nx_exec_pf");
    } else {
        fail_exc(s, "nx_exec_pf", rec);
    }
}

void test_page_attr_ro_rw(Stats& s) {
    const uint64_t page = frames::alloc_frame();
    if (page == 0) {
        fail_kv(s, "page_attr_ro_rw", "oom", 1);
        return;
    }
    auto* ptr = reinterpret_cast<volatile uint64_t*>(static_cast<uintptr_t>(page));
    *ptr = 0x1122334455667788ULL;

    const bool wx_rejected = !paging::set_page_attrs(
        page, {.readable = true, .writable = true, .executable = true});
    const bool ro_ok = paging::set_page_attrs(
        page, {.readable = true, .writable = false, .executable = false});

    idt::ExceptionRecord rec{};
    uint64_t fault_rip = 0;
    const uint64_t caught = st_probe_write64(
        page, 0xAABBCCDDEEFF0011ULL, idt::expectation_slot(), &rec, &fault_rip);

    const bool rw_ok = paging::set_page_attrs(
        page, {.readable = true, .writable = true, .executable = false});
    bool readback_ok = false;
    if (rw_ok) {
        *ptr = 0xAABBCCDDEEFF0011ULL;
        readback_ok = (*ptr == 0xAABBCCDDEEFF0011ULL);
    }
    frames::free_frame(page);

    if (wx_rejected && ro_ok && rw_ok && readback_ok &&
        caught == 1 && rec.vector == 14 && rec.error_code == 0x03 &&
        rec.cr2 == page && rec.rip == fault_rip) {
        pass(s, "page_attr_ro_rw");
    } else {
        fail_kv(s, "page_attr_ro_rw",
                "wx_rej", wx_rejected ? 1 : 0,
                "caught_err", (caught << 16) | rec.error_code,
                "rw_rb", (static_cast<uint64_t>(rw_ok) << 1) | static_cast<uint64_t>(readback_ok));
    }
}

void test_df_ist_stack(Stats& s) {
    const gdt::StackRange ist1 = gdt::ist_stack_range(gdt::kIstDoubleFault);
    idt::ExceptionRecord rec{};

    /* Clear IDT[13] (#GP) Present while IDT[0x40] is also non-present so
     * int $0x40 raises #GP -> #GP -> hardware #DF (vector 8) on IST1. */
    idt::set_present(13, false);
    const uint64_t caught = st_probe_double_fault(idt::expectation_slot(), &rec);
    idt::set_present(13, true);

    const bool handler_on_ist1 = (rec.handler_rsp >= ist1.bottom && rec.handler_rsp < ist1.top);
    const bool caller_off_ist1 = (rec.saved_rsp < ist1.bottom || rec.saved_rsp >= ist1.top);
    if (caught == 1 &&
        rec.vector == 8 &&
        rec.error_code == 0 &&
        handler_on_ist1 &&
        caller_off_ist1) {
        pass(s, "df_ist_stack");
    } else {
        fail_kv(s, "df_ist_stack",
                "vec", rec.vector,
                "handler_rsp", rec.handler_rsp,
                "saved_rsp", rec.saved_rsp);
    }
}

void test_gpr_preserve(Stats& s) {
    const uint64_t before_cnt = idt::breakpoint_count();
    const uint64_t mismatch_mask = st_probe_gpr_preserve();
    const uint64_t after_cnt = idt::breakpoint_count();
    if (mismatch_mask == 0 && after_cnt == before_cnt + 1) {
        pass(s, "gpr_preserve");
    } else {
        fail_kv(s, "gpr_preserve",
                "mismatch_mask", mismatch_mask,
                "bp_delta", after_cnt - before_cnt);
    }
}

void test_lapic_timer_periodic(Stats& s, uint32_t ticks_per_10ms) {
    uint32_t reload = ticks_per_10ms / 2;  // ~5 ms periodic interval
    if (reload < 1000U) {
        reload = 1000U;
    }

    lapic::reset_ticks();
    if (!lapic::start_periodic(reload)) {
        fail_kv(s, "lapic_timer_periodic", "start_failed", 1);
        return;
    }

    uint64_t prev = lapic::ticks();
    bool monotonic = true;
    bool pit_ok = true;
    cpu::sti();
    for (uint32_t i = 0; i < 50; ++i) {
        if (!lapic::wait_pit_10ms()) {
            pit_ok = false;
            break;
        }
        const uint64_t now = lapic::ticks();
        if (now < prev) {
            monotonic = false;
            break;
        }
        prev = now;
        if (now >= 5) {
            break;
        }
    }
    const uint64_t ticks_before_stop = lapic::ticks();

    lapic::stop_timer();
    const uint64_t ticks_at_stop = lapic::ticks();
    for (uint32_t i = 0; i < 3; ++i) {
        if (!lapic::wait_pit_10ms()) {
            pit_ok = false;
            break;
        }
    }
    const uint64_t ticks_after_quiet = lapic::ticks();
    cpu::cli();

    if (pit_ok && monotonic && ticks_before_stop >= 5 && ticks_after_quiet == ticks_at_stop) {
        pass(s, "lapic_timer_periodic");
    } else {
        fail_kv(s, "lapic_timer_periodic",
                "ticks", ticks_before_stop,
                "at_stop", ticks_at_stop,
                "after_quiet", ticks_after_quiet);
    }
}

void test_wx_scan_zero(Stats& s) {
    uint64_t total_mapped = 0;
    const uint64_t wx_pages = paging::count_wx_pages(&total_mapped);
    const bool page0_unmapped = !paging::is_mapped(0);
    if (wx_pages == 0 && total_mapped > 0 && page0_unmapped) {
        pass(s, "wx_scan_zero");
    } else {
        fail_kv(s, "wx_scan_zero",
                "wx_pages", wx_pages,
                "total_mapped", total_mapped,
                "page0_unmapped", page0_unmapped ? 1 : 0);
    }
}

}  // namespace

bool run_all(uint32_t lapic_ticks_per_10ms) {
    Stats s{};
    test_bp_return(s);
    test_ud2_exception(s);
    test_null_read_pf(s);
    test_text_write_pf(s);
    test_rodata_write_pf(s);
    test_nx_exec_pf(s);
    test_page_attr_ro_rw(s);
    test_df_ist_stack(s);
    test_gpr_preserve(s);
    test_lapic_timer_periodic(s, lapic_ticks_per_10ms);
    test_wx_scan_zero(s);

    com1::write_str("[ST] total=");
    com1::write_dec64(s.total);
    com1::write_str(" passed=");
    com1::write_dec64(s.passed);
    com1::write_str(" failed=");
    com1::write_dec64(s.failed);
    com1::write_str("\n");
    return s.failed == 0;
}

}  // namespace shizuku::boards::x86_64_qemu::selftest
