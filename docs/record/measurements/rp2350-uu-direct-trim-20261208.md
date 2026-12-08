# RP2350 U→U 直接 IPC の削減

2026-12-08。基準は `9955a18`、作業ブランチは `exp/ipc-uu-direct-trim-20261208`。CALL_METHOD (4)、CALL_DESCRIPTOR (33)、EXIT_METHOD (2) の既存ネイティブ経路を使用した。計測用イメージをビルドし、フック無しの両 ELF を再生した。サイクルの差と実機の動作は未測定。

## C0 の命令差と変更後

両 ELF とも `rp2350_pico2 + measure_ram` で作成した。同一の Unicorn スクリプトで nested のウォームアップ後を集計した。call 側は2回目の SVC の直前までを含み、そこには呼び先と戻り stub も入る。return 側には2回目の SVC が入る。

| 経路 | C0 call 4 / 33 | C0 return | C0 往復 4 / 33 | 今回 call 4 / 33 | 今回 return | 今回往復 4 / 33 | 往復差 4 / 33 |
|---|---:|---:|---:|---:|---:|---:|---:|
| P→P | 303 / 280 | 205 | 508 / 485 | 303 / 280 | 209 | 512 / 489 | +4 / +4 |
| U→P | 307 / 283 | 298 | 605 / 581 | 307 / 283 | 275 | 582 / 558 | −23 / −23 |
| U→U | 442 / 418 | 350 | 792 / 768 | 436 / 412 | 320 | 756 / 732 | −36 / −36 |
| U→U − P→P | 139 / 138 | 145 | 284 / 283 | 133 / 132 | 111 | 244 / 243 | −40 / −40 |

MPU レジスタへの書込みは P→P、U→P、U→U の順に 0、5、12 回で、同じ経路・API のログでアドレス、対象領域、値が一致した。DSB は 0、2、2 回。U→U の call 側の純減は6命令、return 側は30命令。P→P の退出処理には4命令増がある。いずれも命令再生の結果であり、命令数からサイクルへの換算は行っていない。

| C0 の箇所 | U→U で実行された量と P→P との差 |
|---|---|
| DATA/MMIO の切替 | 各方向の `ensure_object_window` 本体が67命令対0命令。内訳は programmed ID とミス分岐まで11、seq・payload・seq と照合23、DATA 書込み・MMIO 同値判定・shadow とタグ更新33。DATA/MMIO の RBAR/RLAR は公開時にエンコード済み。C0 `arch/armv8m/armv8m.hpp:760–793,929–956,988–1003`。 |
| 最後の貸与窓読出し | 各方向の `armv8m_refresh_resume_grant` 本体が26命令対0命令。今回の閉じた grant でも実行。C0 `internal_headers/shizuku/armv8m_resume.hpp:9–15,40–44`、`internal_headers/shizuku/templates/kernel_object.hpp:484–503`。 |
| STACK 窓ほか | 上記2関数本体を引いた差は call 側46 / 45命令、return 側52命令。関数の呼出し命令、identity、ceiling と境界の検査、RLAR 縮小、shadow、DSB、直接 IPC 本体の差を含む。C0 `internal_headers/shizuku/armv8m_resume.hpp:40–61`。 |
| MPU 区間に入る前の EXIT | C0 の U→U API 4 raw 571–599 行に先行 grant 読出しの29命令区間。これは U→U 側の実行区間であり、P→P との差分や +207 cycles の全内訳を表さない。通常の一段復帰では PendSV の scrub に入らない。C0 `internal_headers/shizuku/native_call.hpp:266–309`、`internal_headers/shizuku/armv8m_svc.hpp:228–245`。 |

区間別の実機カウンタは計測フック込み。提示されたマイクロベンチでは12ストアと2 DSB は約16 cycles相当で、ストア計数だけで約204 cycles相当になる。今回の変更による 717 cycles への到達を判定するには、同一窓条件のフック無し実機往復値が必要。

## 直接 EXIT の grant と公開順序

- `internal_headers/shizuku/armv8m_svc.hpp:200–205` の lean EXIT が grant 再取得を約束する。単段 pop の2箇所だけがこれを渡す (`internal_headers/shizuku/native_call.hpp:737–766`)。P 復帰では既存の閉鎖判定と読出しを実行する。既存 scrub フラグが立っていれば、U 復帰でも grant を取得する。同ファイル 770–772 行の多段／強制 unwind は従来の pop を使用する。
- `native_call.hpp:300–339` ではフレーム組立て直後の grant を省くと context 内の値はゼロで、残る処理は frame に対する任意 hook、特権判定、台帳と native route 更新。RP2350 にはその任意 hook の実装がなく、object MPU は復帰側へ集約済み。 `armv8m_svc.hpp:219–247` の間で実行する probe、route カウンタ、scrub と深さの判定は grant を読まない。breakdown probe は `source/selftest/rp2350_svc_breakdown.cpp:46–58` で context のアドレスだけを観測する。 `armv8m_svc.hpp:55–76` は MPU 準備後に PSP、PSPLIM、CONTROL を設定する。
- `armv8m_resume.hpp:9–15,26–44` の pending step は grant を読まない (`internal_headers/shizuku/templates/kernel.hpp:343–348`、`source/kernel/thread.cpp:541–546`)。U 復帰では現在の identity の grant を再取得し、context に書いたあとに初めて Region 5 に適用する。 `internal_headers/shizuku/templates/kernel_object.hpp:484–503` の seq 検証、最大3回のリトライ、不整合時の閉鎖はそのまま。先行読出しと最後の読出しの間で revoke が公開された場合、両実装とも最後の読出しの結果を適用する。別コアの更新が最後の検証の後なら、両実装で旧値が例外復帰まで残り得る。

## オブジェクト MPU 窓と公開順序

`arch/armv8m/object_window.hpp:9–41` で先にコア別の programmed ID を照合する。同一の有効 ID のときは従来の acquire と偶数 seq の一致判定を行う。ID が異なるときの C0 の最初の acquire は、その後の snapshot の判定や payload に使われていなかった。採用判定そのものには `arch/armv8m/armv8m.hpp:982–988` の SEQ_CST 読出しを引き続き渡す。payload の DATA/MMIO 4語は同じ順序で読み、前後の seq が一致する偶数の場合だけ適用する。途中公開を検出した場合、奇数を先に読んだ場合、範囲外の ID は、DATA/MMIO を閉じたうえで programmed ID を無効化する。owner の省略は MPU プログラミング専用で、同ファイル 755–758、782–788 行の `has_object_bounds` は owner を含む snapshot を保持する。公開側の単一書込み主体、seq の非ラップ制約、メモリ順序を維持する。

この比較が保証するのは、同じ公開順序を最後の検証点に対して与えたときの値と失敗時の挙動。最適化で到達時刻が変わるため、壁時計上の同一時刻に発生した更新まで同じ結果になるとは限らない。shadow・programmed ID/seq・MPU はコア別。MPU 適用は既存の `region_program` (`armv8m.hpp:920–949`) を通るので、無効化時は物理 RBAR を保持する。STACK の生成と Region 5 の適用、最終 DSB は `armv8m_resume.hpp:40–61`。直接 SVC の同一コアでは DebugMon や PendSV が割り込まない優先度で動作する (`boards/rp2350_pico2/board.cpp:98–125`、`chips/rp2350/chip.hpp:25–32`)。

## 差分試験

| assert | 確認内容 |
|---|---|
| `arch/armv8m/object_window_direct_trim_test.cpp:125–149` | 独立した C0 の読出しと、本番から呼ぶ `ensure_window` を比較する。両コア各8領域の物理 RBAR/RLAR と shadow、タグ、書込み数が一致。無効領域の非ゼロ物理値を保持。奇数 seq では閉鎖し、ID 切替の acquire と owner 読出しを省略。同一 ID・同一 seq は payload を再読しない。 |
| 同 151–176 行 | DATA の第1語を読んだ直後に同じ publish を両実装へ注入。混合 payload を採用せずに閉じ、物理 RBAR を保持。コア1の窓はコア0の閉鎖で変化せず、更新後の復帰で新値を採用。範囲外を閉鎖し、owner が必要な snapshot は owner を読む。programmed ID が一致しても奇数 seq は拒否。 |
| `tests/arm_inplace/armv8m_object_window_resume_test.cpp:68–73,304–318,423–474` | 生の RBAR/RLAR を全8領域で比較し、shadow、dirty、CONTROL、grant/context、台帳、応答値も比較。単段 pop 直後の読出し回数を確認。pop の後、最終読出しの前に grant revoke を注入し、両実装で Region 5 を閉じる。無効領域の非ゼロ物理値を保持。P 復帰の開いた grant／閉じた grant と pending scrub の grant 読出しも確認。 |
| 同 774–779、1138–1141 行 | 多段 EXIT が scrub を要求し、遅延前に grant を取得したまま、復帰後の全領域と context が基準と一致。 |
| `tests/arm_inplace/object_row_snapshot_test.cpp:79–103` | 実際の object 行読出しで、奇数 seq では閉鎖し、公開完了後の値や revoke を採用する。差分試験での競合順序はホストから決定的に注入した。 |

## ビルド、再生、成果物

Bazel の startup option は全コマンドで `--output_user_root=/private/tmp/shizuku-bazel-ipc-uu`。ログとイメージの保存先は `/private/tmp/shizuku-direct-trim.jFvghR`。

| コマンド | 終了値 | ログ |
|---|---:|---|
| `git switch -c exp/ipc-uu-direct-trim-20261208 9955a18` | 0 | 基準の detached worktree は `git worktree add --detach /private/tmp/shizuku-direct-trim.jFvghR/c0 9955a18` で作成。 |
| `bazel query //...` | 0 | `query.log`。追加テストを発見。 |
| `bazel test //arch/armv8m:object_window_direct_trim_test //tests/arm_inplace:armv8m_object_window_resume_test --//configs:board=esp32_c6 --cache_test_results=no --test_output=errors` | 0 | `final-targeted-tests.log`。最新の assert はシリアル再実行 `retry-targeted-tests.log` でも通過。 |
| `bazel test //... --//configs:board=esp32_c6 --keep_going --build_tests_only` | C0 1、変更後 1 | Build Event Protocol 追加指定で、`c0-tests.bep.json` と `retry-tests.bep.json` を照合。C0 31 pass、変更後32 pass。既存2試験失敗と全15ビルド失敗が対象ラベル単位で一致。初回の全体試験で既存3テストの `generate-xml.sh` がクラッシュし、それらだけを含むシリアル再実行はすべて成功した。 |
| `bazel build --config=rp2350_pico2 --config=measure_ram //firmware:shizuku` | C0 0、変更後 0 | `c0-build.log`、`final-noflags-build.log`。 |
| `bazel build --config=rp2350_pico2 --config=measure_ram --config=svc_inline_cnt //firmware:shizuku //firmware:shizuku_uf2` | 0 | `svc-inline-build.log`。 |
| 下記の再生6回 | すべて0 | `c0-{uu,up,pp}.log`、`final-{uu,up,pp}.log` と同じ接頭辞の raw/stores。 |
| `shasum -a 256`、`arm-none-eabi-nm -n`、`git diff --check` | すべて0 | heap と hash は下記。 |

```sh
out=/private/tmp/shizuku-direct-trim.jFvghR
py=/Users/ishigakiyua/github/Shizuku/.evidence-inline-cnt/cut1-20261207/venv/bin/python
for kind in uu up pp; do
  "$py" /private/tmp/trace_uu_winver.py "$out/c0.elf" "$out/c0-$kind" nested "$kind" >"$out/c0-$kind.log" 2>&1
  "$py" /private/tmp/trace_uu_winver.py "$out/direct-trim-final.elf" "$out/final-$kind" nested "$kind" >"$out/final-$kind.log" 2>&1
done
```

| 成果物 | SHA-256 |
|---|---|
| `c0.elf` | `30e6daa5d8d4d94bbf9a836d7527b3f24ab70ab7d221112065fbc5cb54492050` |
| `direct-trim-final.elf` | `c1393a13b7f9d3f090422b90bdc0af8996980e096e1724ac350137f23d98b946` |
| `direct-trim-svc-inline-cnt.elf` | `9d8ba94ba11b25e8e0a1ead4e011ea86e96fb8a6bc037e1da7f32ed1ad9eadf8` |
| `direct-trim-svc-inline-cnt.uf2` | `192f1688cc5d6aeaf8d96a3a88f51766bad639299147e27b62b633869c9b9b7a` |

`__HeapLimit = 0x20080000`。計測用 ELF は `__end__ = 0x2005ea04`、heap **136,700 B** (閾値より1,716 B上)。フック無しの両 ELF は `__end__ = 0x20056544`、heap **170,684 B**。Unicorn はハードウェアの MPU 判定と例外処理のサイクルを測らない。実機への書込みは行っていない。
