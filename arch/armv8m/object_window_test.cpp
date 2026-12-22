// RP2350 (ARMv8-M) の非特権オブジェクト保護窓: MPU レジスタには触らず、前計算した
// RBAR/RLAR の値と、戻り先の権威 (特権台帳) の記録・復元だけを host で縛る。
#include "armv8m.hpp"

#include <cassert>

#include "shizuku/templates/thread.hpp"

using arch = shizuku::archs::armv8m<8, 4>;
using thread_t = shizuku::templates::thread<arch::context_t>;

static_assert(shizuku::protection_backend<arch>);
static_assert(shizuku::protection_config_ok<arch, true>);
static_assert(arch::HAS_OBJECT_PROTECTION == true);
static_assert(arch::PROTECTION_GRANULE_BYTES == 32u);
static_assert(arch::HAS_OBJECT_CODE_RANGE == false);
static_assert(arch::HAS_OBJECT_USER_ENTRY == true);
static_assert(arch::REBUILDS_UNPRIVILEGED_RESUME_FRAME == false);
static_assert(arch::GRANT_ACCESS == shizuku::grant_access::READ_ONLY);
static_assert(arch::GRANT_ROUNDS_OUTWARD == true);
static_assert(arch::GRANT_CLEARED_BY_RESUME_FRAME == true);
static_assert(arch::OBJECT_WINDOW_AT_RESUME == true);
static_assert(arch::HAS_STACK_WINDOW == false);
static_assert(arch::STACK_WINDOW_ALIGN == 32u);
static_assert(arch::RESTRICT_UNPRIVILEGED_CREATE == false);

using table = arch::bounds_table;
// 2 コア + doorbell の構成: image は 2 面で、登録・取消しは猶予期間を通る。host に他コアは無い。
static_assert(table::two_faces());
void shizuku_armv8m_object_image_quiesce() {}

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
  // ---- データ窓: 32B 単位に上丸め、RW_ALL・XN・Attr1 (通常メモリ) ----
  {
    const auto w = arch::encode_data_window(0x20010020u, 0x20010060u);
    assert(w.rbar == (0x20010020u | (arch::ACCESS_RW_ALL << 1) | 1u));
    // RLAR.LIMIT は含む側の最後の 32B ブロック (0x20010040..0x2001005F) を指す。排他的な終端
    // 0x20010060 をそのまま入れると 1 ブロック余分に開いて隣のオブジェクトに届く。
    assert(w.rlar == (0x20010040u | (1u << 1) | 1u));
    // 末尾が 32B 境界でないときは、そのバイトを含むブロックまで上丸め (要求範囲を丸ごと覆う)。
    const auto up = arch::encode_data_window(0x20010020u, 0x20010041u);
    assert((up.rlar & ~0x1Fu) == 0x20010040u);
    // 隣接する 256B ずつの 2 つの窓が重ならない (A の最後のブロックは B の先頭の手前)。
    const auto a = arch::encode_data_window(0x20010000u, 0x20010100u);
    const auto b = arch::encode_data_window(0x20010100u, 0x20010200u);
    assert((a.rlar & ~0x1Fu) == 0x200100E0u && (b.rbar & ~0x1Fu) == 0x20010100u);
    // 空・逆転・base==0 は「窓なし」(rlar==0 = 無効) で、広い窓に化けない。
    assert(arch::encode_data_window(0x20010000u, 0x20010000u).rlar == 0);
    assert(arch::encode_data_window(0x20010100u, 0x20010000u).rlar == 0);
    assert(arch::encode_data_window(0, 0x100u).rlar == 0);
  }

  // ---- MMIO 窓: Device 属性 (Attr2)。DMA / PIO / PPB は窓を発行しない ----
  {
    const auto uart = arch::encode_mmio_window(0x40070000u, 0x40071000u);
    assert(uart.rlar != 0);
    assert(((uart.rlar >> 1) & 7u) == 2u);
    assert(arch::encode_mmio_window(0x50000000u, 0x50001000u).rlar == 0);  // DMA
    assert(arch::encode_mmio_window(0x50200000u, 0x50201000u).rlar == 0);  // PIO0
    assert(arch::encode_mmio_window(0xE000E000u, 0xE000F000u).rlar == 0);  // NVIC / SCB
    // 禁止範囲に 1 バイトでもかかる窓は全体を拒否する (一部だけ削って渡さない)。
    assert(arch::encode_mmio_window(0x4FFFF000u, 0x50000100u).rlar == 0);
  }

  // ---- stack 窓はスレッド側の値で、データ窓と同じ形 ----
  {
    const auto s = arch::encode_stack_window(0x20020000u, 0x20020800u);
    assert(s.rbar == (0x20020000u | (arch::ACCESS_RW_ALL << 1) | 1u));
    assert((s.rlar & ~0x1Fu) == 0x200207E0u);
  }

  // ---- 貸与窓: LIMIT は終端を含む最後の 32B ブロック (終端ちょうどの次のブロックは開けない) ----
  {
    assert(arch::grant_window_limit(0x20010100u) == 0x200100E0u);  // 32B 境界の終端
    assert(arch::grant_window_limit(0x20010101u) == 0x20010100u);  // 1 バイトはみ出す終端
    assert(arch::grant_window_limit(0x20010001u) == 0x20010000u);
  }

  // ---- 窓の表: 上限内だけ登録でき、上限外は false (黙って空窓にしない) ----
  {
    assert(set_bounds(5, 0x20030000u, 0x20030100u, 0, 0));
    assert(has_bounds(5));
    assert(!has_bounds(6));
    assert(!set_bounds(arch::kMaxObjectWindows, 0x20030000u, 0x20030100u, 0, 0));
    assert(!has_bounds(arch::kMaxObjectWindows));

    shizuku::object_bounds copy{};
    uint32_t version = 0;
    assert(table::read(5, copy, version));
    assert((version & 1u) == 0 && version != 0);
    assert(copy.data.base == 0x20030000u && (table::image_of(5).data.rbar & ~31u) == 0x20030000u);
    const uint32_t previous = version;
    // Same owner, new bounds: both cores' cache keys must see a new version.
    assert(set_bounds(5, 0x20030200u, 0x20030300u, 0, 0));
    assert(table::read(5, copy, version));
    assert(version == previous + 2u);
    assert(copy.data.base == 0x20030200u && (table::image_of(5).data.rbar & ~31u) == 0x20030200u);
    __atomic_store_n(&table::version[5], version + 1u, __ATOMIC_RELEASE);
    assert(!table::read(5, copy, version));
    assert(!set_bounds(5, 0, 0, 0, 0));
    __atomic_store_n(&table::version[5], previous + 2u, __ATOMIC_RELEASE);
    assert(table::read(5, copy, version));
    assert(!table::read(arch::kMaxObjectWindows, copy, version));
  }

  // ---- 登録の拒否: DMA にかかる MMIO と 32B に揃わない端は断り、前の窓を残す ----
  {
    assert(set_bounds(9, 0x20040000u, 0x20040100u, 0x40070000u, 0x40071000u));
    shizuku::object_bounds before{};
    uint32_t version = 0;
    assert(table::read(9, before, version));
    const auto image = table::image_of(9);
    shizuku::object_bounds value = before;
    value.mmio = {0x50000000u, 0x50001000u};  // DMA
    assert(table::set(9, value) == shizuku::bounds_error::NOT_PERMITTED);
    value.mmio = {0x4FFFF000u, 0x50000100u};  // 一部が DMA にかかる
    assert(table::set(9, value) == shizuku::bounds_error::NOT_PERMITTED);
    value = before;
    value.data = {0x20040000u, 0x20040041u};  // 終端が揃わない
    assert(table::set(9, value) == shizuku::bounds_error::NOT_REPRESENTABLE);
    value.data = {0x20040010u, 0x20040100u};  // 先頭が揃わない
    assert(table::set(9, value) == shizuku::bounds_error::NOT_REPRESENTABLE);
    value = before;
    value.mmio = {0x40070004u, 0x40071000u};  // MMIO の端が揃わない
    assert(table::set(9, value) == shizuku::bounds_error::NOT_REPRESENTABLE);
    shizuku::object_bounds after{};
    uint32_t after_version = 0;
    assert(table::read(9, after, after_version) && after_version == version);
    assert(after.data.base == 0x20040000u && after.data.limit == 0x20040100u);
    assert(after.mmio.base == 0x40070000u && after.mmio.limit == 0x40071000u);
    assert(table::image_of(9).data.rbar == image.data.rbar && table::image_of(9).data.rlar == image.data.rlar);
    assert(table::image_of(9).mmio.rbar == image.mmio.rbar && table::image_of(9).mmio.rlar == image.mmio.rlar);
    // 32B に揃っていれば受け付け、空の範囲は窓なしのまま。
    assert(set_bounds(9, 0x20040020u, 0x20040040u, 0, 0));
    assert(set_bounds(9, 0, 0, 0, 0));
  }

  // ---- 貸与窓の値: region_set(GRANT, RO_ALL, XN なし, Attr0) が作っていた RBAR/RLAR と同じ ----
  {
    const auto g = arch::grant_window_entry(0x10100010u, 0x10100100u);
    assert(g.rbar == (0x10100000u | (arch::ACCESS_RO_ALL << 1)));  // base は 32B に切り下げ、XN=0
    assert(g.rlar == (arch::grant_window_limit(0x10100100u) | 1u));  // Attr0, Enable=1
    assert((g.rlar & ~0x1Fu) == 0x101000E0u);  // 排他的な終端 0x...100 の手前のブロック
    // end==0 は窓なし: 無効 {CLOSED_RBAR, 0}。
    const auto none = arch::grant_window_entry(0x10100000u, 0);
    assert(none.rbar == arch::CLOSED_RBAR && none.rlar == 0);
  }

  // ---- 張ってある値の覚え: 同じなら書かない / 違えば書く / 無効は rbar を問わず同じ ----
  {
    // 初期値は「未知」: どの実値 (無効 {0,0} を含む) とも一致しない = 最初の 1 回は必ず書く。
    const arch::region_shadow unknown{};
    assert(!arch::region_matches(unknown, 0, 0));
    assert(!arch::region_matches(unknown, 0x20010000u, 0x20010041u));
    const arch::region_shadow programmed{0x20010000u | 2u, 0x20010040u | 1u};
    assert(arch::region_matches(programmed, 0x20010000u | 2u, 0x20010040u | 1u));
    // rbar か rlar のどちらか一方が違っても書き直す (取り違えると前の窓が残る)。
    assert(!arch::region_matches(programmed, 0x20020000u | 2u, 0x20010040u | 1u));
    assert(!arch::region_matches(programmed, 0x20010000u | 2u, 0x20010080u | 1u));
    // 無効 (rlar==0) 同士は rbar が違っても同じ。無効 → 有効、有効 → 無効は違う。
    const arch::region_shadow off{0, 0};
    assert(arch::region_matches(off, 0, 0));
    assert(arch::region_matches(off, 0x20010000u, 0));
    assert(!arch::region_matches(off, 0x20010000u, 0x20010041u));
    assert(!arch::region_matches(programmed, 0x20010000u | 2u, 0));
    // STM が書いた閉じた値の影は、どの RBAR の「閉じる」とも同じ (余計に書かない)。
    const arch::region_shadow stm_off{arch::CLOSED_RBAR, 0};
    assert(arch::region_matches(stm_off, 0, 0));
    assert(arch::region_matches(stm_off, arch::CLOSED_RBAR, 0));
    assert(!arch::region_matches(stm_off, 0x20010000u, 0x20010041u));
    const auto canon = arch::canonical_region(0x20010000u, 0);
    assert(canon.rbar == 0 && canon.rlar == 0);
  }

  // ---- 戻り先の権威: 台帳に記録した値がそのまま復元され、範囲外は false ----
  {
    static shizuku::caller_return_record records[34];
    thread_t t;
    t.return_records = records;
    assert(thread_t::ledger_accessor::record_caller_return_authority(
        t, 3, 0x1001u, 0x20001000u, 1, 2, 0));
    uintptr_t pc = 0, sp = 0;
    bool priv = true;
    assert(thread_t::ledger_accessor::restore_caller_return_authority(t, 3, pc, sp, priv));
    // 記録した ret_privileged=1 (= 戻り先は特権) がそのまま特権として戻る。
    assert(pc == 0x1001u && sp == 0x20001000u && priv);
    // 窓は戻り権威に含めず、復帰時に呼び手の現在行から求める。
    // 非特権の戻り先 (ret_privileged=0) は非特権として戻る。
    assert(thread_t::ledger_accessor::record_caller_return_authority(t, 4, 0x2001u, 0x20002000u, 0,
                                                                    1, 0));
    assert(thread_t::ledger_accessor::restore_caller_return_authority(t, 4, pc, sp, priv));
    assert(pc == 0x2001u && sp == 0x20002000u && !priv);
    // 範囲外の段は記録も復元も失敗する (user stack の値に逃げない)。
    assert(!thread_t::ledger_accessor::record_caller_return_authority(t, 34, 1, 1, 0, 0, 0));
    assert(!thread_t::ledger_accessor::restore_caller_return_authority(t, 34, pc, sp, priv));
    // depth 0 の push 前に pop 側が depth-1 を引いても (unsigned 回り込み) 失敗する。
    assert(!thread_t::ledger_accessor::restore_caller_return_authority(
        t, static_cast<uint32_t>(0) - 1u, pc, sp, priv));
    // 退避域が無いスレッドは記録できない。
    thread_t none;
    assert(!thread_t::ledger_accessor::record_caller_return_authority(none, 0, 1, 1, 0, 0, 0));
  }
  return 0;
}
