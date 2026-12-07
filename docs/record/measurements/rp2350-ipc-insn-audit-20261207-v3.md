# RP2350 P→P IPC の V3 安全性監査

前回の job `2526e65e-10c8-47f7-8b6c-909c1b0c5ff9`、監査コミット `60beb07532c3` の [RP2350 実行列](rp2350-ipc-insn-audit-20261207.md#分類)を再分類した。実装の基点は `33c6a74b0992`。深さ 0→1→0、ROOT→特権の子、貸与なし、FPCA=0、最初の SVC から最後の EXC_RETURN まで。既存の replay では API 4 が 573、API 33 が 538 命令。今回の監査対象はそのうち元の列で `safety` とされた 255、192 命令。実機は使用していない。

## RP2350 の判定

表の「採録 #」は [API 4](rp2350-ipc-insn-audit-20261207/depth1-4.tsv) と [API 33](rp2350-ipc-insn-audit-20261207/depth1-33.tsv) の `seq`。各範囲のうち元の `safety` の行だけを数える。「共通」は API 4 の番号か PC で示し、API 33 では同じ PC を照合する。コンパイラが付した行に spill やアドレス形成が混ざるため、分類された命令数は削減数と一致しない。

| ソース範囲と処理 | 採録 # | API 4 / 33 | 判定と根拠 |
|---|---|---:|---|
| `armv8m_svc.hpp:146–149`、V2 resume PC | 4 は 20–25, 359–365。33 は 18–25 と共通 EXIT | 8 / 8 | **a**。同じ SVC 入口では V2 のサービス再開と native API を区別する。native 専用入口を設ければ設計上この比較は不要になる。 |
| `kernel.hpp:221–230`、base/top と kobj 自身の識別 | 4 は 26–30, 366–372。33 は 26–32 と共通 EXIT | 11 / 13 | **a**。現行の共有入口で現在の活動と kobj 自身を区別する。ここは caller/callee の権限検査ではない。 |
| `kernel.hpp:227,232–233`、handler 登録と root kobj への束縛 | 4 は 31–37, 373–380。33 は 33–39 と共通 EXIT | 15 / 15 | **d**。V3 では native API の選択を親ハンドラ登録に依存させない。現行の raw / V2 との振り分けを失わないよう、ABI を区別できる入口か活動の明示タグが先に必要。 |
| `kernel_object.hpp:630–633,217`、対象行のアドレスと最初の seq | 4 は 54–61 | 8 / 0 | **a**。二核の更新中の値を採らない。同じ条件は P にも適用。 |
| `kernel_object.hpp:625–627,635,646–648,217`、対象 ID と created | 4 は 50,53,62–66,111–113 | 10 / 0 | **a**。範囲外と空き行を拒否する。 |
| `kernel_object.hpp:636,667,217`、対象の親 ID と子方向の比較 | 4 は 67–70,147–151 | 9 / 0 | **a**。直接の親子だけを許す API 4 の条件。自分自身を許す条件とは別。 |
| `kernel_object.hpp:637,217`、method 範囲と入口の取得 | 4 は 71–78 | 8 / 0 | **a**。最初の範囲検査で methods[] の読出しを守る。関数値のロードは入場データ取得も兼ねる。 |
| `kernel_object.hpp:639–642,645,217`、入場 view | 4 は 79–94,106 | 17 / 0 | **a**。flags、kind、handler、instance 世代を整合した view として取得する。spill の本数まで必須という意味ではない。 |
| `kernel_object.hpp:643–644,217`、呼び先の貸与 base/limit | 4 は 95–102 | 8 / 0 | **b**。両端 P の MPU を切り替えない V3 経路には不要。共有する U 経路の読みは残す。 |
| `kernel_object.hpp:646,663,217`、対象行 seq の中間照合 | 4 は 107–110 | 4 / 0 | **c**。最初に読んだ同じ seq と、caller 側取得後の 137–140 でも照合する。後者を残した統合で早期失敗とエラー順序を維持できる場合に限る。 |
| `kernel_object.hpp:650–667,217`、caller 範囲、created、親 ID、両行最終照合 | 4 は 114–143（126,128,129,132 を除く） | 26 / 0 | **a**。caller の現在の行と直接の親方向を確認し、両行の採録が更新をまたがないことを確認する。 |
| `kernel_object.hpp:661,667,217`、kernel_role と自己呼出しの例外 | 4 は 126,128,129,132,144–146 | 7 / 0 | **d**。親子間限定の決定に反する 2 つの例外。既存の例外依存の呼出しには descriptor が要る。 |
| `kernel_object.hpp:637,671`、method 範囲の再比較 | 4 は 152–153 | 2 / 0 | **c**。71–72 と同じ method/上限。認可後に BAD_METHOD を返す順序は、読み出し可否を示す結果を持ち回れば保持できる。 |
| `kernel_object.hpp:675–677`、method 入口 null | 4 は 154–156 | 3 / 0 | **a**。範囲内でも未 export のスロットは呼べない。 |
| `native_call.hpp:349–351`、kobj を API 4 の対象から除外 | 4 は 164,171–174 | 5 / 0 | **a**。kind/予約 ID が通常の入場形式と違うことを確定する。API 33 は作成時に済み、呼出し時は 0。 |
| `native_call.hpp:515–517,559–561`、descriptor index、owner ID、target ID / 空き | 33 は 55–58,111–112 | 0 / 6 | **a**。添字と空きを確認する。target の空き sentinel はこの ELF で範囲比較に吸収されている。 |
| `native_call.hpp:528–532,550–552`、descriptor seq 前後 | 33 は 59–70,106–110 | 0 / 17 | **a**。範囲確認済みのエントリについて、書込み中・差し替え中の混在を拒否。二核で必要。 |
| `native_call.hpp:540–542,563–568`、入口取得と owner/target 世代 | 33 は 74,76,92–96,98,113–124 の安全行 | 0 / 17 | **a**。入口を取得し、作成時の所有者・対象の寿命と現在が一致することを確認する。認可の再判定は 0 命令。 |
| `armv8m.hpp:463–464,477–480`、記録を書ける SP と余白 | 全 `stack_room_check` | 16 / 18 | **a**。特権カーネル自身の書込み前に整列、64B の記録枠、上端、例外用余白と PSPLIM を確認。ソースの `sp <= ceiling` の重複は採録列では一回だけ。 |
| `armv8m_resume.hpp:18–24`、stack 窓の上端 | 行きの `stack_ceiling_invariant` | 13 / 13 | **b**。U の MPU 窓に渡す上端の整合性検査。ここで PSPLIM は更新しない。行きの検査を入場時の枠検査と統合できる余地はあるが、U を残して P を迂回させる方が影響は小さい。 |
| 同上、戻りの depth 分岐 | 共通 548 | 1 / 1 | **b**。外側の U 窓の再計算を選ぶ分岐。採録では depth=0 なので本体は走らない。 |
| `armv8m_ctx.S:213`、返却値を r2 に移す | 共通 PC `20006f04` | 1 / 1 | **a**（ABI）。前回の行範囲分類に混入した値移送。 |
| `armv8m_ctx.S:214–216`、FPCA と scrub 選択 | 共通 PC `20006f06–20006f0e` | 3 / 3 | **a**。FPCA=0 が採録条件でも、汎用 converter は callee が使った FP 状態を確認して帰りを塞ぐ。対象限定の no-FP ABI を証明できる構成なら別。 |
| `native_call.hpp:628–636`、戻り先 floor、marker、最外 EXIT | 共通 388–405 | 15 / 15 | **a**。通常 return を台帳の範囲に束縛し、最外 thread 終了を区別する。marker は入力にすぎず、台帳検証を免除しない。 |
| `native_call.hpp:80–88,199`、台帳リンク検証 | 共通 417–431,455 | 16 / 16 | **a**。SP と PC を復元する前に、top/深さ/prev の鎖を照合する。P でも破損から誤った復帰へ進めない。既存試験が破損検出を契約としている。 |
| `native_call.hpp:204–207`、via の識別 | 共通 432–436 | 5 / 5 | **a**。call と dispatch を区別し、call_count を減らす対象と復帰先の扱いを決める。 |
| `native_call.hpp:208`、call_count ゼロの再検査 | 共通 437–439 | 3 / 3 | **c**。採録では floor=0、実行列の 400–402 が同じ count の非ゼロを既に確認している。任意深さ・複数 pop・dispatch 混在ではこの証明がないので汎用側に検査を残す。 |
| `armv8m.hpp:505–506,870`、復帰フレームの r0/r1 の先行ゼロ | 共通 469 | 1 / 1 | **c**。応答 store が EXC_RETURN 前に同じ 2 語を全上書きする。記録のゼロ化ではない。 |
| 同上、r2/r3/r12/LR とゼロ値の作成 | 共通 467,470–471 | 3 / 3 | **a**。自動復元する GPR に古いスタック語を露出させない。未指定値の扱いを定義しないまま store を消すと別の値が復元される。 |
| `kernel_object.hpp:466–485,217`、復帰時の貸与窓 snapshot | 共通 482–511 | 30 / 30 | **b**。P→P の Region 5 切替えを行わない V3 経路には要らない。元の 16 命令と row_snapshot 14 命令を合算。U の復帰は現行どおり最新の確定した窓を復元する。 |
| `armv8m_svc.hpp:204–209`、強制 scrub pending | 共通 520–523 | 3 / 3 | **a**。同じ EXIT API が複数 pop を扱うので converter を経ない戻りに必要。通常の 1 pop と分ければ条件を移せる。 |
| `armv8m_svc.hpp:216–221`、EXIT 成立判定 | 共通 524–527 | 4 / 4 | **a**。DONE が成功と拒否の両方を表すため。成功フラグを本体から返す実装なら depth の再ロードを避けられる。 |
| **計** |  | **255 / 192** |  |

本表の `armv8m_svc.hpp`、`armv8m_resume.hpp`、`native_call.hpp` は `internal_headers/shizuku/`、`kernel{,_object}.hpp` はその `templates/`、ARM arch は `arch/armv8m/`。区分 (e) はこの集計にない。pending debug-step の 7 命令は元から `candidate` で、現行の機能付き構成では必要。台帳の破損検出は release でも契約があり、debug assertion 扱いにはしない。

採録した PC と連番で照合し、元の `safety` 行を重複も抜けもなく一度ずつ割り当てた。API 4 は a=171、b=52、c=10、d=22、e=0。API 33 は a=129、b=44、c=4、d=15、e=0。a には ABI の値移送や入場データ取得も含む。分類は必要な処理を示すもので、現行の命令列の長さに下限を与えない。

## ESP32-C6 との経路対応

同じソース版の [ECALL 表](../../../chips/esp32_c6/trap.cpp#L927) は CALL_METHOD、CALL_METHOD_DESCRIPTOR、EXIT_METHOD を `ecall_direct` に割り当てる。成功パスでは `native_call.hpp` の共通本体に入る。間引き probe に当たる場合や native route の対象外は低速側へ回る。YIELD/RUN_FOR はこの往復と別の `ecall_run` 経路。 `SHIZUKU_C6_ECALL_FAST` が省く同関数内の診断記録を、P→P direct の命令差に足さない。C6 は [1 コア](../../../chips/esp32_c6/chip.hpp#L72)、RP2350 は [2 コア](../../../chips/rp2350/chip.hpp#L11)。この差は API 4 の `resolve_method_view` / `find_method_row` と両 API の atomic/seq 処理に直接効く。

C6 は `esp32c6_fast`（U-mode 有効、M→M 側を選択）で、同じ作業ツリーから IDF 6.1 の rbuild ワーカー `main-lxc` でリンクした。ELF の SHA-256 は `57954c7ad932d58f5f782297cf1add287b5879ffd214c737bddad2af9c34ea12`。公開シンボル `shizuku_rv32_ecall_table` は `0x420349c0`。little-endian の表から、API 4 は `0x408054fe`、API 33 は `0x408059f2`、EXIT（API 2）は `0x40802596`。DWARF の `trap.cpp:895,901,883` とも一致する。trap 入口は `0x40806380`、通常 return stub は `0x40806820`。C6 の値は逆アセンブルに基づく静的な経路推定で、動的 replay やハードウェア計数は行っていない。

C6 の経路推定は ROOT の base activation（depth=0、kernel_role=false）、作成済みの特権の子（depth=1）、method/index 0、戻り marker `0xa55a`、floor=0、貸与なし、probe slow path 非該当、通常のスレッドスタックの非ゼロ下限を仮定した。記録枠の見積もりは trap frame が初期化スタック領域より下の枝を選んだ。アドレスが反対側なら初期化スタック照合が追加され、下限 0 の枝なら下限の比較が減る。

| 役割 | RP2350 の安全枠 4 / 33 | C6 ELF の当該命令（静的推定） | RP2350 に固有の部分 |
|---|---:|---|---|
| V2 の resume PC と native route | 34 / 36 | 共通の native route **21**（CALL 10 と EXIT 11）。別に C6 の probe/nested **20**（`trap.cpp:858–862` 各 10）。V2 resume PC 比較 0。 | **PC 比較 8**。入口の目的が異なるため、この行全体を単純差引きできない。 |
| API 4 の対象解決・親子・kind 確認 | 107 / 0 | **67**。 `0x40805802–580a` と `0x408055da–56a6` の採録枝。行アドレス、method 選択、view、kind、spill を含む。単核側のソースで重なる対象 range/created はこの ELF では一組。 | **二核の両行 seq と row_load の atomic 形**。前回の row_snapshot の行き 51 はアドレス算出、payload load、spill を含む。 |
| API 33 の descriptor 生存確認 | 0 / 40 | **38** が `native_call.hpp:515–568` と現世代ロードに対応。同じ採録範囲で入場 view 28、戻り SP 用ロード 2 を含めて **68**。 `0x40805acc–5b7a` と `0x40805c46–5c6a` の成功枝。 | **多核向け acquire**。seq 規約自体は両方にあり、C6 では relaxed とコンパイラバリア。 |
| 記録枠の入場チェック | 16 / 18 | **12 / 12**。 `rv32.hpp:398–430`、M の下限・余白、スタック領域の識別と SP 形成を含む。 | **ret_sp+32 の記録枠に対する上端・32B 整列と PSPLIM 比較**。C6 の M の記録は ret_sp+0。 |
| stack 窓の上端 | 14 / 14 | **0**。P の M return に対応する MPU RLAR/ceiling 処理なし。 | **14 命令**。U の PMP 窓とは分ける。 |
| callee 戻り値と FPCA 判定 | 4 / 4 | `mv a2,a0` **1**（`0x40806824`）。FPCA と同種の FP 判定は **0**。 | **FP 判定 3**。r2 への移送 1 は FP 判定と無関係。 |
| EXIT の floor / chain / via / count | 39 / 39 | **25**（floor/marker 9、chain 9、via/count 7）。共通の `native_call.hpp:80–88,204–208,628–636` に対応する採録区間。後続の識別・復帰処理は別。 | 検査の役割は共通。CLZ などの命令選択はツールチェーンに依存。 |
| EXIT の貸与行 snapshot | 30 / 30 | **12**（`0x40802998–29bc`）。`kernel_object.hpp:466–469` の単核側。範囲・created と base/limit を読む。 | **seq 読出しと再試行ループ**。貸与属性の復元そのものは C6 にもある。 |
| EXIT のフレームゼロ、scrub と成立判定 | 11 / 11 | 復帰フレーム構成の **11**（`0x4080296a–298e`）には tag 設定を含む。GPR フレームの別途ゼロ化、ARM scrub pending、SVC depth の再比較は各 **0**。M の通常復帰は a0/a1 を戻す。 | **基本フレーム GPR のゼロ 4、SVC の scrub pending 3、depth 比較 4**。C6 には tag と status の処理がある。 |
| MPU/PMP 書込み、stack 領域消去、debug step | 安全枠には 0 / 0 | M→M の採録枝で **0**。U の PMP 更新・窓消去は別枝。 | RP2350 の復帰時 debug-step 確認は元の候補枠の 7。 |

[選択した C6 の逆アセンブル列](rp2350-ipc-insn-audit-20261207/c6-v3-static-path.tsv)は、上から vector/共通入口、各 CALL の C++ 入口、callee への機械復帰、return stub、EXIT の C++ 入口、caller への機械復帰の順に載せた。選択枝では vector の 1 を含む共通入口が **44 / trap**、CALL の C++ が **179 / 193**、callee への復帰が **22**、return stub が EXIT ECALL 込み **8**、EXIT の C++ が **158**、caller への復帰が **13**。最初の ECALL 1 命令を足した合計は、子本体を除いて **469 / 483**。RP2350 標本と同じ二命令の葉を仮置きした正規化値は **471 / 485**。C6 ELF の実際の method wrapper を含む往復の測定値ではない。

取得時のコマンドは次のとおり。 `llvm-objdump -d -l` で DWARF 行と実命令を取り、 `llvm-objdump -s` で ECALL 表を照合した。疑似命令表記でも ELF で 16/32 bit に展開済みの各命令を一つと数えた。

```sh
rbuild --worker main-lxc --repo Shizuku --worktree audit-rp2350-v3-c6-20261207 \
  build --config=esp32c6_fast --jobs=auto \
  --action_env=CMAKE_BUILD_PARALLEL_LEVEL=24 \
  --action_env=IDF_PATH=/home/ishigakiyua/.local/esp-idf-c5-v6.1 \
  --action_env=IDF_TOOLS_PATH=/home/ishigakiyua/.local/idf-tools-c5-v6.1 \
  //modules/esp_idf_support/firmware:esp32c6
```

RP2350 の P→P では MPU 書込み 0 を既存 replay が確認している。P→P が重い理由として直接確認できるのは、二核で揃ったオブジェクト行を読む処理と、ARM の復帰時に残る U 窓の準備・例外フレームの取扱い。descriptor が認可をやり直す経路や、r4–r11 をカーネルが IPC のために保存する経路では説明できない。この照合で C6 の既報性能と seL4 の A9 の差を分解するには、同じ API・計数境界の ARM/C6 と、比較先の命令列および同条件のサイクル測定が別途要る。

## 削減候補

以下は現行 ELF を起点とした静的見積もり。機械語の削減は変更後のビルドで変わる。重なる候補を足し合わせない。設計変更を要する行は仮の上限を示す。

| 順位 | 候補 | 推定削減／往復 | 修正箇所と条件・リスク |
|---:|---|---:|---|
| 1 | P→P の貸与窓復元・設定（b） | **20–29** 共通、API 4 行きはさらに **0–8** | [native_call.hpp:250](../../../internal_headers/shizuku/native_call.hpp#L250)、[native_call.hpp:389](../../../internal_headers/shizuku/native_call.hpp#L389)、[armv8m_resume.hpp:16](../../../internal_headers/shizuku/armv8m_resume.hpp#L16)、[kernel_object.hpp:643](../../../internal_headers/shizuku/templates/kernel_object.hpp#L643)。P→P をここで識別し、Region 5 復元を省く。採録の 30 命令から判別と共有設定の残存を引いた概算。P への復帰だけで飛ばすと U→P→U や割込み復帰で古い貸与が残り得る。U に戻る地点で最新行と shadow を必ず同期する。 |
| 2 | native ABI と raw/V2 の経路分離（d） | **0–15** 共通 | [armv8m_svc.hpp:146](../../../internal_headers/shizuku/armv8m_svc.hpp#L146)、[kernel.hpp:221](../../../internal_headers/shizuku/templates/kernel.hpp#L221)。native の入口に root handler との照合を持ち込まない。既存と同じ識別を毎回行うなら 0。別入口なら V2 PC 比較 8 命令にも効果があり得る。この見積もりは handler の比較だけを数えた。ABI の番号・起点識別、専用 handler の raw 配送、最外 EXIT のスレッド方針を分離して検証する。 |
| 3 | U 用 ceiling 検査を U 分岐に移す（b） | **8–13** 共通 | [armv8m_resume.hpp:18](../../../internal_headers/shizuku/armv8m_resume.hpp#L18)。P 側の stack 記録境界と PSPLIM、U が関わる転換時の Region 2 閉鎖を維持する。RLAR 計算 1–4 命令の旧候補と重なる。 |
| 4 | API 4 の kernel_role・自己例外を削る（d） | **4–7**、API 4 | [kernel_object.hpp:508](../../../internal_headers/shizuku/templates/kernel_object.hpp#L508)、[kernel_object.hpp:660](../../../internal_headers/shizuku/templates/kernel_object.hpp#L660)。API 4 の判定を API 32 の作成時認可と別にし、親子条件は残す。既存の API 4 利用者を確認する。API 32 の作成ポリシ変更とは切り離す。 |
| 5 | 両行の snapshot の成立判定をまとめる（c） | **0–4**、API 4 | [kernel_object.hpp:646](../../../internal_headers/shizuku/templates/kernel_object.hpp#L646)、[kernel_object.hpp:663](../../../internal_headers/shizuku/templates/kernel_object.hpp#L663)。後段の対象 seq 比較を残す。並行差し替え時のエラー順序、先行した created 判定、追加の caller 側読出しが必要な場合を確認する。 |
| 6 | 通常 1 pop の call_count 検査を使い回す（c） | **0–3** 共通 | [native_call.hpp:208](../../../internal_headers/shizuku/native_call.hpp#L208)、[native_call.hpp:636](../../../internal_headers/shizuku/native_call.hpp#L636)。検査済みの分岐で同じ未変更の count を使う。一般 unwind は各段の減算前に保護が必要。新しい分岐や受け渡しで相殺する場合がある。 |
| 7 | method 範囲の比較を使い回す（c） | **0–2**、API 4 | [kernel_object.hpp:637](../../../internal_headers/shizuku/templates/kernel_object.hpp#L637)、[kernel_object.hpp:671](../../../internal_headers/shizuku/templates/kernel_object.hpp#L671)。範囲外の読出しを防ぎつつ BAD_METHOD と NOT_PRIVILEGED の優先順を保つ。 |
| 8 | r0/r1 を応答から一度だけ構成（c） | **1** 共通（元の安全枠） | [armv8m.hpp:870](../../../arch/armv8m/armv8m.hpp#L870)、[native_call.hpp:252](../../../internal_headers/shizuku/native_call.hpp#L252)。他のフレーム語、強制復帰、FP の materialize/copy を保つ。生成コード全体では旧見積もりの 1–2 と同じ候補。 |

採録に stack 全域消去や r4–r11 の IPC 退避はない。台帳の `reserved` の初期化は元から `candidate` の **2 命令**（生成と store）。非機密かつ読み手が値に依存しないことを確認して削除する余地がある。通常 call の generation は寿命情報なので残す。C6 の U 窓の現行消去は `native_call.hpp:225–246` で窓単位。V3 の使用範囲だけの消去は別の U 経路の変更で、この P→P 標本の削減は 0。

## 既存の検証箇所

- [RP2350 replay:329–354](rp2350-ipc-insn-audit-20261207/trace.py#L329) は戻り値、台帳深さ、CONTROL、往復イベント、復帰先 PC、MPU/MMIO 書込みなしと SRAM PC を assert する。[同 372–377](rp2350-ipc-insn-audit-20261207/trace.py#L372) が direct 入口と generic の通過数を照合する。
- [ARM 行 snapshot 試験:52–90](../../../tests/arm_inplace/object_row_snapshot_test.cpp#L52) は view、特権、未作成・範囲外・奇数 seq の閉じた窓、両側の奇数 seq の拒否、method 範囲を確認する。[ARM フレーム試験:25–38](../../../tests/arm_inplace/armv8m_native_geometry_test.cpp#L25) と [同 74–84](../../../tests/arm_inplace/armv8m_native_geometry_test.cpp#L74) は消去境界、headroom、復帰位置、PC、ゼロ化と FP 保全を確認する。
- [call_ladder:1110–1123](../../../source/selftest/call_ladder.cpp#L1110) は台帳の深さ、鎖、破損検出、U 窓からの記録除外と P の Region 2 を確認する。[C6 系 stale の検査:1226–1239](../../../source/selftest/call_ladder.cpp#L1226) は旧入口未実行、深さと call count を確認する。[同 1354–1358](../../../source/selftest/call_ladder.cpp#L1354) は貸与変更による失効を確認する。

検証箇所はコードを確認した。既存テストと RP2350 replay の再実行はしていない。
