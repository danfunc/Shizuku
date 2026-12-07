# cut3 (`exp/ipc-cut3-small-20261207`) 効果・副作用計測

対象:
- 基点: `33c6a74` (`33c6a74b0992ca8f89526e158f7c93c292d8a8df`)
- cut3: `908ff94` (`908ff944d18b9676c56a6019ffd3575afbc51fac`, ブランチ `exp/ipc-cut3-small-20261207`)
- 根拠資料: `docs/record/measurements/rp2350-ipc-insn-audit-20261207-v3.md`（参照 worktree: `rp2350-ipc-insn-audit-20261207`）
- 実機 (`picotool`, `/dev/cu.*`) 不使用。製品コード・試験コードの変更なし。

## 1. RP2350 P→P 命令数 (ELF 再生)

### ビルドおよび再生コマンドと終了コード

両コミットとも `rp2350_pico2` + `measure_ram` (IPC フックなし) でビルドし、Unicorn 2.1.4 ベースの `trace.py` で再生した。

```sh
# ビルド (基点 33c6a74 / cut3 908ff94 共通)
bazel build --config=rp2350_pico2 --config=measure_ram //firmware:shizuku
# exit: 0 (基点・cut3 ともに成功)

# IPC フックなし確認
arm-none-eabi-nm -a <ELF> | grep shizuku_ipc_
# exit: 1 (一致 0 件、基点・cut3 とも)

# 再生 (depth1: 深さ 0→1→0, nested: 深さ 1→2→1)
uv run --offline --with unicorn --with capstone --with pyelftools python3 \
  /Users/ishigakiyua/github/Shizuku/.worktrees/rp2350-ipc-insn-audit-20261207/docs/record/measurements/rp2350-ipc-insn-audit-20261207/trace.py \
  <ELF> <PREFIX> depth1
# exit: 0

uv run --offline --with unicorn --with capstone --with pyelftools python3 \
  /Users/ishigakiyua/github/Shizuku/.worktrees/rp2350-ipc-insn-audit-20261207/docs/record/measurements/rp2350-ipc-insn-audit-20261207/trace.py \
  <ELF> <PREFIX> nested
# exit: 0
```

ELF SHA-256:
- 基点 `33c6a74`: `c242995ea6599e2919b79757f00d5f3b8c64ae28efd8dac39fc35ace39b69a47`
- cut3 `908ff94`: `dd1e0885be505e7cc4c3e43432b24e939339eac098832841d5f8808c8a9b4488`

### 実行命令数表 (基点 / cut3 × API 4 / 33 × 深さ 2 種)

基点 `33c6a74` では先行監査の期待値 (深さ `0→1→0`: 573 / 538、深さ `1→2→1`: 594 / 558) が完全に再現された。

| API / 深さ | 基点 `33c6a74` | cut3 `908ff94` | 差分 (cut3 − 基点) | 削減率 |
|---|---:|---:|---:|---:|
| API 4 / `0→1→0` (`depth1`) | 573 | 506 | −67 | −11.7% |
| API 33 / `0→1→0` (`depth1`) | 538 | 474 | −64 | −11.9% |
| API 4 / `1→2→1` (`nested`) | 594 | 563 | −31 | −5.2% |
| API 33 / `1→2→1` (`nested`) | 558 | 527 | −31 | −5.6% |

### 区間別内訳

| 計数区間 | API 4 `0→1→0` (基点→cut3) | API 33 `0→1→0` (基点→cut3) | API 4 `1→2→1` (基点→cut3) | API 33 `1→2→1` (基点→cut3) |
|---|---:|---:|---:|---:|
| 行きの SVC とディスパッチ | 14 → 14 (0) | 14 → 14 (0) | 14 → 14 (0) | 14 → 14 (0) |
| 行きの direct 本体から例外復帰 | 303 → 283 (−20) | 268 → 248 (−20) | 300 → 280 (−20) | 264 → 244 (−20) |
| call-entry / 子本体 / return stub | 23 → 23 (0) | 23 → 23 (0) | 23 → 23 (0) | 23 → 23 (0) |
| EXIT の SVC とディスパッチ | 14 → 14 (0) | 14 → 14 (0) | 14 → 14 (0) | 14 → 14 (0) |
| EXIT の direct 本体から caller 復帰 | 219 → 172 (−47) | 219 → 175 (−44) | 243 → 232 (−11) | 243 → 232 (−11) |
| **合計** | **573 → 506 (−67)** | **538 → 474 (−64)** | **594 → 563 (−31)** | **558 → 527 (−31)** |

再生アサーション (`trace.py`): 全 8 ケース (基点 4 + cut3 4) で `result=(0, 42)`、`CONTROL=2`、`SVC_Handler` 通過 2 回、`generic` 0 回、CALL/EXIT 各 1 回、MMIO 書込み 0 件、`dsb`/`dmb`/`isb` 0 件、全 PC が `[0x20000440, 0x20033484)` の SRAM 配置内であることを確認。

---

## 2. SRAM 容量・SVC 配置・ヒープ上限

### `arm-none-eabi-size` (Berkeley 形式)

```sh
arm-none-eabi-size base-33c6a74.elf cut3-908ff94.elf
# exit: 0
```

| ビルド | `text` | `data` | `bss` | `dec` | `hex` |
|---|---:|---:|---:|---:|---:|
| 基点 `33c6a74` | 213412 | 0 | 138388 | 351800 | `55e38` |
| cut3 `908ff94` | 215204 | 0 | 138388 | 353592 | `56538` |
| 差分 (cut3 − 基点) | +1792 | 0 | 0 | +1792 | — |

### セクション詳細 (`arm-none-eabi-size -A`, RAM / フラッシュ関連)

```sh
arm-none-eabi-size -A base-33c6a74.elf
arm-none-eabi-size -A cut3-908ff94.elf
# exit: 0
```

| セクション | 配置 | 基点 `33c6a74` (B) | cut3 `908ff94` (B) | 差分 (B) | 基点アドレス | cut3 アドレス |
|---|---|---:|---:|---:|---|---|
| `.flashtext` | FLASH | 496 | 496 | 0 | `0x10000000` | `0x10000000` |
| `.ram_vector_table` | RAM | 272 | 272 | 0 | `0x20000000` | `0x20000000` |
| `.uninitialized_data` | RAM | 576 | 576 | 0 | `0x20000200` | `0x20000200` |
| `.text` | RAM (copy_to_ram) | 153856 | 153856 | 0 | `0x20000440` | `0x20000440` |
| `.data` (`.time_critical*`, `.rodata*`, `.data*`) | RAM (copy_to_ram) | 54916 | 56708 | +1792 | `0x20025e00` | `0x20025e00` |
| `.bss` | RAM | 134952 | 134952 | 0 | `0x20033500` | `0x20033c00` |
| `.noinit` | RAM | 540 | 540 | 0 | `0x20054428` | `0x20054b28` |
| `.heap` (予約枠) | RAM | 2048 | 2048 | 0 | `0x20054644` | `0x20054d44` |
| `.stack1_dummy` | SCRATCH_X | 2048 | 2048 | 0 | `0x20080000` | `0x20080000` |
| `.stack_dummy` | SCRATCH_Y | 2048 | 2048 | 0 | `0x20081000` | `0x20081000` |

### SVC 到達関数の SRAM 配置確認 (`nm` / `objdump` / 静的呼出しグラフ)

- ベクタテーブル (`0x1000002c`, #11 `SVC_Handler`):
  - 基点: `0x20029285` (`SVC_Handler` = `0x20029284`)
  - cut3: `0x200299d9` (`SVC_Handler` = `0x200299d8`)
- `.flashtext` 内の全コードシンボル (89 件、`0x10000000..0x100001f0`) はブートベクタ・デフォルト ISR・`_reset_handler`・`data_cpy` のみで、`SVC_Handler` からは到達しない。
- `SVC_Handler` を起点とした直接分岐 (`bl` / `b` / `b.w`) の静的到達解析:
  - 基点・cut3 とも到達関数 **134 件すべてが SRAM 領域 (`0x20000440..0x2002bd00`)**、フラッシュ側到達 **0 件**。
  - 間接呼出し (`blx`) 18 件はすべて panic 時の出力経路 (`stdio_flush`, `_vsnprintf`, `stdio_out_chars_crlf`, `_out_rev`) に限られる。

### ヒープ上限 (リンカスクリプト `rp2350_ram.ld` とシンボル)

`bazel-bin/firmware/rp2350_ram.ld` より:
- `RAM(rwx) : ORIGIN = 0x20000000, LENGTH = 512k` (`0x20000000..0x20080000`)
- `__end__` / `end` / `__heap_start` が `.bss` + `.noinit` 直後のヒープ開始位置、`__HeapLimit` / `__heap_end` = `ORIGIN(RAM) + LENGTH(RAM)` (`0x20080000`)。

| 項目 | 基点 `33c6a74` | cut3 `908ff94` | 差分 |
|---|---:|---:|---:|
| `__bss_end__` | `0x20054428` | `0x20054b28` | +1,792 B |
| `__end__` (`end`, `__heap_start`) | `0x20054644` | `0x20054d44` | +1,792 B |
| `__HeapLimit` (`__heap_end`) | `0x20080000` | `0x20080000` | 0 B |
| **利用可能ヒープ上限** (`__HeapLimit - __end__`) | **178,620 B** (`0x2b9bc`) | **176,828 B** (`0x2b2bc`) | **−1,792 B** |
| 目安 `134,984 B` に対する余裕 | **+43,636 B** (充足) | **+41,844 B** (充足) | −1,792 B |

両 ELF とも 134,984 B 以上の要件を満たす (約 41–43 KiB の余裕あり)。

---

## 3. 既存失敗 4 件の再現確認 (`--//configs:board=esp32_c6`)

実行コマンド (基点 `33c6a74` と cut3 `908ff94` の双方で同一コマンドを実行):

```sh
bazel test --cache_test_results=no --test_output=errors --//configs:board=esp32_c6 <TARGET>
```

| ターゲット | 基点 `33c6a74` exit | cut3 `908ff94` exit | 判定・失敗理由 |
|---|---:|---:|---|
| `//tests/esp32_c5:armv6m_return_stub_test` | 3 | 3 | **既存失敗**。`arch/armv8m/armv8m_ctx.S` の return stub で `mov r2, r0` 直後に FP 退避/消去および整列命令が入っており、`instructions[:2] == ["mov r2, r0", "movs r1, #1"]` のアサーションに不一致。 |
| `//modules/esp_idf_support/firmware:test_build_env_fixture` | 3 | 3 | **既存失敗**。3 件中 `test_ota_profile_forwards_external_inputs_and_fails_closed` のみ `ERROR(esp32c6): idf.py set-target 失敗` で失敗。 |
| `//:dispatcher_v1_stack_ledger_test` | 1 | 1 | **既存失敗** (ビルド失敗)。`ld64.lld: undefined symbol: shizuku::chips::esp32_c6::plic_vector_mode::thread_stack_bounds(unsigned long&, unsigned long&)` (`arch/riscv/rv32.hpp` から参照)。 |
| `//:dispatcher_v1_3a_real_kobj_stack_test` | 1 | 1 | **既存失敗** (ビルド失敗)。同上の `thread_stack_bounds` 未定義シンボルによるリンク失敗。 |

4 件すべて基点 `33c6a74` と cut3 `908ff94` で同一の終了コード・同一の原因により失敗しており、cut3 による退行ではない。

---

## 4. 所見

1. **削減効果の仕組み**:
   - **行き (CALL)**: `armv8m_resume.hpp` で U 向け `stack_ceiling_invariant` と `shrink_stack_limit` を `if (ARCH::context_unprivileged(*context))` 内に移動したことで、P→P の行きで **API 4 / 33 とも一律 −20 命令** 削減された (`depth1`: 303→283 / 268→248、`nested`: 300→280 / 264→244)。
   - **帰り (`depth1`, `0→1→0`)**: `native_call.hpp` に `depth == 1u && floor == 0u && d == 0` 専用の 1-pop 分岐 (`CheckCallCount=false, WithResult=true`) を設けたことと、`init_resume_frame` による r0/r1 先行ゼロ除去、U-ceiling 移動が合わさり、EXIT 本体が **API 4 で −47 命令** (219→172)、**API 33 で −44 命令** (219→175) 削減された。API 4 と API 33 の EXIT 3 命令差は、`caller_via` が `CALL (1)` か `CALL_DESCRIPTOR (3)` かで分岐経路長が 3 命令異なるため。
   - **帰り (`nested`, `1→2→1`)**: `d == 1` (`d != 0`) のため `depth == 1u && floor == 0u` 分岐に入らず汎用 `unwind_in_place` を通る。そのため EXIT 本体の削減は U-ceiling 移動と `init_resume_frame` 分の **−11 命令** (243→232) に留まり、往復合計は両 API とも **−31 命令** となった。
2. **SRAM / サイズ副作用**:
   - `exit_method` (+692 B)、`svc_dispatch` (+680 B)、`forward_child_exit` (+480 B) などで 1-pop 専用展開が増えた結果、`.data` (`.time_critical*`) が **+1,792 B** 増加した。
   - ヒープ上限は `178,620 B` → `176,828 B` へ 1,792 B 減少したが、128 KiB arena 用目安 `134,984 B` を **+41,844 B** 上回っており問題ない。
   - すべての SVC 到達関数は引き続き SRAM に配置されている。
