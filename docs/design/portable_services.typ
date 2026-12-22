#set page(margin: 14mm)
#set text(lang: "ja", size: 8.5pt)
#set table(inset: 3pt, stroke: 0.4pt)
#show table: set text(size: 7.5pt)

= 共通側に残る ARM 直書き・スタック余白・C5/C6 ボード層

行番号は `024e2d8`。`object_bounds.typ` の「この後に続く部分」を実装するための一覧。

== 1. 直書き (arch / chip の口へ移す)

能力は全 arch が `constexpr bool` で宣言し、`concepts/arch.hpp` が要求する。分岐は `if constexpr (ARCH::能力)` だけにする。

#table(
  columns: (2.4fr, 2.4fr, 2.6fr, 2.6fr),
  [場所], [していること], [共通側の口], [各 arch が宣言するもの],
  [`services.cpp:11-18`], [IPSR で例外中かを見る (`__riscv` の枝は `__arm__` の内側で到達しない)], [`ARCH::in_exception()`], [ARM V2 の口を持つ arch だけ関数を用意 (`HAS_KERNEL_SERVICE_PORT`)],
  [`services.cpp:21-40`], [内部の調整 SVC (v8m は converter、v6m は `svc 0` と再開ラベル)], [`ARCH::service_call(api, a1, a2)`], [同上],
  [`services.cpp:54-62`、`service_profile.cpp:9-10`], [PRIMASK の退避・禁止・復元], [`ARCH::irq_save()` / `irq_restore(mask)`], [同上],
  [`dispatch.cpp:43-45, 934-939`], [再開 PC が内部 SVC のラベルかを見る], [`ARCH::at_service_gate(frame)`], [全 arch が関数を持つ (無ければ常に false)],
  [`dispatch.cpp:1024-1041`], [遅延した callee-saved の消去。`requires` で分岐しており、名前が変わると消去が黙って外れる], [`ARCH::scrub_on_resume(context, core)`], [`HAS_RESUME_SCRUB`。true なら関数が必須],
  [`thread.cpp:562`], [`IS_ARMV8M` で CFSR を種類に分ける], [(分類は `cost_probe` のまま)], [`HAS_CFSR_FAULT_STATUS`],
  [`stack_window.hpp:71-95`], [RV32 の `sw zero` 展開], [`arch/riscv/zero_window.hpp` へ移す (名前は同じ)], [(既存の `zero_stack_window`)],
)

残すもの (診断専用・製品経路でない): `xip_cost.hpp:15-28` (RP2350 の XIP カウンタの番地)、`svc_inline_cnt.hpp` (RP2350 の DWT 計測、ARM 限定の `#if` の内側)。`armv8m_abi.hpp`・`armv8m_svc.hpp`・`rv32_abi.hpp` は置き場所が `internal_headers` でも中身は arch の実装なので、並行作業との衝突を避けて今は動かさない。`services.cpp` の `#if defined(__arm__)` は「このファイルが定義を出すか」の選択 (C6 は board 側が定義する) として残す。

== 2. スタック余白の式

今は同じ式が次に分かれている: `armv8m.hpp:478-507, 811-824`、`armv6m.hpp:100-115`、`rv32.hpp:300-332, 440-458, 555-570`、`dispatch.cpp:277-283`。

置き場は `internal_headers/shizuku/stack_budget.hpp` (arch ヘッダから引くので `arch_internal_header_files` に足す)。

- arch が宣言するもの: `EXC_FRAME_MAX_BYTES` (実際のフレーム長は既存の `exc_frame_bytes(context)`)、`FAULT_CONTEXT_BYTES`、`CALL_HEADROOM`、カーネルが積む記録の大きさ (`CALL_RECORD_BYTES` ほか)、揃え。
- `kernel_reserve_bytes<ARCH>(extra)` = `extra + EXC_FRAME_MAX_BYTES + FAULT_CONTEXT_BYTES + CALL_HEADROOM`。呼び先が 1 回はカーネルを呼び返せる量。
- `call_record_fits(sp, limit, ceiling, record_bytes, reserve_below)`: x64 の `arch/x86_64/trap_policy.hpp` と同じ署名・同じ意味 (下限と天井の両方、引き算の形、範囲不明は拒否)。x64 はこの関数を引くだけでよい。
- `handler_return_room<ARCH>(sp, limit, header_bytes, frame_bytes)`: CALL の入口の余白。3 arch で同じ式。
- `stack_has_below(sp, limit, bytes)`: 下限だけを見る形 (`sp >= limit && sp - limit >= bytes`)。
- 整列、天井の有無、`limit == 0` の扱いは arch ごとに今と違うので、呼び手側の条件として残す (値と条件は変えない)。
- 生成命令が増える所は載せ替えない: `dispatch.cpp` の下限比較、`armv8m` の `call_stack_has_room`、`rv32` の `call_record_room_at` の U の枝。`dispatch.cpp` の予約量は `kernel_reserve_bytes` を使う。

== 3. C5 / C6 ボード層の重複

共通部は `boards/esp32_rv32/` に置き、SoC ごとの差は traits で渡す。クラス名・記号名は変えない。

#table(
  columns: (3fr, 3fr, 3fr),
  [重複 (`boards/esp32_c5` と `_c6`)], [共通化], [chip に残す差],
  [`init` (trap と割込みの初期化)], [`rv32_board::init<Soc>`], [`install_traps` / `interrupt_init` / `stop`],
  [`try_time_us` の SYSTIMER 読み、`time_us`、`cycles_per_us`], [`rv32_board::try_time_us<Soc>` ほか], [レジスタ番地、`TICKS_PER_US`、`systimer_now`],
  [`unprivileged_floor`、`panic`], [同上], [(差なし)],
  [`diag_printf` の RTC ring], [`rv32_board::ring_vprintf`], [ring の記号と大きさ],
  [他コア・DMA の未実装 stub], [`rv32_board::unimplemented`], [(差なし)],
)

このほか重複しているが今回は触らないもの: `chips/esp32_c[56]/trap.cpp` (別に設計)、`systimer.hpp` の SYSTIMER の定数、board ヘッダのクラス宣言。
