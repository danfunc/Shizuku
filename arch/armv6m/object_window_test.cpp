// RP2040 (ARMv6-M) の非特権オブジェクト保護窓: MPU レジスタには触らず、前計算した
// RBAR/RASR (2 の冪 + subregion) の値と、表現できない窓の拒否を host で縛る。
#include "armv6m.hpp"

#include <cassert>

struct host_port {
  static void mpu_write(uint32_t, uint32_t, uint32_t) {}
  static void mpu_disable(uint32_t) {}
  static void mpu_ctrl_write(uint32_t) {}
  static uint32_t core_slot() { return 0; }
  static void dsb() {}
  static void dmb() {}
  static void isb() {}
  static uint32_t atomic_lock(uintptr_t, uintptr_t) { return 0; }
  static void atomic_unlock(uint32_t, uintptr_t, uintptr_t) {}
};

using default_arch = shizuku::archs::armv6m<8, 2>;
using arch = shizuku::archs::armv6m<8, 2, host_port>;

static_assert(shizuku::protection_backend<default_arch>);
static_assert(shizuku::protection_config_ok<default_arch, true>);
static_assert(default_arch::HAS_OBJECT_PROTECTION == true);
static_assert(default_arch::PROTECTION_GRANULE_BYTES == 256u);
static_assert(default_arch::HAS_OBJECT_CODE_RANGE == false);
static_assert(default_arch::HAS_OBJECT_USER_ENTRY == false);
static_assert(default_arch::REBUILDS_UNPRIVILEGED_RESUME_FRAME == false);
static_assert(default_arch::GRANT_ACCESS == shizuku::grant_access::READ_ONLY);
static_assert(default_arch::GRANT_ROUNDS_OUTWARD == false);
static_assert(default_arch::GRANT_CLEARED_BY_RESUME_FRAME == true);
static_assert(default_arch::OBJECT_WINDOW_AT_RESUME == false);
static_assert(default_arch::HAS_STACK_WINDOW == false);
static_assert(default_arch::STACK_WINDOW_ALIGN == 4096u);
static_assert(default_arch::RESTRICT_UNPRIVILEGED_CREATE == false);

using table = arch::bounds_table;

// 旧来の 5 引数の形で表へ登録する。mmio がある登録には BOUNDS_DEVICE_ACCESS を付ける。
bool set_bounds(uint32_t id, uintptr_t data_base, uintptr_t data_limit, uintptr_t mmio_base,
                uintptr_t mmio_limit) {
  shizuku::object_bounds value{};
  value.data = {data_base, data_limit};
  value.mmio = {mmio_base, mmio_limit};
  if (mmio_limit != 0) value.attributes = shizuku::BOUNDS_DEVICE_ACCESS;
  return table::set(id, value) == shizuku::bounds_error::OK;
}

bool has_bounds(uint32_t id) {
  shizuku::object_bounds out{};
  uint32_t version = 0;
  return table::read(id, out, version);
}

int main() {
  // 既定の armv6m<8, 2> でも encode_* と揃え定数は一致する。
  assert(default_arch::STACK_WINDOW_ALIGN == arch::STACK_WINDOW_ALIGN);
  assert(default_arch::encode_stack_window(0x20011000u, 0x20012000u).rlar == 0x130C0017u);
  assert(default_arch::encode_data_window(0x20012100u, 0x20012200u).rlar == 0x130C000Fu);
  assert(default_arch::encode_mmio_window(0x40034000u, 0x40035000u).rlar == 0x13050017u);
  // ---- stack 窓: 4096B を 4096B 境界に置くと 4KB 領域でちょうど (SRD なし) ----
  {
    const auto w = arch::encode_stack_window(0x20011000u, 0x20012000u);
    assert(w.rbar == 0x20011000u);
    assert(w.rlar == 0x130C0017u);  // AP=RW_ALL XN S/TEX=Normal SRD=0 SIZE=4KB EN
    // 1KB ずれた置き方は 16KB 領域に化けて隣を巻き込むので、窓にしない (空 = 触れない)。
    assert(arch::encode_stack_window(0x20011400u, 0x20012400u).rlar == 0);
    assert(arch::STACK_WINDOW_ALIGN == 4096u);
  }

  // ---- data 窓: 256B ちょうど。2048B 以上の 1/8 単位は SRD で端を削る ----
  {
    const auto w = arch::encode_data_window(0x20012100u, 0x20012200u);
    assert(w.rbar == 0x20012100u && w.rlar == 0x130C000Fu);
    // 3KB: 4KB 領域の末尾 2/8 を subregion 無効化 (bit7,bit6 = 0xC0)。
    const auto sub = arch::encode_data_window(0x20012000u, 0x20012C00u);
    assert(sub.rbar == 0x20012000u && sub.rlar == 0x130CC017u);
    assert(((sub.rlar >> 8) & 0xFFu) == 0xC0u);
    // 大きさが 2 の冪でも 1/8 単位でもない窓、空・逆転・base 0 は窓なし。
    assert(arch::encode_data_window(0x20012100u, 0x20012300u).rlar == 0);
    assert(arch::encode_data_window(0x20012000u, 0x20012000u).rlar == 0);
    assert(arch::encode_data_window(0x20012200u, 0x20012000u).rlar == 0);
    assert(arch::encode_data_window(0, 0x100u).rlar == 0);
  }

  // ---- MMIO 窓: Device shareable (TEX=0 C=0 B=1 S=1)。DMA / PIO / PPB / 周辺外は出さない ----
  {
    const auto uart = arch::encode_mmio_window(0x40034000u, 0x40035000u);
    assert(uart.rbar == 0x40034000u && uart.rlar == 0x13050017u);
    assert(arch::encode_mmio_window(0x50000000u, 0x50001000u).rlar == 0);  // DMA
    assert(arch::encode_mmio_window(0x50200000u, 0x50201000u).rlar == 0);  // PIO0
    assert(arch::encode_mmio_window(0xE000E000u, 0xE000F000u).rlar == 0);  // NVIC / SCB (PPB)
    assert(arch::encode_mmio_window(0xD0000000u, 0xD0001000u).rlar == 0);  // SIO
    assert(arch::encode_mmio_window(0x20000000u, 0x20001000u).rlar == 0);  // SRAM は MMIO 窓にしない
    assert(arch::encode_mmio_window(0x4FFFF000u, 0x50000100u).rlar == 0);  // DMA に 1 バイトでもかかる
  }

  // ---- 窓の表: 表現できる窓だけ登録し、できなければ false で何も残さない ----
  {
    assert(set_bounds(5, 0x20012100u, 0x20012200u, 0, 0));
    assert(has_bounds(5));
    assert(table::image[5].data.rlar == 0x130C000Fu);
    assert(table::image[5].mmio.rlar == 0);
    assert(!set_bounds(6, 0x20012100u, 0x20012300u, 0, 0));  // 表現できない data
    assert(!has_bounds(6));
    assert(!set_bounds(7, 0x20012100u, 0x20012200u, 0x50000000u, 0x50001000u));  // DMA
    assert(!has_bounds(7));
    assert(!set_bounds(arch::kMaxObjectWindows, 0x20012100u, 0x20012200u, 0, 0));
    assert(!has_bounds(arch::kMaxObjectWindows));
    // data と MMIO を両方持つ (ドライバ)。
    assert(set_bounds(8, 0x20012100u, 0x20012200u, 0x40034000u, 0x40035000u));
    assert(table::image[8].mmio.rlar == 0x13050017u);
    // read は元の範囲を返す。
    shizuku::object_bounds out{};
    uint32_t version = 0;
    assert(table::read(8, out, version));
    assert(out.data.base == 0x20012100u && out.data.limit == 0x20012200u);
    assert(out.mmio.base == 0x40034000u && out.mmio.limit == 0x40035000u);
    assert(out.attributes == shizuku::BOUNDS_DEVICE_ACCESS);
    // 失敗した set の後も版と中身は変わらない。
    const uint32_t before = table::version[8];
    shizuku::object_bounds bad{};
    bad.data = {0x20012100u, 0x20012300u};
    assert(table::set(8, bad) == shizuku::bounds_error::NOT_REPRESENTABLE);
    bad.data = {0x20012100u, 0x20012200u};
    bad.mmio = {0x40034000u, 0x40035000u};  // BOUNDS_DEVICE_ACCESS 無し
    assert(table::set(8, bad) == shizuku::bounds_error::NOT_PERMITTED);
    assert(table::set(table::kRows, bad) == shizuku::bounds_error::BAD_ID);
    assert(table::version[8] == before);
    assert(table::image[8].data.rlar == 0x130C000Fu && table::image[8].mmio.rlar == 0x13050017u);
    assert(table::bounds[8].data.limit == 0x20012200u);
  }
  return 0;
}
