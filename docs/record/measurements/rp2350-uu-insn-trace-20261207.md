# RP2350 U→U / U→P 命令数トレース (中間成果、2026-12-07)

**目的 (U→U − P→P の関数別分解と削減見積り) は未達。**

状態: **A は実行済み (事実)、B は静的読解による推定、C は未実行・未検証。**
U→U と U→P の命令数・store 数・DSB 数はまだ測っていない。

対象 ELF: `.evidence-inline-cnt/cut1-20261207/ce41059.elf` (読むだけ)
- sha256 `25cabe1d421e1632c2345914f38b4dd889bffdabef089d4529a62550afcfa83e`
- debug 情報あり (`.debug_info` ほか 10 セクション、`.symtab` あり)
- 計測フック無し: `nm -C` で `count_mpu|svc_inline|inline_cnt` に一致 0 件 (`probe` の一致は selftest の通常プローブ関数)
- 出自の注意: ログにファイル名 ce41059 は無く、ELF に commit hash は埋め込まれていない。`after-build.log` (rbuild, worktree `ipc-cut1-final-20261207`) とファイル時刻 15:23 から推定したもので、**ce41059 のビルドであることは未確認**。

## 実行したコマンドと結果

| # | コマンド | exit | 出力 |
|---|---|---|---|
| A | `$E/venv/bin/python docs/.../aggregate_p2p.py $E/ce41059.elf $E/after-depth1-4.raw $E/after-depth1-33.raw $E/after-depth1.log docs/.../p2p-function-insns.tsv` | 0 | `aggregate_p2p.out` |
| B | `/usr/bin/python3 docs/.../static_u_paths.py $TMPDIR/ce41059.dis $E/ce41059.elf $E/after-depth1-4.raw $E/after-depth1-33.raw docs/.../static-u-candidates.tsv` (`$TMPDIR/ce41059.dis` = `arm-none-eabi-objdump -d -C --no-show-raw-insn ce41059.elf`) | 0 | `static_u_paths.out` |
| C | `python3 -m py_compile trace_uu.py aggregate_p2p.py static_u_paths.py` | 0 | (構文のみ) |
| - | `trace_uu.py ... depth1` (unicorn) | - | **未実行**。前回の blocked の原因は下記 |

unicorn が動かない原因 (事実): `uc_mem_map` → `libunicorn` の `init_cache_info` が `sysctlbyname("hw.cachelinesize")` を呼び、sandbox が `Operation not permitted` で拒否する。その結果 SIGILL (exit 132)。sandbox 外での実行は拒否された。今回の指示どおり unicorn は使っていない。

## A. P→P の関数別命令数 (事実)

`after-depth1-{4,33}.raw` (479 / 452 行) を ELF と照合した結果:
- 全行のバイト列が `ce41059.elf` の PT_LOAD (VMA) と一致 (`aggregate_p2p.py:80` の assert)。raw は ce41059.elf と対応する。
- 行数が `after-depth1.log` の TRACE 件数と一致 (`aggregate_p2p.py:73`)。
- 全 PC が `arm-none-eabi-addr2line -a -f -C -i` で関数に属する (`aggregate_p2p.py:97`)。
- 関数別の合計が 479 / 452 (`aggregate_p2p.py:113`)。

| 関数 (外側フレーム) | 所在 | API4 (call_method) | API33 (call_descriptor) |
|---|---|---:|---:|
| `armv8m_svc_detail::exit_method` | internal_headers/shizuku/armv8m_svc.hpp | 162 | 164 |
| `armv8m_svc_detail::call_method` | armv8m_svc.hpp | 266 | 0 |
| `armv8m_svc_detail::call_descriptor` | armv8m_svc.hpp | 0 | 237 |
| `shizuku_armv8m_svc_handler` | armv8m_svc.hpp | 26 | 26 |
| `shizuku_armv8m_return_stub` | arch/armv8m/armv8m_ctx.S | 17 | 17 |
| `shizuku_armv8m_call_entry` | arch/armv8m/armv8m_ctx.S | 5 | 5 |
| `u_cost_child_worker` | source/selftest/rp2350_u_cost.cpp | 2 | 2 |
| `u_cost_parent_worker` | source/selftest/rp2350_u_cost.cpp | 1 | 1 |
| **合計** | | **479** | **452** |

store / barrier (raw と .stores から):
- API4: 命令 479、store 97 (うち PPB `0xE000xxxx` = 0)、MPU レジスタ store 0、DSB/DMB/ISB 0、svc 2
- API33: 命令 452、store 90 (うち PPB = 0)、MPU レジスタ store 0、DSB/DMB/ISB 0、svc 2

P→P では MPU への store も DSB も 0 である。これは期待どおり。

## B. U→U で増える可能性のある命令 (静的読解・推定)

**注意**: 以下は推定であり、実行数ではない。
- 数値は `static_u_paths.py` の結果。関数の全命令のうち「P→P の raw で一度も実行されなかった PC」を数えた**上限**である。P→P で不実行だった非 MPU 分岐 (freestanding_mem、kernel_object など) も含むので、MPU 区間だけの数ではない。
- 分岐ごとのアドレス範囲の数え上げは未完了。分岐条件が実行時の状態 (shadow の値、object window の version) に依存する箇所は数えられず「不明」。
- 1 行の数は、その file:line に属するインライン展開された全命令の数。

### B-1. 分岐・書込み箇所の上位 10 (MPU 区間、ce41059)

この表の数値は **P→P で未実行だった PC 数**である。U→U の差でも順位でもなく、削減判断に使えない。

| # | file:line | 内容 | P→P 未実行 PC 数 | 出現関数 |
|---|---|---|---:|---|
| 1 | `arch/armv8m/armv8m.hpp:719` | `region_matches`: 影 (`s_programmed_region`) と比較。同じなら書かない | 181 | call_method (region_program の展開先) |
| 2 | `arch/armv8m/armv8m.hpp:929` | `ppb::mpu->rnr = index` (MPU store) | 87 | ensure_object_window |
| 3 | `arch/armv8m/armv8m.hpp:931` | `ppb::mpu->rbar = rbar` (MPU store、rlar≠0 のとき) | 22 | ensure_object_window |
| 4 | `arch/armv8m/armv8m.hpp:934` | `ppb::mpu->rlar = 0` (無効化の store) | 43 | ensure_object_window |
| 5 | `arch/armv8m/armv8m.hpp:939` | `s_mpu_dirty[core] = true` (DSB の要否を立てる) | 39 | exit_method |
| 6 | `arch/armv8m/armv8m.hpp:996` | `switch_caller_protection` → `ensure_object_window(caller)` (U 呼び元の窓を戻す) | 32 | call_method |
| 7 | `arch/armv8m/armv8m.hpp:937-938` | 影の更新 (`shadow.rbar/rlar = want`) | 24 + 14 | exit_method / ensure_object_window |
| 8 | `internal_headers/shizuku/native_call.hpp:286` | `closed` 判定 (戻り先の窓を閉じるか) | 19 | exit_method |
| 9 | `internal_headers/shizuku/native_call.hpp:298` | `!caller_is_dispatch && !context_privileged` (U 呼び元の窓を戻すゲート) | 12 | exit_method |
| 10 | `internal_headers/shizuku/armv8m_resume.hpp:41` | U 再開の ceiling 検査 (`panic` は :43) | 18 | exit_method |

注記:
- 行 #2–#4 の書込みは、影が違うときだけ実行される (`armv8m.hpp:925-939`)。
- DSB (`mpu_sync`, `armv8m.hpp:943-946`) は各再開で最大 1 回。
- 行 #1 の 181 は call_method に展開された比較の全コピーの合計。実行されるのはその一部。

### B-2. U→U 1 往復の MPU 書込みの上限 (静的)

- 呼び (callee) の object window: DATA と MMIO の region_program → 各 3 store まで (`armv8m.hpp:987-992`, `:974-977`)。
- 呼び先 U の再開 (`armv8m_resume.hpp:41-53`, U 分岐): GRANT (region 5) と STACK (region 2) → 各 3 store まで、続いて `mpu_sync` で DSB 1 回。
- 戻り (exit): 呼び元の object window (`native_call.hpp:298-306`, `armv8m.hpp:994-996`) → 6 store まで。続いて U 再開で GRANT/STACK 6 store まで、DSB 1 回。
- 上限 (静的): store 24、DSB 2。
- 参照値 (指示より、この環境では未測定): store 12、DSB 2。DSB 2 は上限と一致する。
- store 上限 24 と参照 12 の差を「影の一致による省略」で説明する文は**未確認**。実際の影の値を見ていないため、差の原因は特定していない。

### B-3. 削減候補 (保護範囲不変を条件とする)

| 候補 | 内容 | 削減見積り (上限) | 成立根拠 | 判定 |
|---|---|---|---|---|
| R1 | 影と同じ region は書かない | 既に実装済み (`armv8m.hpp:719`, `:925-927`) | 影の定義 `armv8m.hpp:704-710` | 追加削減なし |
| R2 | (取り下げ) ceiling 検査 (`armv8m_resume.hpp:41-43`) の削除 | — | panic する安全検査のため、削減候補から外す。さらに、この関数が IPC の直接経路で実行されるかは**未確認** (A の P→P 表には現れない) | 取り下げ |
| R3 | DSB (`mpu_sync`) を 1 回減らす | DSB 1 回 (往復で 2 → 1) | 例外復帰が MPU 変更の完了を保証するかは**未確認**。外すと保護が遅れる可能性 | **候補にしない** (ARM ARM 確認が要る) |
| R4 | 版 (`s_object_window_seq`) の検査を省く | ensure の fast path の数命令ずつ | 2 core で競合し得るので、保護範囲は変わり得る | **候補にしない** |
| R5 | object window / stack window の書込みを減らす | 0 (書込みは保護の変化そのもの) | 呼び・戻りで窓が変わるのは必要 | 候補なし |

結論 (推定): 「保護範囲不変」の条件で残る削減候補は、根拠付きでは見つかっていない。大きな費用 (object window と GRANT/STACK の書込み、DSB 2) は保護のために必要と見られる。ただし U→U の関数別分解が未達のため、削減見積りは未達。

## C. 未実行の道具 (trace_uu.py)

- `docs/record/measurements/rp2350-uu-insn-trace-20261207/trace_uu.py` は `rp2350-ipc-insn-audit-20261207/trace.py` の写し (`cmp` で同一を確認済み) に、以下を加えた。
  - 冒頭に「未実行・未検証」の宣言と、U 状態の根拠を file:line で列挙
  - `setup_unprivileged_state()` は **NotImplementedError**
- 状態: **U→U / U→P は未実装**。P→P の経路は元のまま変更していない。
- 未実装の理由: U 呼び元・呼び先の object 作成、stack window、MPU 影の定常値は、ELF だけからは確定できない。推測で埋めない。
- 参照すべき根拠: `exp/ipc-uu-inline-cnt-20261207` の `source/selftest/rp2350_svc_inline_cnt.cpp:1155-1156, :1248, :1281-1282` (影の退避・上書き・復元)。製品側の nPRIV の出どころは `internal_headers/shizuku/armv8m_svc.hpp:65`。
- 実行: 未実行。unicorn 不可 (上記の sysctl)。
- 上層が sandbox 外で実行するコマンド (未実行。U→U/U→P は未実装なので、この時点の trace_uu.py は P→P 経路の元の trace.py と同じ動きで、そのまま使えるのは trace.py):
  ```
  E=/Users/ishigakiyua/github/Shizuku/.evidence-inline-cnt/cut1-20261207; $E/venv/bin/python docs/record/measurements/rp2350-ipc-insn-audit-20261207/trace.py $E/ce41059.elf <outdir> depth1
  ```
  `<outdir>` は書込み先の接頭辞 (例: `$TMPDIR/p1/ce41059-depth1`)。期待値は P→P で API4=479、API33=452。

## 仮定と未確認

1. ce41059.elf が本当に ce41059 のビルドかは未確認 (ファイル名と時刻のみ)。
2. 参照値 (store 12 / DSB 2) は指示で与えられたもので、この環境では測っていない。
3. B の数値は静的上限。分岐ごとのアドレス範囲の数え上げは未完了。
4. 「保護範囲不変」の判定は、対象行を読んだ範囲での推定。ARM ARM の DSB/ISB 要件は確認していない。
5. `aggregate_p2p.py` の関数名は addr2line の外側フレームによる。インライン展開の内側の行は B で使った。
