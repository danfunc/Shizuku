#set page(margin: 16mm)
#set text(lang: "ja", size: 9pt)
// 表題 (=) には番号を振らず、節 (==) を 1 から数える。
#set heading(numbering: (..n) => { let v = n.pos().slice(1); if v.len() > 0 { v.map(str).join(".") + "." } })
#set table(inset: 4pt, stroke: 0.4pt)
#show table: set text(size: 7.5pt)
#show raw.where(block: true): set text(size: 7.5pt)

= object が触れる範囲の表と、arch の能力宣言 (設計案)

状態: 設計案 (2026-12-22)。ソース変更なし。行番号はすべて `19966fb`。
*[事実]* はソースか生成物で確かめたこと、*[推定]* は未確認のこと。印のない規則と署名は、この設計で決めること。

方針: arch / chip / board に残すのは、機械語、チップ固有の番地、レジスタ操作、性質の宣言だけとする。判断は共通側に置く。分岐は能力の名前で行い、能力の有無は必ず宣言させる。

== 現状

★ は IPC の速い経路から読まれるもの。C6 の行は U-mode 構成 (既定) の話である。

#table(
  columns: (1.5fr, 1.5fr, 2fr, 2.6fr),
  [範囲の情報], [書き手], [読み手], [守り方],
  [*貸与窓* ★ \ object 行の `region_base/limit` (`uint32_t`) \ `kernel_object.hpp:209`],
  [`GRANT_REGION` \ `handler.cpp:602-641`。\ 初期化 `:183`],
  [`return_region` `kernel_object.hpp:474`、`resolve_method_view_into` `:627`、`callee_request` `handler.cpp:762`],
  [書き手は `table_guard` で 1 人。2 コアは行の `seq` (奇数 = 書込み中)、1 コアは素の読み書き (`:218-248`)。窓を変えると行の `generation` も進み、記述子が STALE になる],
  [*貸与窓の写し* ★ \ 記述子 `:286`、`context_t` (`armv8m.hpp:117`、`armv6m.hpp:53`、`rv32.hpp:106`)],
  [`publish_descriptor` `:415`、`set_region_window`],
  [`snapshot_descriptor` `:376`、復帰時の窓の書込み],
  [記述子は自分の `seq` と `target_generation`。context は持ち主の thread だけが使う],
  [*armv8m* ★ `s_object_windows` + `s_object_window_seq` \ `armv8m.hpp:622`],
  [`set_object_bounds` `:761`。repo 内の呼び手は selftest だけ],
  [`ensure_object_window` `:984` ← `armv8m_prepare_resume` (`armv8m_resume.hpp:55`)],
  [object ごとの版。CAS で奇数にし、中身を書き、偶数で公開 (全部 SEQ_CST)。読み手は版を前後で比べ、揃わなければ空の窓を張る],
  [*armv6m* ★ `s_object_windows` \ `armv6m.hpp:221`],
  [`set_object_bounds` `:229`],
  [`ensure_object_window` `:259` ← `arch_glue_v6m.cpp:169`、`dispatch.cpp:411,522`],
  [*何もない*。版も順序付けもなく、`programmed==id` なら戻る (`:261`)],
  [*C6* ★ `g_c6_stage1_u_bounds` / `driver_bounds` \ `trap.cpp:89-90`],
  [selftest (`c6_stage1_safety.cpp` \ `:1605-1629`) が欄を直接書き、`update_precomputed()` を呼ぶ],
  [`context_to_frame` `trap.cpp:528-622`、`user_stack_bounds` `:1358`、`switch_object_pmp` `:1379`、`enter_u_object` `:1396`],
  [1 コア。`pmp_epoch` (`pmp_c6.hpp:79`) で古い値を見分ける。書込み中の印はない。2 object 固定],
  [*張ってある窓の記憶* ★ (コアごと)],
  [窓を張る側 (例外の中)],
  [同左],
  [armv8m: 持ち主 + 版 `:703`、region 値の影 `:715`、DSB 待ちの印 `:717`。armv6m: 持ち主 `:224`、stack 値 `:225`。C6: `s_pmp_shadow` `trap.cpp:186`],
  [*object ごとの U 側入口* ★ \ armv8m `s_entry_slots` `:638`、C6 `u_return_trampoline`],
  [`register_object_stubs`、C6 は上の selftest],
  [`set_entry_for_object` `:643`、`trap.cpp:574,1407`],
  [1 語の書込みだけ。対象が走る前に登録する約束],
)

- *[事実]* どの `.S` もこれらの表の offset や記号を使っていない。asm が offset を持つのは `context_t` の `sp / exc_return / fp / psplim / control` だけ (`armv8m_ctx.S:40-43`、`armv6m_ctx.S:18-19`)。よって表の形は変えてよい。`context_t` の形は変えない。
- *[事実]* 文字列で縛る試験がある: `chips/esp32_c6/test_trap_static.py:181-201` (bounds)、`:388-428` (object 行)。型名で縛るのは `svc_ram_instances.hpp:16-18`。該当する段で同じ commit で直す。
- *[事実]* armv6m の不具合: 張ってある object の窓を登録し直しても、同じコアでは別の object の窓を張るまで古い窓が残る。
- *[事実]* RP2040 の 2 構成は heap が約 93 / 99 KiB (`__HeapLimit - __end__`) で、object arena の 128 KiB (`handler.cpp:228`) が取れない。2026-10-22 の実機記録も `PANIC: no room for the object arena` で止まっている (`.handoff/rp2040-v3-check-20261022/cdc4.log`)。段 14 までは、armv6m の変更を実機で確かめられない。

== 共通側の口

`internal_headers/shizuku/object_bounds.hpp` に置き、`KERNEL_OBJECT::BOUNDS` という別名で object システムが所有する。

```cpp
struct address_range { uintptr_t base = 0, limit = 0; };          // [base, limit)。limit == 0 は「無し」
enum bounds_attribute : uint32_t { BOUNDS_NONE = 0, BOUNDS_DEVICE_ACCESS = 1 };
struct object_bounds { address_range code, data, mmio; uint32_t attributes = BOUNDS_NONE; };
enum class bounds_error { OK, BAD_ID, BUSY, EXHAUSTED, NOT_REPRESENTABLE, NOT_PERMITTED };

template <class ARCH, size_t N, unsigned CORES> class object_bounds_table {   // 記憶域は static inline の列
  uint32_t version[N];                      // 0 = 未登録、奇数 = 書込み中、偶数 = 公開済み
  typename ARCH::protection_image image[N]; // 前計算したレジスタ値 (中身を見るのは arch だけ)
  object_bounds bounds[N];                  // 元の範囲
  address_range grant[N];                   // 貸与窓 (段 10 で object 行から移す)
  uintptr_t user_entry[std::bit_ceil(N)];   // object 専用の U 側入口
  uint32_t programmed_id[CORES], programmed_version[CORES];
public:
  static bounds_error set(uint32_t id, const object_bounds &);    // 登録・登録し直し (特権、thread mode)
  static bounds_error revoke(uint32_t id);                        // 空の image を新しい版で公開
  static bool read(uint32_t id, object_bounds &out, uint32_t &version);
  static bool activate(uint32_t id, uint32_t core);               // ★ 切替え。false = 空の窓を張った
  static void invalidate(uint32_t core);                          // レジスタを消した後に呼ぶ
  static bool set_user_entry(uint32_t id, uintptr_t entry);       // 0 で既定へ戻す
  static uintptr_t user_entry_of(uint32_t id);                    // ★
};
```

列を分けるのは、版だけを読む「同じなら何もしない」経路の番地計算を今と同じ (`id << 2`) に保つためである。保護を持たない構成では `grant` 以外の列を持たない。

=== 不変条件

+ `set` は、すべての範囲が表せて許可されているときだけ公開する。失敗したら表を変えない。`mmio` は `BOUNDS_DEVICE_ACCESS` があるときだけ認める。
+ `HAS_OBJECT_CODE_RANGE` の構成では、`set_user_entry` は登録済みの code 範囲の内側だけを受け付ける。`set` は入口を 0 に戻し、入口が 0 の object が U へ戻ろうとしたら止める。
+ `image[id]` は常に `bounds[id]` から計算した値で、同じ版で公開する。書くのは `set` / `revoke` だけ。
+ U へ戻る直前に必ず `activate` を通る。特権へ戻るときは呼ばない (今と同じ)。
+ `activate` は、未登録・書込み中・版の不一致なら `ARCH::EMPTY_IMAGE` を張り、`programmed_id` を無効にする。code の範囲を要する構成 (C6) は、そのうえで今と同じく `stop(0xE004)` する。
+ 版は使い切ったら登録を断る (`>= UINT32_MAX - 1`。今の armv8m と同じ)。
+ 走っている object を登録し直すと、書込みの途中で U へ戻った場合に空の窓になる。止まる側に倒す動作であり、避けたい呼び手は対象を止めてから登録する。
+ `grant` は `image` に含めない。書き手は今と同じ順 (`table_guard` → 行の `seq` を奇数 → 書込み → 行の `generation` → `seq` を偶数) を守り、読み手も行の `seq` で確かめる (1 コアは今と同じ素の読み書き)。

=== 2 コアのときの順序

- 書き手: `cas32` で版を偶数 `v` → `v+1`。続く中身は 1 語ずつ `store_release32`、最後に `v+2` を `store_release32`。*この最後の書込みが公開点*である。
- 読み手: 版を `load_acquire32` → 中身を 1 語ずつ `load_acquire32` → 版をもう一度読む。新しい中身を 1 語でも見れば、release / acquire の対により 2 度目の版は `v+1` 以上に見えるので、混ざった値は通らない。SEQ_CST は要らない。
- もう一方のコア: `activate` のたびに `programmed_version[core]` と `version[id]` を比べ、違えば古いと判定して張り直す。`programmed_*` は自コアの例外の中だけで触るので、同期は要らない。
- *保証の限界*: `set` / `revoke` が戻っても、他コアで走行中の U は次に `activate` を通る (SVC か PendSV から U へ戻る) まで古い窓を使える。今の armv8m と同じである。メモリの再利用まで待つ仕組みは `descriptor_eager_revoke.typ` §9 の doorbell の担当で、ここでは足さない。
- 1 コアの構成では、`if constexpr (CORES == 1)` で relaxed 読み + signal fence にする (`generation_load_acquire` と同じ形。`kernel_object.hpp:229`)。

== 各 arch が宣言するもの

#table(
  columns: (2.2fr, 1fr, 2.6fr, 1fr, 1fr, 1.2fr, 0.9fr),
  [能力 (arch / chip が宣言)], [型], [意味], [armv8m], [armv6m], [C6 (U-mode)], [C5],
  [`HAS_OBJECT_PROTECTION`], [`bool`], [非特権の object を範囲に閉じ込められる], [true], [true], [true \ (無効構成は false)], [false],
  [`PROTECTION_GRANULE_BYTES`], [`uint32_t`], [範囲の最小単位。0 = 保護なし], [32], [256 (2 の冪、2 KiB 以上は 1/8 刻み)], [4], [0],
  [`HAS_OBJECT_CODE_RANGE`], [`bool`], [実行できる範囲も object ごと。登録が必須になる], [false], [false], [true], [false],
  [`HAS_OBJECT_USER_ENTRY`], [`bool`], [object 専用の U 側入口を持てる], [true], [false], [true], [false],
  [`REBUILDS_UNPRIVILEGED_RESUME_FRAME`], [`bool`], [非特権へ戻るフレームの特権と掃除の種別を台帳から作り直す (`set_unprivileged_resume_metadata` / `trusted_stack_top` が必須)], [false], [false], [true], [true],
  [`GRANT_ACCESS`], [enum], [貸与窓で許す操作], [READ_ONLY], [READ_ONLY], [READ_WRITE], [NONE],
  [`GRANT_ROUNDS_OUTWARD`], [`bool`], [貸与窓が要求より外へ広がりうる], [true (最大 31 B)], [false (断る)], [true (先頭側に最大 3 B)], [false],
  [`GRANT_CLEARED_BY_RESUME_FRAME`], [`bool`], [戻りのフレームを作る関数が窓を閉じておく (今の `GRANT_REGION_INDEX` の有無)], [true], [true \ (この経路は未使用)], [false], [false],
  [`OBJECT_WINDOW_AT_RESUME`], [`bool`], [窓の切替えを復帰直前の 1 回にまとめる], [true], [false], [false], [false],
  [`HAS_STACK_WINDOW` \ (`context_t`)], [`bool`], [stack 窓を fault で伸ばす], [false], [false], [true], [false],
  [`STACK_WINDOW_ALIGN`], [`uintptr_t`], [thread stack の揃え (既存)], [32], [4096], [8], [8],
  [`RESTRICT_UNPRIVILEGED_CREATE`], [`bool`], [非特権の生成者は非特権の object だけ作れる], [false], [false], [true], [false],
)

#table(
  columns: (2.2fr, 1fr, 2.6fr, 1fr, 1fr, 1.2fr, 0.9fr),
  [容量 (製品の構成 `kit.bzl` が宣言)], [型], [意味], [RP2350], [RP2040], [C6], [C5 / C5 BLE],
  [`OBJECT_COUNT` / `CPU_COUNT`], [既存], [表の行数 / コア数], [72 / 2], [72 / 2], [72 / 1], [72 / 1],
  [`BOOKKEEPING_BYTES`], [`size_t`], [thread 表と台帳の置き場 (32 bit での値)], [65536], [65536], [65536], [65536 / 16384],
  [`OBJECT_ARENA_BYTES`], [`size_t`], [object に貸す heap], [131072], [131072 (足りない。段 14)], [131072], [131072 / 57344],
  [`OBJECT_PROTECTION_REQUIRED`], [`bool`], [この製品が保護を前提にする], [true], [true], [U-mode 設定に従う], [false],
)

上の表は現在の動作をそのまま写した値である。`kMaxObjectWindows` は廃止し、表を `OBJECT_COUNT` 行にする。C6 の `HAS_OBJECT_PROTECTION` は `SHIZUKU_C6_UMODE` の define から決まるので、define が漏れた翻訳単位は `OBJECT_PROTECTION_REQUIRED` との不一致でコンパイルが止まる。

次の例は clang 23 と arm-none-eabi-g++ で、宣言漏れ・関数漏れ・構成との不一致が検出されることを確かめた。能力の項目は 2 つに絞ってある。

```cpp
template <class A> concept protection_backend =
  requires {
    requires std::same_as<decltype(A::HAS_OBJECT_PROTECTION), const bool>;
    requires std::same_as<decltype(A::PROTECTION_GRANULE_BYTES), const uint32_t>;
  } && (!A::HAS_OBJECT_PROTECTION ||
        requires(const object_bounds &b, typename A::protection_image &i, uint32_t core) {
          { A::encode_object_image(b, i) } -> std::same_as<bool>;
          { A::write_object_image(i, core) } -> std::same_as<void>;
        });
template <class A, bool REQUIRED> struct protection_check {
  static_assert(protection_backend<A>, "能力を宣言し、有るなら関数も用意すること");
  static_assert(A::HAS_OBJECT_PROTECTION == REQUIRED, "製品の構成と arch の保護が食い違う");
  static_assert(A::HAS_OBJECT_PROTECTION == (A::PROTECTION_GRANULE_BYTES != 0));
};
template struct protection_check<ARCH, OBJECT_PROTECTION_REQUIRED>;   // config_template.hpp.in の末尾
```

ほかに止める組合せ: `HAS_OBJECT_CODE_RANGE`・`HAS_STACK_WINDOW`・`OBJECT_WINDOW_AT_RESUME` のどれかが true で保護なし、保護ありで `GRANT_ACCESS == NONE`。
`requires { ARCH::能力; }` の形の分岐は禁止し、`if constexpr (ARCH::能力)` だけにする。直す所: `thread.cpp:75,100`、`thread.hpp:65`、`native_call.hpp:41,308-337,350,418,769`、`dispatch.cpp:103`、`svc_attributes.hpp:68-70`、`rv32.hpp:308,391,412`。

== arch に残る関数

```cpp
struct protection_image;                                   // arm: data, mmio。C6: CSR 6 語 + code
static constexpr protection_image EMPTY_IMAGE;             // 何も許さない値 (C6 は stack 欄の cfg を含む)
static bool encode_object_image(const object_bounds &, protection_image &);        // 表せなければ false
static bool mmio_permitted(address_range);                 // DMA / PIO / PPB。番地は chip 側
static bool region_range_representable(uintptr_t base, uintptr_t limit);           // 貸与窓。全 arch が持つ
[[gnu::always_inline]] static void write_object_image(const protection_image &, uint32_t core);
[[gnu::always_inline]] static void protection_barrier(uint32_t core);              // arm: DSB、C6: 空
```

*前計算した値は、arch が型を決め、共通の表がその型の列として持つ。* 理由: 範囲と同じ版で守れるので、取り違えが起きない。共通側は中身を知らずに済む。x64 はこの型にページ属性を入れればよい。

「同じ値なら書かない」処理は、共通の部品 `slot_shadow<Entry, SLOTS, CORES>::program(core, slot, entry, write)` にする。実体はレジスタの写しなので arch が持ち、`write_object_image` と stack 窓の書込みから使う。armv8m の初期値「未知」、armv6m の初期値 `{0, 0}`、DSB の遅延の有無は今のまま保つ。

速い経路で命令が増えない根拠:
- 範囲の変換は `set` のときだけで、切替えは表の値を読んで書くだけ。これは今と同じである。
- `activate` は今の `ensure_window` (`object_window.hpp:23`) と同じ形の template で、表の番地は定数になる。
- *[事実]* 試しコンパイル (arm-none-eabi-g++ `-O2 -mcpu=cortex-m33`。repo の toolchain ではない) では、`owner_id` を除いて読みを `load_acquire32` にすると、`ensure_window` 1 本が 53 → 52 命令になった。SEQ_CST と acquire の読みはどちらも `lda`、書きはどちらも `stl` だった。
- *[推定]* C6 は、2 つの owner との比較と `shizuku_c6_is_authorized_u_object` の再確認が添字 1 回に替わるので、減る見込み。
- *[事実]* 基準の `rp2350_pico2_w.elf` では `ensure_object_window` が flash (`0x10000dc8`) にあり、SRAM から veneer 経由で呼ばれる。この作業では配置を変えない。`activate` にも同じ属性と `svc_ram_instances.hpp` の登録を付ける。

メモリの増分 (72 行、計算値): armv8m / armv6m は約 +1.7 KiB。C6 は約 +5.4 KiB。貸与窓の列でさらに 576 B (object 行は 128 B のまま縮まない)。

== 実装の段

各段は 1 commit、30 分程度。共通の確かめ方 (`H=~/github/Shizuku/.handoff/refactor-20261222`、`$H/base` は `19966fb` で採取済み):

```
$H/build6.sh <worktree> $H/stepN <rbuild の worktree 名>      # 6 構成を作る
python3 -I $H/compare6.py $H/<前の段> $H/stepN '<関数の正規表現>'   # 生成物の一致と、関数ごとの命令数
rbuild test --//configs:board=esp32_c6 <試験>                 # 試験の一覧は .handoff/bench/both.sh の 10 行目
```

正規表現は次の 3 つを使う。*IPC-RP*: `svc_handler|svc_detail|svc_dispatch|prepare_restore|pendsv_dispatch|ensure_object_window|activate`。*IPC-C6*: `context_to_frame|ecall_|enter_u_object|switch_object_pmp|activate`。*V6*: `restore_region_window|object_window|activate|svc_dispatch`。
「一致」は `compare6.py` が `IDENTICAL` を出すこと。C5 は `.bin` しか残らないので一致だけを見る。名前や inline の境界が変わる段では、増減の合計で判断する。静的な命令数は実行命令数ではないので、段 6・8・10 は dev へ入れた後に `both.sh` で RP2350 と C6 の実機値も比べる。

#table(
  columns: (0.35fr, 2.7fr, 0.8fr, 2fr, 2.5fr),
  [段], [内容], [動作], [生成物 / 命令数], [足す試験 (assert の中身)],
  [1], [armv6m の MPU 書込み・コア番号・`dsb/dmb/isb` を、既定値つきの template 引数 `Port` へ括り出す (`armv6m<8,2>` の綴りは不変)。host で偽の `Port` を渡せるようにする], [不変], [6 構成とも一致], [偽の `Port` で `apply_stack_window` を 2 回呼び、2 回目は書込みが 0 回],
  [2], [*失敗する試験を先に足す*。`//arch/armv6m:object_window_reregister_test` (`tags=["manual"]`)。失敗の出力を commit 文に残す], [不変 \ (試験のみ)], [6 構成とも一致], [id 5 を窓 A で登録 → 張る → 窓 B で登録し直す → 張る: 最後に書かれた data の RBAR/RASR が B。空で登録し直すと RASR が 0。コア 0 / 1 の両方],
  [3], [`arch/armv8m/object_window.hpp` の 2 関数を `object_bounds.hpp` へ移す。使うのはまだ armv8m だけ], [不変], [6 構成とも一致。IPC-RP], [既存の `object_window_direct_trim_test` の include 先だけを替える (assert は不変)],
  [4], [*armv6m の不具合を直す*。版の列を足し、`set_object_bounds` / `ensure_object_window` を段 3 の関数に載せる。段 2 の `manual` を外す], [*変わる* \ (RP2040)], [RP2040 の 2 構成だけ変わる (版の読みと照合が増える)。他 4 構成は一致。V6 の増分を記録], [段 2 が通る。加えて、版が奇数なら空の窓を張る / 奇数のとき登録が false / 同じ版なら書込み 0 回],
  [5], [§3 の能力を 4 arch で宣言し、concept と `protection_check` を足す。`requires` による分岐を `if constexpr` へ。host 用の手書き config にも宣言を足す], [不変], [6 構成とも一致], [コンパイル時: 宣言を 1 つ欠いた型と関数を欠いた型が `!protection_backend`。4 arch の値を表どおり `static_assert`],
  [6], [`object_bounds_table` を作り、armv8m / armv6m の表・版・`programmed` を移す。arch に encode / write を残す。selftest と `svc_ram_instances.hpp` の名前を直す], [不変], [RP 4 構成は番地と表の大きさが変わる。ESP は一致。IPC-RP・V6 が増えない], [`arch/*/object_window_test` の assert を新しい口へ移す (数も期待値も減らさない)。`read` が元の範囲を返す / 失敗した `set` の後も版と中身が不変 / 64 bit host で 4 GiB 超の番地が切れない],
  [7], [`user_entry` の列を作り、`s_entry_slots` を移す。stub image の複製は arch に残す], [不変], [RP2350 だけ番地が変わる。IPC-RP が増えない], [`armv8m_object_stub_test` を移す: 既定値、登録した id だけ変わる、範囲外は拒否、0 で既定へ戻る],
  [8], [C6 の 2 変数を表へ移す。`context_to_frame` ほか 3 か所の検索を添字へ、selftest の直接書込みを `set` へ。`role` は `BOUNDS_DEVICE_ACCESS` へ。code・入口・marker の検査は登録時へ移し、thread stack の検査は版ごとに 1 回のまま残す], [不変], [`esp32c6` だけ変わる。IPC-C6 が増えない], [偽の書込みで: 登録し直すと次の `activate` で書く / 同じ版なら書かない / `invalidate` 後は書く / 未登録は false / 属性なしの MMIO は拒否。`test_trap_static.py:181-201` は同じ性質を新しい名前で縛る],
  [9], [貸与窓の `uint32_t` を `uintptr_t` へ (`kernel_object.hpp` の `:209`、`:286`、`:299`、`:327`、`:485-495`、`:658`、`:848`、`handler.cpp` の `:56`、`:591`、`:637`)], [不変], [6 構成とも一致], [64 bit host: 4 GiB 超の番地を `GRANT_REGION` → `return_region` と記述子から同じ値で読める],
  [10], [貸与窓を object 行から `grant` 列へ移す。行の `seq` と `generation` の順は §2 のまま], [不変], [6 構成とも変わりうる。*IPC-RP・IPC-C6 が増えたら commit せず報告する*], [`object_row_snapshot_test`: 行の `seq` が奇数か前後で違えば閉じた窓。`test_trap_static.py:388-428` を更新],
  [11], [`SHIZUKU_RP2040` の判断 5 か所を消す。`handler.cpp:615`・`dispatch.cpp:505`・`thread.cpp:129` は常に `region_range_representable` を呼ぶ (armv8m / rv32 は今の動作どおり常に true を返す)。`handler.cpp:1209,1232` は `ARCH::load_acquire32` に統一], [不変], [6 構成とも一致。IPC-RP・IPC-C6], [armv8m / rv32 は true、armv6m は既存の `region_range_test` の値],
  [12], [`SHIZUKU_C5_BLE` の大きさ 2 か所 (`handler.cpp:159,225`) を `kit.bzl` の容量へ。64 bit host の簿記は 32 bit の値の 1.5 倍 (今の 96 KiB)], [不変], [6 構成とも一致。`--config=esp32c5_ble` を前後で作り `.bin` を比べる], [既存の簿記の `static_assert` を残す。構成ごとの値を `static_assert`],
  [13], [armv8m の登録を厳密にする。今は許可しない MMIO でも true を返して窓なしになり、32 B 未満の端は外へ丸める。どちらも拒否に変える (貸与窓の丸めは変えない)], [*変わる* \ (RP2350)], [RP2350 だけ `set` の中が変わる。IPC-RP は一致], [DMA にかかる MMIO は `NOT_PERMITTED`、端が揃わない data は `NOT_REPRESENTABLE`、失敗後も前の窓が残る],
  [14], [RP2040 の `OBJECT_ARENA_BYTES` を heap に収まる値へ (*§8 の確認 1 の後*)], [*変わる* \ (RP2040)], [RP2040 の 2 構成だけ定数が変わる], [実機で起動し、selftest の失敗が 0。段 4 の動作もここで実機確認する],
)

補足:
- `SHIZUKU_BOOT_STAGE_TRACE` を伴う `#if` は診断用なので、段 11 では触らない。残った `SHIZUKU_RP2040` がこれだけになることを grep で確かめる。
- 段 8 の前まで、C6 の selftest は「窓の表を持たない」側の枝を通る (`unprivileged.cpp:69`)。試験件数を変えないため、段 6 でこの条件を `HAS_OBJECT_PROTECTION && !HAS_OBJECT_CODE_RANGE` に替える。
- 不変条件 1 が armv8m で完全に成り立つのは段 13 から。段 6 から 12 までは、armv8m の `encode_object_image` に今の緩い動作 (丸め、許可しない MMIO は空の窓で成功) を残す。
- 段 6 の後の登録・切替えの口 (`set` / `activate` と arch の関数) が、x64 が合わせる対象になる。
- 段 6 の実装で変えた点: (a) arch は表の型を `bounds_table` として持ち、行数は `kMaxObjectWindows` のまま (arch の切替え関数が `OBJECT_COUNT` を知れないため。`KERNEL_OBJECT::BOUNDS` は未追加)。(b) `activate` は always_inline で値を返さない。配置と inline の境界は arch の `ensure_object_window` に残した (呼ぶ側の命令数を変えないため)。`bool` が要るのは段 8。(c) `protection_backend` は encode / write をまだ要求しない (C6 が段 8 まで持たないため)。
- 段 8 の実装で変えた点: (a) `activate` が `bool` を返すのは 1 コアの構成だけで、写しを取らず表の image を直接書き、書き直したときに `on_write(id, version)` を呼ぶ (thread stack の検査を置く)。(b) C6 の image は code の範囲も持つ (ECALL のたびに 28 B の行の番地を計算しないため)。(c) U へ入れるかの判定は入口の 1 語 (`enterable`)。`set` / `revoke` が入口を消し、`set_user_entry` は公開済みの code の内側だけを受け付ける。(d) 表を書き換える口は `set` / `revoke` / `set_user_entry` だけで、chip と selftest は列へ代入しない。
- 段 8 の後の修正: 1 コアの構成は、速い経路が読む版・入口・image を 1 つの塊 (`one_core`) に、いま張ってある object と版を 1 組 (`programmed_one`) に置く。列ごとの別々の変数だと RV32 は列ごとに上位番地を作り直す。表の外からは `version_of` / `image_of` で引く。2 コアの構成の配置は変えない。
- 段 13 の実装: arch は `mmio_permitted(address_range)` を宣言する (armv8m は DMA / PIO / PPB にかかる範囲を false、他は true)。`set` は false なら `NOT_PERMITTED`。armv8m の `encode_object_image` は data / MMIO の端が 32 B に揃わなければ false (`NOT_REPRESENTABLE`)。`limit <= base` と `base == 0` は今までどおり窓なしで成功する。

== この後に続く部分

- *ARM 直書き*: `services.cpp`・`service_profile.cpp`・`dispatch.cpp:923` の `mrs` / `cpsid` / `svc` を、arch の `in_exception()`・`irq_save()`・`irq_restore()`・`service_call()` へ移す。`IS_ARMV8M` は `HAS_SERVICE_RESUME_GATE` のような性質の名前に替える。
- *スタック余白*: 「呼び先が 1 回はカーネルを呼び返せる」式を共通側の 1 本にする (今は `armv8m.hpp:478,488,839`、`armv6m.hpp:62`、`rv32.hpp:291,304,406,521` に重複)。arch はフレームの大きさ・記録の大きさ・`CALL_HEADROOM` だけを宣言する。
- *C5 / C6 のボード層*: 時刻・panic・stub の同形の実装を共通の RV32 ボード部品へまとめ、番地と IRQ 番号だけを chip に残す。C5 と C6 の `trap.cpp` の共通化は、段 8 が落ち着いてから別に設計する。

== 判断が分かれた点

#table(
  columns: (1.6fr, 1.6fr, 3fr),
  [選んだ案], [捨てた案], [理由],
  [レジスタ値は共通の表の列、型は arch], [arch が別の表で持つ], [範囲と版が離れると、armv6m と同じ取り違えがまた起きる],
  [object 行とは別の表], [128 B の object 行に埋め込む], [行の空きは約 20 B で、範囲と image の両方は入らない。行の `seq` は 1 コアで動かず、版に使えない],
  [列ごとの配列], [1 行 1 構造体], [版だけを読む経路に、番地の乗算を足さない],
  [全 object 分の行 (C6 も)], [C6 は 2 行のまま], [検索がなくなり、上限の判断も要らない。約 5.4 KiB と引き換え],
  [貸与窓は行の `seq` で守る], [表の版で守る], [API 4 が 2 つの版を確かめることになり、命令が増える],
  [容量は製品の構成が宣言], [arch が宣言], [C5 BLE の値はチップではなく製品で決まっている],
)

== 利用者に確認すること

+ *RP2040 の arena*: 128 KiB は heap (約 93 / 99 KiB) に入らず、起動時に panic する。C5 BLE と同じ 56 KiB を提案する (段 14)。この値でよいか。
+ *C6 の貸与窓*: ARM は読み専用だが、C6 は書込みも許している (`pmp_c6.hpp:474`)。`GRANT_REGION` の説明は「読み専用の窓」(`handler.cpp:570`) である。C6 も読み専用に揃えてよいか。揃えるなら段を 1 つ足す。
+ *object の差し替え*: `OBJECT_REPLACE` は貸与窓も data / MMIO 窓も消さないので、新しい中身が前の窓を引き継ぐ (`handler.cpp:475-530`)。差し替え時に両方を消す動作へ変えてよいか。変えるなら段を 1 つ足す。
