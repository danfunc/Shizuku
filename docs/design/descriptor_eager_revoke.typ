#set text(lang: "ja")
#set heading(numbering: "1.")

= 記述子の即時取消しと前計算入場 (設計メモ)

状態: 即時取消し・貸与窓の 2 面公開は実装済み (2026-12-22、branch `perf/ipc-desc-fast`)。直後の「実装した形」が現行の仕様である。それより後の章は改訂 2026-12-14 の設計案で、未実装の項目と決定事項の記録として残す。食い違う箇所は「実装した形」が正しい。

#heading(level: 2, numbering: none)[実装した形]

#heading(level: 3, numbering: none)[構成ごとの扱い]

board の `QUIESCE_MODE` で分かれる。

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [構成], [記述子], [貸与窓の戻り側 (`return_region`)], [猶予期間],
  [`DOORBELL` (RP2350)], [状態語 + 逆リンク], [2 面公開], [他コアの ack を待つ],
  [`SINGLE_CORE` (ESP32-C6 / C5)], [状態語 + 逆リンク], [行の直読み], [コンパイラの順序だけ],
  [`NONE` (RP2040)], [従来の seqlock + 版照合], [行の seqlock], [無し],
)

#heading(level: 3, numbering: none)[状態語と STALE / BAD]

記述子の項目は 36 bytes (32 bit)。`state` は `seq` と同じ語を使い、`VALID` の間だけ中身を読む。

#table(
  columns: (auto, auto, auto),
  align: left,
  [状態], [意味], [呼出しの結果],
  [`EMPTY`], [一度も使っていない], [`BAD_DESCRIPTOR`],
  [`VALID`], [呼べる], [持ち主の世代が違えば `STALE_DESCRIPTOR`、合えば入場],
  [`REVOKED`], [呼び先が変わった。持ち主の世代の中で番号を再利用しない], [`STALE_DESCRIPTOR`],
  [`DRAINING`], [持ち主の差し替えで無効。猶予期間が終わるまで再利用しない], [`BAD_DESCRIPTOR`],
)

検査の順は、index と持ち主 ID の範囲、状態、持ち主の世代。呼び先の行は読まず、再試行も無い。持ち主の世代照合は残っている (設計案の番兵 ID 書換えは未実装)。

#heading(level: 3, numbering: none)[逆リンクと取消し]

呼び先の行から、それを指す `VALID` な項目の双方向リストを張る (表の錠の中だけで扱う)。呼び先の写しの元を変える操作 (`CREATE_OBJECT` の REPLACE、`GRANT_REGION`、`EXPORT_METHOD`、SVC handler の付替え) は、指している項目を `REVOKED` にし、猶予期間を経てから返る。selftest の構成は `SHIZUKU_DESCRIPTOR_AUDIT` で、表と行の食い違い、逆リンクの欠落・過剰、貸与窓の面と行の食い違いを調べて panic する。

#heading(level: 3, numbering: none)[猶予期間]

版を読むのは doorbell IRQ より高い優先度の例外 (SVC) と同じ優先度の例外 (PendSV) の中だけで、doorbell は PendSV と同じ最低優先度なので、読んでいる途中には割り込まない。書き手は、状態を書く、番号を採る (表の錠の中でよい)、錠を外す、全参加コアの ack を待つ、の順で進む。2 秒で応答が無ければ panic し、未同期のまま成功を返さない。

*使えない文脈*: 待ちは thread mode かつ割込みを mask していない状態でだけ呼べる。handler mode、`PRIMASK` 等で mask した区間、表の錠を持った状態からは呼ばない。`DOORBELL` では違反すると panic する。

#heading(level: 3, numbering: none)[2 面公開]

同じ作り方を 2 か所で使う。使っていない面だけを書き、release で切り替え、前の面は猶予期間が終わるまで書かない。

- *object の窓 image* (`DATA` / `MMIO`): 面 `faces[N][2]` と `current[N]`。再登録・取消しは猶予期間を経てから返る。
- *貸与窓* (`DOORBELL` だけ): 面 `slot[N][2]`、`current[N]`、最後の切替え番号 `retired` (全体で 1 語)。面の中身は、`created` の行なら行の `region_base` / `region_limit`、そうでなければ `{0, 0}`。戻り側は `current` を acquire で 1 回読み、面の 2 語を読むだけで、ループも版も無い。書き手は `GRANT_REGION` で、前の切替えの猶予期間が終わっていなければ錠の外で待ってから書く。`init` は全面を `{0, 0}` にする。`CREATE_OBJECT` (新規・REPLACE) は貸与窓を変えない (新規の行は窓なし、REPLACE は引き継ぐ) ので面を書き直さない。

静的メモリの増分は、`OBJECT_COUNT = 72` の RP2350 で約 1.2 KB (面 1152 B + 番号 72 B + 4 B)。ほかの構成は 0。

#heading(level: 3, numbering: none)[doorbell での書直し]

ack の前に、そのコアが手元に持つ保護の写しを更新する。

- MPU に張ってある object の窓 image を、公開中の面へ書き直す。
- 貸与窓 (region 5): 非特権の thread に割り込んだときは、現在の object の行から引き直して MPU へ書く (開く・移す・閉じるのすべてが届く)。特権に割り込んだときは region 5 が開いている場合だけ触る。context の窓が開いていれば引き直し、閉じている activation (dispatch など) は閉じたまま MPU だけを閉じる。

これで `GRANT_REGION` が返った時点で、走り続けている非特権 object の MPU にも旧い貸与窓は残らない。非特権の thread が中断していた場合は、再開時に行から引き直す。

*残る範囲*: `SINGLE_CORE` と `NONE` は、中断された非特権 thread が例外復帰で context に保存した貸与窓を張り直す経路が残る。`NONE` では他コアで走り続けている object の窓も、次の SVC か PendSV の復帰まで残る。`DOORBELL` でも、中断中の特権 thread は保存した窓を再開時に張る (特権はもともと窓に制限されない)。非特権へ移る経路は行から引き直す。

特権の handler が thread mode で組んだ `call_request` を primitive の CALL で渡す経路は、組んでから SVC に入るまでの間に `GRANT_REGION` が返ると、呼び先が旧い窓で入場する。次の再開で引き直すまで残る。窓の値は特権の発行者が指定するものなので、この版では扱わない。

#heading(level: 3, numbering: none)[測定値]

RP2350B、計測像、往復。命令数は実測。列は P→P / U→P / U→U。値は状態語と object 窓の 2 面公開を入れた版 (`dfe49cd`) のもので、矢印の左はその直前に上層が測った値である。

#table(
  columns: (auto, auto, auto),
  align: left,
  [量], [API 33], [API 4],
  [命令数], [423 / 496 / 670 → 371 / 467 / 639], [474 / 547 / 724 → 453 / 549 / 721],
  [cycles], [878.7 / 994.6 / 1228.5 → 823.3 / 974.7 / 1208.5], [916.7 / 1069.1 / 1302.0],
)

`synchronize` は 327〜328 cycles。貸与窓の 2 面公開 (P4) を入れた後の値は *未計測* である。

#heading(level: 3, numbering: none)[未実装]

削除・差替え時の走行中呼出しの強制停止、番兵 ID による旧 activation の閉鎖、MPU 窓値の記述子への前計算と `window_token`、handler 付替え時の記述子の中身の更新 (現行は `REVOKED` にして作り直させる) は実装していない。以下の設計案の行番号・命令数は `cf05747` / `ddea26f` 時点のものである。

== 結論

- 削除・差替えは取消しに加えて旧世代の実行を強制停止する (§9.1)。成功して戻る時点で、全コア・全スレッドで巻き戻しが完了し、旧コードは走っておらず、以後も旧世代へ復帰しない。差替えではその後に同じ ID の新記述子を公開する。多コアは doorbell、単一コア C6 は管理側の直接処理で停止を進める。回収は旧世代への参照がなくなってから行う (§9)。
- 記述子 (= capability) の取消しは即時に行う。取消しは kernel object へのメソッド呼出しとして実装し、オブジェクトから記述子への逆リンクを辿って状態を無効化する。svc ハンドラは定数時間のまま変えない。
- 取消しが即時なので、記述子の作成時に呼び先の入口 (メソッド表の解決結果) と MPU 窓値 (RBAR/RLAR) を解決して記述子に持たせる。呼出し時は状態を見て、前計算した値で入場するだけにする。記述子の seqlock、持ち主の世代照合 (`owner_generation`)、呼び先の版照合は API 33 の経路からすべて消える (同一持ち主世代内の slot 非再利用、および呼び手 ID・index の範囲検査は残す。§5.5、§6)。`OBJECT_REPLACE` や持ち主取消しで旧 owner の activation が残る問題は、CALL 時の世代照合ではなく、(1) 旧 owner の割当て済み記述子をすべて `REVOKED` にして `VALID` を 0 件にする、(2) doorbell 受信ハンドラで相手コア走行中の旧 activation の「新規呼出しで表を引く ID」を全枠 `EMPTY` の番兵表 ID へ書き換える (復帰情報は保持。取消し単独では走行中の呼出しは完走)、(3) 非走行の旧 activation を管理側走査で同じく書き換える (単一コア C6 は管理メソッドが直接実行。2・3 は定数時間の塊に分け塊間で割込みを開ける)、(4) 2・3 完了まで同一数値 ID で新 owner の記述子を公開しない (差替えでは旧世代の巻き戻し完了まで公開しない)、の 4 段階で塞ぐ (§5.5、§8)。なお現行 `ddea26f` では新規呼出し用 ID と復帰・保護復元用 ID が同じ欄を共用しているため欄の分離と番兵表の配置が必要であり (§5.5、§13)、取消し完了・番兵書換え完了と資源再利用 (オブジェクト行・コード・stack・窓 backing の回収) は別条件として分離する (§9)。
- 多コアでは RCU 型の猶予期間と旧 activation 閉鎖を管理側に寄せる。管理側は SIO DOORBELL で参加コアを叩き、旧版を読む全区間 (SVC および PendSV の復帰経路) の外に出た静止点の応答と、走行中旧 activation の新規呼出し用 ID 書換え (定数時間の塊に分割) を待つ (§8)。「通常の (`volatile`) load で足りる」は撤回し、条件を満たす構成で呼出し側の状態判定は明示的な `relaxed` atomic load で足りる (未割当ての fresh slot を release 公開 + 読者 acquire とする代替案とも比較する。§5.2、§7)。
- 初稿の削減値 (`cf05747` の U→U API 33 = 729 命令を出発点とする合計 113〜255 命令削減、`ddea26f` の 697 命令に対する単純差分で *448〜584 命令*、CPI ≈ 1.81 換算で *約 810〜1056 cycles*) は、`cf05747` の区分流用による未検証の *設計試算* であり、S11 (`ddea26f`) での出口融合後の帰属・動的 stack・必要な世代記録・新規呼出し用 ID 欄の分離・token と同期の追加費用を差し引いた採用根拠ではない (§10)。D の `record->generation` 削減 (2 命令) 不採用、F の RNR 1 回 alias 統合 (10 命令) 撤回と動的 stack / DSB 分離、A の EXIT `return_region` seqlock (38 命令) の維持、および `owner_generation` 照合 (5 命令) を「消える」側へ戻した再計算を反映すると、当面の削減試算は A で 43〜47、C で 14〜16、D で 0、F で 28〜54 (`window_token` 併用の上限側でも 134 未満) 命令、既存 shadow 維持時の計は 85〜117 命令 (`ddea26f` の 697 命令に対する単純差分で *約 580〜612 命令*、`window_token` 併用時も計 197 未満で *500 命令超*) となる (§10)。
- 2026-10-29 のユーザー決定に従い、RP2350 は Cortex-A9 の seL4 との cycles 比較を行わない。Cortex-M + MPU 上の OS の実測値、および計測区間と命令数の定義を明記した seL4 命令数で比べる (C6 は U54 基準を維持)。現時点の資料からは Cortex-M + MPU 上の比較 OS に対する勝敗は決まらない (§11)。

旧 owner の割当て済み記述子を `REVOKED` 化して `VALID` を 0 件にした表は取消し済み旧表であり、`EMPTY` の未割当て表・番兵表とは区別する。旧ハンドルは `STALE_DESCRIPTOR`、未割当て index と空の番兵表は `BAD_DESCRIPTOR` となる (§5.1、§5.5、§6)。

== 決定事項 (ユーザー決定。未決に戻さない)

+ *即時取消し*。記述子の取消しは即時である。オブジェクトから記述子への逆リンクを辿って無効化する。取消しは kernel object へのメソッド呼出しとして実装する。オブジェクト側の文脈で走り、割込み可である。svc ハンドラは定数時間で終わる。
+ *多コアは RCU 型*。猶予期間は取消し側に寄せる。SIO DOORBELL で他コアを叩き、応答を待つ。doorbell IRQ は SVC より低い優先度にする。応答は「相手コアが svc 経路の外にいる」ことの証明である。待ちは割込み可の文脈で行うので、同時に取り消しても相互待ちにならない。単一コア (C6) は印を付けるだけでよい。
+ *意味*。取消しメソッドが完了して戻った後に記述子が通れば、それはバグである。取消し中に始まった呼出しは有効であり、完走してよい。`exit_method` での世代の再検証はしない。入れ子は「開始時点」で判定する。メモリの解放・付替えは、走行中の呼出しが抜けるまで待つ。認可とメモリ再利用は別の話として扱う。
+ *前計算*。記述子の作成時に、呼び先の入口 (メソッド表の解決結果) と MPU 窓値 (RBAR/RLAR) を解決して記述子に持たせる。呼出し時は有効 bit を見て飛ぶだけにする。handler を付け替えたときは、同じ逆リンクで記述子の中身を更新する。
+ *API の位置付け*。API 33 が本命の高速経路である。API 4 はオブジェクトの存在確認の分だけ重くてよい。

上記の決定 a〜e のうち、CALL 時の `owner_generation` 照合を置かず管理側・doorbell による旧 activation の番兵 ID 書換えで塞ぐ方針 (§5.5、§8) により、CALL 経路は決定 d の「呼出し時は有効 bit (`state`) を見て飛ぶだけ」と衝突しない。その上で現行 ABI・契約と矛盾なく成立させるための境界条件 (同一持ち主世代での slot 非再利用と新旧 ID 欄の分離 §5.5、SVC handler 登録時の不可逆失効 §5.4、doorbell 静止点への PendSV 復帰経路の包含と `return_region` の整合読出し維持・塊分割 §8、取消し完了と資源回収の分離 §9) は以下の各節で規定する。決定 c の完走は取消し単独に適用し、削除・差替えでは §9.1 の強制巻き戻しを行う。後の決定 (2026-12-14) で、単一コア C6 も番兵 ID 書換えと強制巻き戻しを行う形に広げた。

変えない制約: native-ABI IPC (API 2/4/33) は kernel object・generic svc handler を経由しない直接経路のまま。記述子作成時の認可は残す。U 隔離 (MPU 8 region が C0 と一致) は削らない。ARM SVC は普通の C++ ハンドラ、`svc; bx lr` stub、第 5 引数 r12、EXC_RETURN 細工なし、r4–r11 caller clobber のまま。svc 到達関数は SRAM に置く。malloc は使わない (静的確保)。

== 現状の証拠

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [証拠], [API 4], [API 33], [出典・限界],
  [実機 `per_rt` P→P (cycles)], [945.7], [916.6], [ddea26f (S11)。実測],
  [実機 `per_rt` U→P (cycles)], [1062.1], [1033.1], [同上],
  [実機 `per_rt` U→U (cycles)], [1292.6], [1260.5], [同上],
  [Unicorn U→U (命令)], [724], [697], [ddea26f 相当の積み重ね。シミュレーションの命令数],
  [ARM トレース U→U (命令)], [739], [729], [cf05747。DWARF 行への静的分類の出発点],
)

実機では API 33 が API 4 より P→P で 29.1、U→P で 29.0、U→U で 32.1 cycles 速い。出典は `/Users/ishigakiyua/github/Shizuku/.evidence-inline-cnt/carbon-svc-cuts-report.md` の S11 行 (各セル「API 4 / API 33」) と同ディレクトリの `carbon-progress.log`。

U→U の CPI は 1260.5 / 697 ≈ 1.81 (API 33)、1292.6 / 724 ≈ 1.79 (API 4) である。以下の cycles の換算はこの値による。ただし `1260.5 / 697` は実機 `per_rt` と Unicorn 命令数という別の測定手段を組み合わせた経路全体の平均比であり、個々の MPU レジスタ書込みやメモリバリアの限界費用を与えるものではない。

cf05747 の区分別命令数 (`insn-classify-cf05747.md`、静的分類):

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [区分], [意味], [U→U API 4], [U→U API 33],
  [A], [世代・seqlock], [100], [108],
  [B], [出口の再検証 (台帳)], [13], [13],
  [C], [メソッド表・認可 (実体は §10 参照)], [95], [57],
  [D], [台帳・チェーン], [67], [70],
  [E], [フレーム / PSP / PSPLIM / CONTROL], [123], [125],
  [F], [MPU・窓], [215], [215],
  [G], [SVC 入口 / return stub / ループ], [122], [137],
  [H], [その他], [4], [4],
  [計], [], [739], [729],
)

cf05747 から ddea26f までに API 33 は 32 命令減った (729 → 697)。主なものは次のとおり。S9/a8386e5 で API 33 を lean 経路に入れた (G)。S6/f4f8948 で出口の窓 snapshot を融合した (A の `return_region` の一部)。S10/36d160c で PSP/PSPLIM を保持した (E)。S11/ddea26f で return stub の印を 1 命令で読むようにした。記述子経路の構造 (seqlock snapshot、持ち主の世代照合、呼び先の版照合) は ddea でも変わっていない。該当行は ddea の `native_call.hpp:640,649,660,664` と `kernel_object.hpp:376,453` である。

== API 33 にあって API 4 に無い処理

`descriptor_eager_revoke_lines.tsv` は U→U で API 4 / API 33 の命令数が異なる行の全件である。その中で API 33 だけが実行する検証処理と、改訂後の新設計での扱いは次のとおり。

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [file:line (cf05747)], [U→U API 33 命令], [処理], [新設計],
  [`native_call.hpp:624-625`、`thread.hpp:268,290` (A)], [3 + 4], [呼び手の `identity_object` と `identity_generation` を読む], [世代 (:625、2 命令) は消える。持ち主の表を引く新規呼出し用 ID 読み (現行 `identity_object` から分離する欄。§5.5) は残す],
  [`native_call.hpp:628` (A)], [2], [index・呼び手 ID の範囲検査], [両方残す。新規呼出し用 ID (番兵 ID を含む) の全生成元で表サイズ上限を保証できるまで呼び手 ID の範囲検査も維持する (`ddea native_call.hpp:639-646`、§5.5)],
  [`kernel_object.hpp:371,375,376,385` (C)], [13], [`snapshot_descriptor` の seq 読み・奇数判定・属性の分解], [消える。番地計算 (約 3 命令) は残る],
  [`sequence_snapshot.hpp:15` ← `kernel_object.hpp:377-388` (A)], [41], [記述子 12 欄を relaxed で読み、stack 上の snapshot へ写す], [消える。入場に要る欄を記述子から直接読む (推定 6〜10 命令)],
  [`sequence_snapshot.hpp:25,32` ← `kernel_object.hpp:375,389`、`atomic_base.h:144` (A)], [1 + 2 + 1], [seq の acquire 読み、閉じの再読、acquire fence], [消える],
  [`native_call.hpp:641` (A)], [3], [`callee == DESCRIPTOR_NONE` 判定], [状態語 (`state` / `valid`) の relaxed atomic 判定 (約 2 命令) に置換。未割当ては `BAD_DESCRIPTOR`、取消し済みは `STALE_DESCRIPTOR` を返す (§5.1、§6)],
  [`native_call.hpp:645` (A)], [3], [持ち主の世代照合 (`owner_generation`)], [消える。`OBJECT_REPLACE`・持ち主取消しでは旧 owner の全記述子を取り消した上で、doorbell と管理側走査により旧 activation の新規呼出し用 ID を番兵 ID へ書き換え、完了まで同じ数値 ID で新 owner の記述子を公開しない (§5.5、§8)],
  [`native_call.hpp:649-650` (A)、`kernel_object.hpp:231,449` (C)], [2 + 4], [呼び先の版 (`object_version`) の acquire 読みと照合], [消える。呼び先の差替え・破棄・handler 登録は逆リンクで即時失効させる],
)

逆に API 4 だけが実行するのは、メソッド表の引きと認可である (`native_call.hpp:171,563,572`、`kernel_object.hpp:625-687`、計 −38 命令。TSV 参照)。API 33 はこれを cf05747 時点で既に作成時 (`kernel_object.hpp:408` `publish_descriptor`) へ移している。API 4 は決定 e によりこのまま残す。

G の API 33 専用行 (`armv8m_svc.hpp:168,201,249,271-273`) は cf05747 で API 33 が lean 経路でなかった分である。ddea26f の a8386e5 で大半が解消済みなので、ここでは数えない。E の `armv8m.hpp:447` (3 命令、`r0 = r2` の引数ずらし) は ABI の一部なので残す。

== 記述子の中身と作成・更新・取消し

=== 記述子の欄 (案)

#table(
  columns: (auto, auto, auto),
  align: left,
  [欄], [内容], [用途],
  [`state` (`valid`)], [1 byte または整列した語の atomic 状態 (`EMPTY = 0` / `VALID = 1` / `REVOKED = 2`)], [呼出し時に `relaxed` atomic load で 1 回読む (未割当ての `EMPTY` → `BAD_DESCRIPTOR`、割当て済みの取消し済み `REVOKED` → `STALE_DESCRIPTOR`。空表/番兵 ID は `EMPTY` のみ)],
  [`target_entry`], [呼び先の入口 PC (作成時にメソッド表から解決)], [入場],
  [`method_index`], [作成時に指定されたメソッド番号 (管理側メタデータ配列へ分離も可)], [同一認可対象の更新時に `methods[method_index]` を引き直す (§5.4)],
  [`callee`、`kind`、`parent_handler_object`、属性], [詰めた 1 語。属性は特権、native route、MPU 不要 (特権 callee)], [台帳の記録、`set_priv`],
  [`parent_handler_entry`、`instance_generation`], [台帳の記録に写す値 (S3 再挑戦の報告どおり入場時の記録が要る)], [台帳],
  [`grant_rbar/rlar`、`data_rbar/rlar`、`mmio_rbar/rlar`], [呼び先の MPU 窓値。作成時に `grant_window_entry` と `s_object_windows[callee]` から計算済み], [入場時に MPU へ書く],
  [`window_token`], [対象 3 region (`DATA = 3`、`MMIO = 4`、`GRANT = 5`) の正規化済み RBAR/RLAR 符号化値の組に対する非 0 識別子 (動的 stack の region 2 は含めない)], [全符号化値が同じ組なら region 3〜5 の MPU 書込みを省く (§6)],
  [`target_next/prev`、`owner` の逆リンク], [固定プール内の index (16 bit)], [取消し・付替え],
)

cf05747 の `method_descriptor_entry` は 36 bytes である (ddea `kernel_object.hpp:321-338` 付近)。現行 36 bytes から `owner_generation` (4 B)・`target_generation` (4 B)・`seq` (4 B) を削り (−12 B。`region_base/limit` 8 B は `grant_rbar/rlar` 8 B に置換)、`data_rbar/rlar` (8 B)・`mmio_rbar/rlar` (8 B)・`window_token` (4 B) を足して 36 − 12 + 20 = 44 bytes、さらに逆リンク 3 本 (2 B × 3 = 6 B)・`state`・`method_index` を 4 B 整列で加えると、詰め配置 (`state` 1 B + `method_index` 1 B または別配列分離時の整列 1 B + 逆リンク 6 B = +8 B) で 44 + 8 = 52 bytes、`state` 4 B + 逆リンク 6 B + `method_index` 2 B (または整列 2 B) = +12 B で 56 bytes、`state` 4 B + `method_index` 4 B + 逆リンク 6 B (整列込み 8 B) = +16 B で 44 + 16 = 60 bytes となり、約 52〜60 bytes になる (推定)。静的配列 `OBJECT_COUNT × 16 × 約 60` bytes (番兵専用の空表行を足す場合は `(OBJECT_COUNT + 1) × 16`。§5.5、§13。管理側メタデータは別配列へ分離可)。上限 16/持ち主 は現行の `object_api.hpp:177-179` に従う。

=== 作成

作成は kernel object のメソッド (API 32) である。認可は現行どおり作成時に行う。self、親、直接作った子、kernel role は任意 (`object_api.hpp:147-152`)。`KERNEL_OBJECT` 種別および現在の `svc_handler_object` の拒否 (`ddea source/kernel_object/handler.cpp:688-692`) と、native call 拒否 (`ROW_FLAG_NATIVE_CALL_DENIED`) の判定も作成時に済ませる。表の探索は `state == EMPTY` の未割当て枠だけを対象とし、同一持ち主世代内で `REVOKED` 枠は再利用しない (`ddea source/kernel_object/handler.cpp:726-740`)。

`method_index`、入口、窓値を解決して欄を書き、逆リンクにつなぐ。公開手順は、基本案として猶予期間 (§8) を 1 回取り最後に `state = VALID` を atomic store するが、未割当ての fresh slot に対しては、(a) 複数件を一括で書いて猶予期間 1 回に償却する案、および (b) `state = VALID` を release store で公開し読者側を acquire (`lda`) にして作成ごとの他コア往復を省く案と比較して採否を決める (§7、§13)。同じ数値 ID を `OBJECT_REPLACE` 後に再利用する場合は §5.5 の番兵書換えと全旧世代巻き戻しが完了した後に限り、新記述子を公開して成功を返す。

=== 取消し

取消しは kernel object のメソッドである。管理側の表錠のもとで対象オブジェクトの逆リンクを辿り、各記述子の `state = REVOKED` を atomic store し、逆リンクから切り離す。その後で猶予期間 (§8) を 1 回取る。メソッドから戻った時点で、参加コア上のどの以後の svc もこの記述子を通さない。これは決定 c の境界そのものである。呼び先の差替え・破棄では同じ手順で逆リンク先の全記述子を `REVOKED` にする。持ち主の取消しおよび `OBJECT_REPLACE` では、まず (1) 旧持ち主の割当て済み記述子をすべて `REVOKED` にし、同じ数値 ID の表は `VALID` 枠 0 件の取消し済み旧表として保つ (空の `EMPTY` 表/番兵表とは区別する)、(2) 多コアでは doorbell 受信ハンドラで相手コア上を走行中の旧 owner activation の新規呼出し用 ID を番兵 ID へ書き換え、(3) 非走行の旧 activation (中断中・移動中スレッド、入れ子の外側段) も管理側走査で同様に書き換え (単一コア C6 は管理メソッドが直接実行。2・3 は定数時間の塊に分割)、(4) 2 と 3 がすべて終わるまで同じ数値 ID で新 owner の記述子を公開しない。差替えでは、さらに旧世代の巻き戻しが全コア・全スレッドで完了するまで公開しない (§5.5、§8)。削除と差替えはともに、§9.1 の巻き戻しが全コア・全スレッドで完了した後にだけ成功を返す。差替えはその後に同じ ID の新記述子を公開し、削除では新記述子を公開しない。ACK は静止点と当該要求 seq の同期条件を満たした応答、予約は必要な復帰先書換えを設置した状態、巻き戻し完了は対象段の実際の巻き戻し完了を表し、相互に代用しない。取消し完了・番兵書換え・巻き戻し完了は資源再利用条件とは別に扱う (§9)。

=== 付替え (handler・窓・メソッドの更新)

変更の性質ごとに、次の 4 種を区別して扱う。

+ *不可逆に失効 (`REVOKED` のまま再公開しない)*。対象・持ち主の破棄、`OBJECT_REPLACE`、および *通常オブジェクトの SVC handler への登録* (`set_object_handler` / `set_native_handler_denial`)。`b7fa4e8` の契約 (`ddea source/kernel/dispatch.cpp:172-184`、`ddea source/kernel_object/handler.cpp:1125-1141`、`ddea tests/native_route_test.cpp:246-276`) では、通常のオブジェクトが SVC handler に登録されると既存の記述子はすべて失効し、後に登録解除されて API 4 が再び通るようになっても旧 API 33 記述子は `STALE_DESCRIPTOR` のまま復活しない。よって handler 登録時は、新 handler の `ROW_FLAG_NATIVE_CALL_DENIED` 設定・対象宛て記述子の `state = REVOKED` 化 (逆リンクからの切離し)・猶予期間完了を一つの writer 規約として先に完結させ、解除後も再公開しない。
+ *handler の更新*。handler を付け替えたら決定 d に従い、同じ逆リンクを辿って関連する記述子の中身を無条件に更新する。更新は `state = REVOKED` → 猶予期間 → 保持している `method_index` (`ddea source/kernel_object/handler.cpp:676-699,742-748`、現行 `ddea kernel_object.hpp:321-333` に欠けていた識別情報) から `methods[method_index]` と窓値を再解決して書換え (入口が `nullptr` なら失効のまま終了) → 猶予期間 → `state = VALID` の順に行う。旧値を読む svc と PendSV 復帰経路が残らない猶予期間を設ける。通常オブジェクトの SVC handler 登録は (1) の不可逆失効を優先し、解除後も旧記述子を再公開しない (`b7fa4e8`。新 handler の拒否設定 `ddea source/kernel/dispatch.cpp:172-184`、登録時の失効 `ddea source/kernel_object/handler.cpp:1125-1141`)。
+ *同じ認可対象への更新*。同一オブジェクト世代・同一認可主体のまま `GRANT_REGION` / `EXPORT_METHOD` 等を更新する場合の追従規則は別途明示する (現行 `ddea source/kernel_object/handler.cpp:639,671` はこれらでも `generation` を進めて失効させる)。handler 更新の契約をこれらの条件に依存させない。
+ *新規作成として再認可*。認可主体・親子関係・対象世代が変わった場合や、(1) で不可逆に失効した後に再び呼出し権が要る場合は、自動再公開せず API 32 (`CREATE_METHOD_DESCRIPTOR`) で再認可・新規割当てを行う。

=== index の再利用と `OBJECT_REPLACE` 時の旧 activation 閉鎖

初稿の「同じ持ち主に認可済みだから slot を再利用してよい、cookie は不要」という主張は*撤回*し、数値 owner ID 再利用時の旧 activation 問題と切り分けて次のように定める。

+ *同一 owner 世代内の slot 非再利用 (維持)*: 同一 owner 世代内でも、作成権限の有無と「返した index がどの操作を指すか」は別の契約である。取消し済み slot を別メソッド等へ再利用すると、古いハンドルを使った呼出しが取消し後も別操作として成功してしまい、決定 c (取消し後に旧記述子が通ればバグ) に反する。現行 `ddea source/kernel_object/handler.cpp:726-740` の「同一 owner 世代内で stale slot を再利用しない」不変条件はそのまま維持する。
+ *`OBJECT_REPLACE` / owner 取消しでは CALL 時の `owner_generation` 照合を置かず、番兵 ID 書換えで塞ぐ*: 現行 `OBJECT_REPLACE` の世代更新と旧 owner 記述子の失効は `ddea source/kernel_object/handler.cpp:484-495` を参照。以下は新規入場を閉じる手順である。取消し単独では開始済みの呼出しは完走してよく (決定 c)、削除・差替えでは §9.1 の停止手順を加える。本案では CALL 時の `owner_generation` 照合は置かず、代わりに次の 4 手順で旧 activation による新記述子の不正呼出しを塞ぐ。
  1. `OBJECT_REPLACE` / owner 取消しの管理メソッド (kobj メソッド、割込み可の文脈) は、まず旧 owner の割当て済み記述子をすべて `REVOKED` にする。旧ハンドルを `STALE_DESCRIPTOR` に保つため、この旧表を `EMPTY` に戻さず、`VALID` 枠 0 件の取消し済み旧表として扱う。空の番兵表は別の `EMPTY` 表である。
  2. 多コアでは doorbell で相手コアを叩く。受信ハンドラは、そのコアで走っている旧 owner の activation の「新規呼出しで表を引く ID」を、空の記述子表を持つ番兵 ID に書き換える。以後その activation が出す API 33 は `BAD_DESCRIPTOR` で止まる。復帰情報 (EXIT で使う戻り先・呼び手の欄) は書き換えず、取消し単独であれば走行中の呼出しは完走する (決定 c)。
  3. どのコアでも走っていない旧 owner の activation (中断中 `SUSPENDED`・待機/移動中 `READY` / `WAIT_GRANT` の thread、入れ子の外側の段) は、管理側が台帳と thread 表を走査して同じ書換えを行う。単一コア (C6) は doorbell なしで管理メソッドが直接同じ書換えを行う。手順 2 と 3 はいずれも定数時間の塊に分け、塊の間で割込みを開ける (§8)。
  4. 手順 2 と 3 がすべて終わるまで、同じ数値 ID で新 owner の記述子を公開しない (かつ手順 1 以後は旧 owner 宛ての新規入場も閉じているため、走査中に旧 owner の activation が新たに増えることはない)。削除では巻き戻し完了後に成功を返し、新記述子は公開しない。差替えでは §9.1 の巻き戻しが全コア・全スレッドで完了してから同一 ID の新記述子を公開し、その後に成功を返す。
+ *書換えを分割しても穴ができない論証*: 手順 2・3 の書換えを定数時間の塊に分け、塊の間で割込みを開けて未書換えの旧 activation が一時的に走ったとしても、手順 1 で既割当て枠は `REVOKED` (旧ハンドルは `STALE_DESCRIPTOR`)、未割当て枠は `EMPTY` (`BAD_DESCRIPTOR`) であり、差替え用の新記述子はまだ公開されていない。したがって、未書換えの旧 activation が出す API 33 は旧ハンドルなら `STALE_DESCRIPTOR`、未割当て index なら `BAD_DESCRIPTOR` で失敗する。既に番兵 ID へ書き換えられた旧 activation は空表の番兵 ID に当たり `BAD_DESCRIPTOR` で失敗する。手順 2・3 の完了後、差替えではさらに旧世代の実際の巻き戻しがすべて完了してから同じ ID の新記述子を公開するため、その新表は旧 activation から呼ばれない。

*`ddea26f` 実コード調査に基づく構造上の要件 (欄の分離と番兵表の配置)*:

+ *新規呼出し用 ID と復帰情報は現行構造のままでは書き換え分けられない (分離が必要)*: 現行 `ddea26f` の `identity_object()` (`ddea internal_headers/shizuku/templates/thread.hpp:288-293`) は、`IN_PLACE` 構成 (RP2350 / C6 / C5) では `call_stack.call_count != 0 ? record_at(call_stack.call_top_rec)->object : base_object` (`stack_call_record::object` は `ddea thread.hpp:164` の `uint16_t`、`enter_in_place` の `ddea internal_headers/shizuku/native_call.hpp:498-505` で設定。`base_object` は `ddea thread.hpp:263`) を返し、非 `IN_PLACE` (RP2040) では `call_stack.current_call_object` (`:110`) または `base_object` を返す (`identity_generation()` は `:294-301` で `record->generation` `:163` または `base_object_generation` `:112` を返す)。ここで戻り先 PC (`record->ret_pc`、`ddea native_call.hpp:74,275`) と戻り先 SP (`A::record_return_sp(record)`、`:276`) は別欄である一方、*`stack_call_record::object` と `thread::base_object` (非 `IN_PLACE` では `current_call_object` / `caller_object` / `identity[].previous_caller_object`、`ddea thread.hpp:110-111,128`・`ddea source/kernel/dispatch.cpp:383-388,403-411`) は新規呼出しの表引きと復帰・保護復元が同じ欄を共用している*。具体的には、(a) `pop_in_place_impl` (`ddea native_call.hpp:266-274,285-288,325-331,345,351`) が `prev_call->object` / `base_object` と `prev->object` から `kobj.privileged_of(prev->object)` (`ddea internal_headers/shizuku/templates/kernel_object.hpp:411` — 範囲検査なしで `m_objects[id].flags` を引く)・`kobj.return_region(caller_object)`・`A::switch_caller_protection(caller_object, core)` (`ddea arch/armv8m/armv8m.hpp:984-991,1001-1004`) を呼び、戻る段自身の `!kobj.privileged_of(record->object)` で stack 窓ゼロ化を判定する。(b) Armv8-M の復帰 `armv8m_prepare_resume` (`ddea internal_headers/shizuku/armv8m_resume.hpp:40-56`) も `const uint32_t object = thread.identity_object();` (`:42`) を読んで `return_region(object)` (`:13,43`) と `switch_caller_protection(object, core)` (`:55`) を実行する。(c) C6 の U-mode 例外復帰 (`ddea chips/esp32_c6/trap.cpp:528-541`) も `current_object()` (`ddea thread.hpp:318-320`: `ledger_top().object` または `base_object`) で `bounds` を引き未知 ID なら `stop(0xE004)` で停止する。よって現行の `object` / `base_object` 欄をそのまま番兵 ID へ書き換えると完走中の旧 activation が特権や保護窓を失う。`sizeof(stack_call_record) == 32` (`ddea thread.hpp:172-173`) と RP2350 の thread stride 480 B (`ddea thread.hpp:115-118,134-138`) の制約の中で、*新規呼出しで表を引く ID と復帰・保護復元用の `object` を別欄に分ける必要がある* (§6、§13)。
+ *番兵 ID の空表は現行 `m_descriptors` のままでは別行を持たない*: 現行の表は `method_descriptor_entry m_descriptors[OBJECT_COUNT][METHOD_DESCRIPTOR_CAPACITY];` (`ddea internal_headers/shizuku/templates/kernel_object.hpp:43-45,892`、`OBJECT_COUNT = 72` は `ddea configs/kit.bzl:12`、`METHOD_DESCRIPTOR_CAPACITY = 16`、`ddea chips/esp32_c6/test_trap_static.py:391` に宣言文字列の静的 assert あり) で、添字 `0 .. OBJECT_COUNT - 1` はすべて実オブジェクト枠 (`KERNEL_OBJECT_ID = 0` も `ddea source/kernel_object/handler.cpp:182,235,707-725` で `created = true` であり記述子所有を禁止していない)。また CALL は `index >= METHOD_DESCRIPTOR_CAPACITY || caller_id >= OBJECT_COUNT` (`ddea native_call.hpp:643`、`ddea kernel_object.hpp:362`) で `BAD_DESCRIPTOR` を返す。したがって、実際に番兵 ID で空表を引かせるには、(1) `SENTINEL_ID = NO_OBJECT` (`= OBJECT_COUNT`、`ddea kernel_object.hpp:62`、`OBJECT_COUNT < DESCRIPTOR_NONE = 0xFF` `:334-336`) 用に `m_descriptors[OBJECT_COUNT + 1][16]` へ常時全枠 `EMPTY` の 1 行 (+16 枠) を足し範囲検査を `owner > OBJECT_COUNT` に改める (`test_trap_static.py:391` も更新)、または (2) `0 .. OBJECT_COUNT - 1` の 1 枠 (例: `KERNEL_OBJECT_ID = 0` への記述子作成を禁止して常時空にする) を番兵用に予約する必要がある。一方、CALL の `owner >= OBJECT_COUNT` 範囲検査をそのまま残す前提であれば、(3) `NO_OBJECT` (`= OBJECT_COUNT`) を番兵 ID として配列を拡張せず表引き前の範囲検査で同じ `BAD_DESCRIPTOR` を返す構成も採れる (§6、§13)。

== 呼出し・復帰経路

```text
CALL (API 33)                       // svc 内、定数時間、再試行なし (世代照合なし)
  call_owner = call_identity_object() // 新規呼出しで表を引く ID (復帰用 object とは分離した欄。§5.5)
  if index >= CAPACITY or call_owner >= OBJECT_COUNT: BAD_DESCRIPTOR
      // 番兵 ID を専用空表行 (NO_OBJECT) に置く場合は > OBJECT_COUNT とし、全枠 EMPTY の空表から BAD_DESCRIPTOR (§5.5)
  d = &descriptors[call_owner][index]
  st = atomic_load_relaxed(&d.state)
  if st == EMPTY: BAD_DESCRIPTOR
  if st != VALID: STALE_DESCRIPTOR
  stack room check (call_record_room_at)          // 残す
  push ledger record (復帰用 object, call_owner, handler, kind, generation)  // 新規呼出し用 ID と復帰用 object を分けて記録 (§5.5)
  set_priv(d.privileged); callee entry = d.target_entry
  動的 stack 窓 (region 2) をスレッドと台帳段から更新 (独立)
  if !d.privileged and (core.token == 0 or core.token != d.window_token):
      MPU <- d.data/mmio/grant (region 3/4/5 を個別に書込み、RNR 1 回 alias は不可)
      core.token = d.window_token
  mpu_sync (全 region の dirty 状態に基づく DSB、独立)
  move r2 -> r0 (ABI)

EXIT (API 2)                        // 世代の再検証なし (決定 c)
  ledger depth / chain check (B, D)   // 残す
  restore caller privilege (privileged_of), frame, PSP
  caller grant: return_region(caller_object) の seqlock 整合読出しを残す (§8)
  動的 stack 窓 (region 2) を更新 (独立)
  if !caller_privileged and caller 窓 (region 3/4/5) が不一致:
      MPU <- caller window; core.token 更新または無効化
  mpu_sync (全 region の dirty 状態に基づく DSB、独立)
```

入れ子は開始時点で判定する。開始済みの段の EXIT および中断復帰 (`armv8m_prepare_resume` / C6 U 復帰) は、番兵 ID へ書き換えられない復帰・保護復元用の `object` / `base_object` 欄を使い (§5.5)、取消し後であっても台帳どおりに戻る。削除・差替えで停止対象となった段への復帰は §9.1 に従う。通常の復帰時の特権 (`privileged_of`) と貸与窓 (`return_region`) の引直しに関する回収条件は §9 で規定する。

`window_token` を使う場合の仕様・更新規則は次のとおり定める (段階導入として既存の `s_programmed_region` shadow を保ったまま記述子の前計算だけ先に入れる選択肢もある)。
- *一致の意味*: `core.token != 0 && core.token == token` が成り立つときは、そのコアの MPU 上の region 3 (`DATA`)・region 4 (`MMIO`)・region 5 (`GRANT`) の正規化済み RBAR/RLAR 符号化値がすべて同じである。なお RP2350 の実 region 番号は `REGION_STACK = 2`, `REGION_DATA = 3`, `REGION_MMIO = 4`, `GRANT_REGION_INDEX = 5` であり (`ddea arch/armv8m/armv8m.hpp:569-574`)、3 と 4・5 は Armv8-M MPU alias の 4 region 境界 (`{0..3}` と `{4..7}`) を跨ぐため *RNR 1 回の alias 書込みにはまとめられない* (S11 U→U トレースでも RNR 書込みは `2, 3, 2, 3` であり 4 回のうち 2 回が動的 stack である。`carbon-S11-stacked-trace-uu-33.stores:52,66,120,133`)。
- *動的 stack と DSB の独立性*: RP2350 の region 2 は同じ object でもスレッドと台帳段の stack ceiling で変化し、特権への復帰でも grant 更新と stack region 閉鎖が生じる (`ddea internal_headers/shizuku/armv8m_resume.hpp:34-61`)。また最終 DSB は全 region の `s_mpu_dirty` 状態で決まる (`ddea arch/armv8m/armv8m.hpp:925-959,965-990`)。よって動的 stack (region 2) と最終 DSB は `window_token` 判定から独立に扱う (C6 が固定窓・`bounds + pmp_epoch`・動的 stack `cur_win_lo/hi` を分けて比較しているのと同じ構成。`ddea chips/esp32_c6/trap.cpp:604-633`)。
- *初期化・全 writer・自コア無効化・wrap*: 起動時および停止/再参加時の初期値は `core.token = 0` (無効値) とする。API 33 だけでなく API 4・EXIT・PendSV 復帰・特権復帰など region 3〜5 を書き換える全経路が同じ arch 層の書込み口を通り、記述子外で書き換えたときは対応する新 token を設定するか `core.token = 0` に落とす。管理側の窓更新・付替えでは、受信コアだけでなく *自コアの `core.token` も `0` に無効化* する。設計上の選択 (案) として 32 bit token カウンタを採る場合、wrap するときは管理側が全参加コアに対して自コア無効化 + doorbell ACK で `core.token == 0` を確定させてから `1` へ巻き戻す。

== メモリ順序: 呼出し側の `valid` に acquire は要るか

結論: 既定の *「通常の (`volatile`) load で足りる」は撤回する*。呼出し側の状態 (`state` / `valid`) 読み込みは管理側の書き込みと並行に走るため、明示的な *`relaxed` atomic load (`__atomic_load_n(..., __ATOMIC_RELAXED)`)* を用いる (単一コア C6 の書き込み側も `volatile` store ではなく atomic store + `__atomic_signal_fence` または release/acquire を使う)。その上で、同期を管理側へ移して読者の `state` に acquire を置かない構成は以下の条件のもとで成立し得る。

条件: (1) writer 同士が表錠等で直列化されている。(2) 対象 store 後の `req_seq` release store を参加コアの doorbell ハンドラが acquire で読み、そのハンドラが *旧版を読む全区間 (SVC と PendSV の復帰経路。§8) の外* で走る。(3) 参加コア集合が固定・管理されており、未起動/停止から再参加するコアは入場再開前に acquire 同期と `core.token = 0` 無効化を済ませる。(4) `state` の単一コピー原子性が保証される幅 (1 byte または整列した 32 bit 語) である。

論証 (Armv8-M。RP2350 の Cortex-M33 を 2 コア):

+ Armv8-M の Normal メモリは弱い順序であり、アーキテクチャ上は同じコアの 2 つの load の観測順も保証されない。Cortex-M33 は実装上 in-order だが、論証はアーキテクチャのモデルで行う。例外の入口と出口は context synchronization event だが、DMB ではない。また単一コピー原子性と整列だけでは C++ における通常の変数や `volatile` 読み書きを `relaxed` atomic と交換できない (GCC の仕様上、`volatile` アクセスは非 `volatile` な記述子 payload を順序付けない。現行コードも `ddea internal_headers/shizuku/sequence_snapshot.hpp:10-32,44-55` で payload を含む全欄に明示的な atomic 操作を使っている)。
+ *取消し (VALID → REVOKED)*。書き手 A は `state = REVOKED` を atomic store し、DMB (または release 順序の `req_seq++`) を経て SIO DOORBELL (Device メモリ) へ store する。受信 B の doorbell IRQ ハンドラは、doorbell を消した後に `req_seq` を acquire で読み、`core.token = 0` 無効化を行ってから `ack_seq[B]` を release で書く。A が応答を acquire で読めば、A の取消しメソッドの完了は B のハンドラ実行の後に順序付く。B の以後の svc はプログラム順でハンドラの acquire より後にあるので、B の svc における `state` の `relaxed` atomic load は `REVOKED` を観測する。これは決定 c の「取消し完了後に通ればバグ」を満たす。
+ *旧版を読む区間に割り込まないこと*。doorbell IRQ の優先度条件 (§8) により、B で実行中の SVC および PendSV 復帰経路をハンドラが追い越すことはない (保留されて出口で走る)。その時点で開始済みの SVC は取消し完了前の呼出しなので、取消し単独の場合に限り完走してよい (決定 c。削除・差替えでは §9.1 の停止手順を加える)。
+ *公開・書換え (EMPTY/REVOKED → VALID)*。acquire が要るとすれば、B が新しい `state = VALID` を観測しつつ古い payload を読む場合である。猶予期間を挟む構成では、書き手は中身を書く → DMB → 猶予期間 (doorbell と応答) → `state = VALID` の順に書く。B は応答時点で旧版を読む全区間の外にいて、ハンドラの acquire で中身の新値と順序付けられている。その後の B の svc で `state` を非 `VALID` と読めば拒否を返し、`VALID` と読めばその `VALID` は猶予期間の後に書かれた値であるから、中身 load はプログラム順でハンドラの acquire より後にあり新値を観測する。ただし未割当ての fresh slot (`EMPTY → VALID`) については、作成ごとの doorbell 往復を省くため、writer が `state = VALID` を release store で公開し読者が `state` を acquire (`lda`) で読む方式、または複数件を一括で書いて 1 回の猶予期間にまとめる方式とも比較する (§5.2、§13)。
+ *同じコア*。A 自身の svc はプログラム順であり、取消しはスレッド文脈の kobj メソッドとして実行し自コアの SVC・PendSV より高い優先度の IRQ からは呼ばない (禁止する) ため、自コアの処理途中に割り込んで書き換えることはない。
+ *単一コア (C6)*。他コアへの doorbell 猶予期間は不要だが、コンパイラ・メモリモデル上の整合を保つため atomic store + `__atomic_signal_fence` (または release/acquire) を使う。

したがって記述子経路の acquire (`sequence_snapshot.hpp:25` の `desc.seq` lda、`atomic_base.h:144` の fence、`kernel_object.hpp:231` の呼び先版 lda) は svc 経路から管理経路へ移せる。一方、EXIT・PendSV の `return_region` seqlock の acquire は当面残す (§8)。また `armv8m.hpp:988-989` の窓 seq acquire / seq_cst は、CALL 側では記述子の前計算により消えるが、EXIT 側は §9 の退役規約および arch 層の窓管理と合わせて扱う。

== 多コア: doorbell の手順・定数時間塊分割・同時取消し

直接経路の CALL / EXIT には停止要求の検査を追加せず、通常経路の命令増分を生じさせない。番兵書換えと強制巻き戻しの費用は低頻度の取消し・削除側で負担する。

以下の「走行中の呼出しは完走」は取消し単独の場合を指す。削除・差替えでは同じ静止点で §9.1 の停止要求を扱う。`ack_seq` は要求 seq に対する doorbell 受信コアの静止点応答であり、その seq の旧版読者に対する当該コアの同期条件も満たす。ACK は他スレッドの書換え進捗や実際の巻き戻し完了を表さない。管理側は ACK、全対象の書換え設置、実際の巻き戻し完了を別々に追跡する。

+ 要求側 A: 表錠のもとで共有の変更 (`state` や中身。`OBJECT_REPLACE` / 持ち主取消しの場合は、旧 owner の記述子をすべて取り消した上で番兵書換え対象の旧 owner ID 等も共有状態に積む) を書く → `req_seq[A]++` を release で書く → DMB → SIO DOORBELL `OUT_SET` で相手コア B を叩き、自コアの `core.token` を必要に応じて `0` へ無効化する。
+ B の doorbell IRQ (*静止点の再定義と旧 activation 閉鎖*): RP2350 では PendSV が最低優先度 (`kPriorityLowest = 0xFF`) で走り (`ddea boards/rp2350_pico2/board.cpp:98-105`、`ddea chips/rp2350/chip.hpp:26-32`)、`CTX_RESTORE → shizuku_arm_prepare_restore → armv8m_prepare_resume` の経路で grant・stack・object の窓を読み書きして MPU と `mpu_sync` を更新する (`ddea arch/armv8m/armv8m_ctx.S:83-87,168-171`、`ddea modules/pico_sdk_support/rp2350/arch_glue.cpp:33-37`、`ddea internal_headers/shizuku/armv8m_resume.hpp:40-61`)。doorbell を単に「SVC より低い優先度」にしただけでは PendSV の窓処理を中断して ACK を返し得るため、doorbell IRQ は *「旧版の記述子・窓を読み、または MPU を更新する全区間 (SVC および PendSV の復帰経路を含む) に割り込まない優先度」(RP2350 では PendSV と同じ最低優先度群 `kPriorityLowest`)* に配置する。ハンドラは `IN_CLR` で消す → `req_seq[A]` を acquire で読む → `core.token = 0` で自コアの token キャッシュを無効化する → `OBJECT_REPLACE` / 持ち主取消し要求があれば、そのコアで走っている旧 owner の activation の「新規呼出しで表を引く ID」を番兵 ID へ書き換える (復帰情報は書き換えず走行中の呼出しは完走。管理錠は取らない) → 完了後に `ack_seq[B] = 読んだ値` を release で書く。
+ *定数時間の塊への分割 (割込み停止区間の上限を段数・スレッド数に依存させない)*: 相手コアの割込み停止は「定数時間ごとに途切れ途切れに」起きる形を条件とし、doorbell 受信ハンドラおよび管理側走査の仕事は 1 塊あたり固定定数 $K$ 単位 (stack の大きさが呼出し深度を決め、深度に `MAX_DEPTH = 32` の上限検査はない。`THREAD_COUNT` (既定 `configs/kit.bzl:7` で 32。他の kit 設定では異なる) にも依存しない) に分割して、塊の間で割込み (`PRIMASK`/`BASEPRI`、C6 は `mstatus.MIE`) と管理錠を開ける。
  - *区切り方*: doorbell 受信ハンドラは割り込み停止時間を定数時間の塊に分ける。走行中の旧 activation に対する書換えは、SVC/EXIT と PendSV の復帰経路に割り込まない静止点で行う。書換え前に EXIT が先行し得るので、各静止点で当時の実行文脈と残段を再同定し、カーソルが古くなっていれば現在の例外フレーム・台帳から対象を再探索する。(a) 走査カーソル + 自 IRQ 再保留では最大 $K$ 段ずつ必要な ID・戻り先を書き換え、現在の実行文脈に必要な書換えがすべて設置されるまで、その要求 seq の ACK を保留する。残りの塊を処理する間は上位 IRQ や他処理を通す。(b) 最内段の $O(1)$ 書換え + 管理側委譲では、単一の最内段に限らず、停止対象が top なら例外フレーム、外側なら復帰に使う内側記録の `ret_pc` 等に巻き戻し経路を設置してから ACK し、全スレッド・非走行段の走査は管理側で続ける。EXIT や再開側には検査・フックを加えない。どちらも静止点前に EXIT が進んで対象へ一時復帰し得ることを許容し、予約は必要な戻り先書換えを実際に設置した時点で成立する。捕捉または予約のみでは巻き戻し完了とせず、同 seq の ACK はそのコアの静止点・旧版読者同期条件を満たし、必要な走行文脈書換えを設置した後に返す。
  - *非走行・移動中スレッドと単一コア (C6)*: 管理側が担当する中断中 (`SUSPENDED`)・待機中 (`READY` / `WAIT_GRANT`、`ddea source/kernel/thread.cpp:249-264,314-318,340-346`) のスレッドと入れ子の外側段を、`THREAD_COUNT` 全体一括ではなく $K$ スレッドまたは $K$ 台帳段ごとに走査し、必要な戻り先書換えを設置する。移動・状態変更時に誰が未設置の書換えを引き継ぐかの具体規約は §13 に残す。単一コア (C6) は doorbell 送信・応答待ちを持たず、割込み可の管理メソッドが直接、走行中および待機中スレッドの台帳・base に同じ定数時間 $K$ の塊分割書換えを行う。
  - *塊の上限の見積り方*: 1 回の割込み停止区間 (1 塊) の最大時間 $T_"mask,max"$ は $T_"mask,max" = C_"fix" + K dot C_"unit"$ で見積もる。$C_"fix"$ は割込みマスク開閉 (または IRQ 入退場)・カーソル/錠の操作・`req_seq` / `core.token` / `ack_seq` 更新などの 1 塊あたり固定費用、$C_"unit"$ は 1 台帳段または 1 スレッド base あたりの「台帳連鎖確認・`call_owner == old_id` 判定・番兵 ID と必要な戻り先の書換え」の固定命令列である (いずれもループ無しの SRAM 上定数命令)。呼び出し段数やスレッド数の増加は塊の回数 $N_"chunks" = ceil(N_"total" / K)$ を増やすだけで、1 回あたりの停止上限 $T_"mask,max"$ を増やさない。$C_"fix"$ と $C_"unit"$ の実サイクル数は実機で計測し (§12)、許容する最大割込み遅延 $L_"max"$ に対して $C_"fix" + K dot C_"unit" <= L_"max"$ を満たすように $K$ を決める。取消し済み旧表では割当て済み枠が `REVOKED`、未割当て枠が `EMPTY` であり、`VALID` は 0 件である。空の番兵表・未割当て index は `BAD_DESCRIPTOR`、旧ハンドルの `REVOKED` は `STALE_DESCRIPTOR` となる。差替え用の新記述子は、必要な書換え設置と旧世代の実巻き戻しが完了するまで公開しない。
+ *EXIT・PendSV の `return_region` 整合読出し*: EXIT・PendSV は `d.state` の公開門を通らず行を直接読み、`GRANT_REGION` (`ddea source/kernel_object/handler.cpp:623-640`) は `region_base` と `region_limit` を別々に書くため、更新前後の猶予期間だけでは並行に新しく始まる EXIT・PendSV と重なる読出しを防げない。したがって EXIT・PendSV の `return_region` の seqlock (`ddea internal_headers/shizuku/templates/kernel_object.hpp:474-499`) は当面残す。将来これを削る場合は、固定プール内に完成済みの不変な窓を作り参照を 1 語で一括公開して旧版回収まで全読者を覆う別設計が必要となる (§13)。
+ A は `ack_seq[B] >= 自分の seq` (wrap を考慮した符号付き差分比較) になるまで、割込み可のまま待つ。seq は単調増加なので、複数の要求は 1 回の応答にまとめてよい。
+ *同時取消しと管理錠*: A と B が同時に取消しを待っていても、両コアで doorbell IRQ が受理でき、ACK 側が管理錠を取らず、要求と応答を正しく対応付ければ相互待ちにはならない。ただし既存の `m_table_lock` は `ARCH::cas32` によるスピン錠であり (`ddea source/kernel_object/handler.cpp:1121-1124,1144-1162`)、それ自体は IRQ 可否も保持者が走り続けることも保証しない。よって (a) 錠の取得中・保持中に doorbell IRQ を止めない規律と保持者が退避されない規律を守るか、あるいは (b) 状態変更と `req_seq` 採番だけを錠内で行い ACK 待ちは錠外で行う設計とする。
+ *待ち時間の上限と応答不能時の扱い*: RP2350 の board は両コアを flash lockout victim として登録している (`ddea boards/rp2350_pico2/board.cpp:81-105`)。優先度だけでは `PRIMASK`/`BASEPRI` のマスク区間、高優先 IRQ の継続、flash lockout、未起動・停止コアの時間を上から抑えられず、WFI 中のコアも対象 IRQ で起床・応答できる設定かに依存する。よって「待ち時間が svc 1 回分 + 高優先 IRQ 分で有界」と主張できるのは、*参加コア集合を管理し、`PRIMASK`/`BASEPRI` マスク区間・高優先 IRQ 干渉・flash lockout・未起動/停止/WFI コアの振る舞いを上から束縛できる構成に限る*。またタイムアウトを設ける場合でも、*未同期のまま取消し成功 (`OK`) や再公開・資源回収を返してはならず*、待機継続・失敗返却・panic のいずれかに倒す。

== メモリの解放・付替えと取消しの分離

取消しの完了条件 (以後の新規入場を閉じること) と、オブジェクト行・世代・コード・stack・窓の backing メモリを再利用できる回収条件は別個に規定する。

+ 現行の EXIT の一部は `privileged_of(prev->object)` / `privileged_of(record->object)` で *現在のオブジェクト行* から呼び手の特権を引き、貸与窓も `return_region(caller_object)` で引き直す (`ddea internal_headers/shizuku/native_call.hpp:269-286,318-345,498-510`、`ddea internal_headers/shizuku/templates/kernel_object.hpp:410-411`)。旧コードと stack メモリだけを温存しても、開始済み activation が残っている間に同じオブジェクト行を別世代へ付け替えれば、復帰時の特権と窓を正しく保てない。
+ 現行の中断復帰 (`armv8m_prepare_resume`) は停止前に保存した貸与窓より *復帰時点の grant (`return_region`)* を優先しており、中断中に grant を `{0, 0}` 等へ変更すると再開時にその値が適用される (`ddea internal_headers/shizuku/armv8m_resume.hpp:9-14,40-55`、`ddea tests/arm_inplace/armv8m_resume_window_test.cpp:169-174,191-208`)。「開始済みなら完走可能」と「開始時の全窓を固定保持」は同義ではない。
+ したがって取消しメソッドは「新規入場の閉鎖」だけを担い、資源の再利用は管理側が旧世代の完全な退役を確認してから行う。固定プール上の旧世代を退役待ちにして管理側が一貫したスレッド状態を取得してから回収する方式なら svc に参照カウントを足さずに済むが、確認対象は走行中 2 コアの top だけでなく、全スレッドの `base_object`、外側の台帳段、中断中・移動中のスレッド、保存済み handler / 復帰先を含み、回収対象への API 4 等からの新規参照も先に閉じる必要がある。*回収方法が確定するまでは、取消し完了だけを理由に資源を再利用しない*。窓を狭める変更が走行中の呼出しに即時に効くことは求めない。削除・差替えのときは §9.1 の強制巻き戻しを全コア・全スレッドで終え、旧世代を参照する call frame・capability・callback が残っていないことを確かめてから、旧オブジェクト行・コード・stack・窓 backing を回収する。
+ *番兵 ID 書換え完了と資源再利用の関係*: §5.5 の手順 1〜4 によって旧 owner activation の新規呼出し用 ID を番兵 ID へ書き換え終えても、それ自体は「旧 activation による新記述子表の API 33 呼出しの閉鎖」だけを達成する。取消し単独で完走中の旧 activation や削除・差替えで巻き戻し待ちの旧 activation は書き換えられない復帰用 `object` / `base_object` 欄を使って EXIT や `armv8m_prepare_resume` / C6 U 復帰時に元のオブジェクト行 (`m_objects[id]` の特権と `return_region`)、`s_object_windows[id]`、旧コード・stack backing を参照し続けるため、復帰用の特権・保護窓を旧世代分として別に保持する仕組みを入れない限り、番兵書換えと新記述子公開の完了だけを根拠にそれらの資源を新 owner 用に上書き・再利用してはならない (§13)。

=== 削除・差替え時の強制停止

2026-12-14 のユーザー決定。*削除 = 取消し + 走行中の呼出しの強制停止* とする。オブジェクトの削除と dynamic object replace (`OBJECT_REPLACE` の旧世代の退役) では、取消しで旧世代への新規入場を閉じ、旧世代のメソッドを実行中の呼出しと旧世代を実行主体とするスレッドを強制停止する。決定 c の完走は取消し単独の認可上の契約である。削除・差替えは資源回収を伴う操作であり、強制巻き戻しで対象の呼出しを抜けさせる。停止させたはずのコードが走り続けるとデバッグできないため、*削除・差替えメソッドが成功して戻った時点で、どのコアにも旧コードの実行がなく、その後も旧世代へ復帰しない* ことを契約とする。現行 `OBJECT_REPLACE` の世代更新と旧 owner 記述子の無効化 (`ddea source/kernel_object/handler.cpp:484-495`) は入場を閉じる側の処理である。

+ *停止点*。相手コアでは §8 と同じ静止点で doorbell を受理し、割り込まれた文脈が対象世代の呼び先コードを実行中のときだけ、その実行を強制停止する。SVC や PendSV の復帰経路の途中では止めず、その区間を抜けた文脈で判定する。対象の同定には復帰用の object と世代を使い (§5.5)、番兵 ID 化の有無にかかわらず停止対象を追えるようにする。
+ *台帳に沿った巻き戻し*。doorbell が静止点で受理されたとき、書換え前に EXIT が先行していれば、その時点の実行文脈と残る台帳段を再同定して対象を捕捉する。対象が top 段なら例外フレームの戻り先を巻き戻し経路へ差し替え、外側段ならその段へ復帰するときに使われる内側台帳記録の `ret_pc` 等を巻き戻し経路へ差し替える。必要な書換えを実際に設置した時点でその段の予約が成立する。書換え済みなら、後続の EXIT がその戻り先に達した時点で巻き戻し経路へ誘導する。静止点までに EXIT が対象段へ一時復帰する可能性を残し、その実行を巻き戻し完了と数えない。複数対象段がある場合は最も外側の対象段まで内側から台帳を外し、対象外の呼び手に中断エラーを返す。base 自体が対象なら thread を終了させる。対象段の捕捉、予約、戻り先書換えは巻き戻し完了ではない。完了は実際に対象呼出しの巻き戻しが済み、旧世代のコードを実行中の文脈も復帰可能な対象段も残らない状態を指す。走行中スレッドの書換えは SVC/EXIT と PendSV に割り込まない doorbell 静止点で行い、非走行スレッドは管理側が書く。復帰には §5.5 の復帰・保護復元用欄を使い、呼び手の特権と PSP / PSPLIM (C6 は SP) は台帳保存値で戻す。貸与窓は通常 EXIT・中断復帰と同じ復帰時点の `return_region` を適用し、取消し・縮小後の貸与窓を復活させない。他の保護窓は台帳保存値で戻す。削除では全コア・全スレッドの巻き戻し完了後に成功を返す。差替えではその後に同じ ID の新記述子を公開し、成功を返す。エラーは専用のコードを新設する案と、既存の `BAD_OBJECT` を削除で中断された呼出しにも適用する案 (`ddea internal_headers/shizuku/object_api.hpp:220-228`) を比較し、ABI を確定する。
+ *非走行の段と停止状態*。中断中・待機中の thread と入れ子の外側段は管理側が走査し、必要な戻り先書換えを設置する。走査中に移動・状態変更が起きた場合の書換え所有権引継ぎ規約は §13 に残す。切替え (`do_switch`)・`grant_unwind`・待機解除などが停止済み状態を上書きし、巻き戻し完了前に対象段を再実行させない状態ガードを設ける。D54/D57 では切替えと grant 巻き戻しでスレッド状態を無条件に上書きしたため停止後も走り続けて見え、両経路に状態ガードを入れた。`sleep_us` の抜け条件にも状態を加えた。`CTX_RESTORE` の全経路で検査する案は、測定で効果がなく不採用だった (D54/D57、`docs/record/kernel_v2_record.typ:179`)。この記録はスレッド停止の事例である。強制巻き戻しの実装でも同型の状態ガードを設ける。
+ *割込み停止の上限*。受信側で停止を確定して巻き戻しへ制御を渡す処理と、管理側で予約・巻き戻しを進める処理を §8 の単位に区切り、各単位を定数時間で処理し単位間で割込みと管理錠を開ける。必要な戻り先書換えを設置できるまで削除・差替えは完了扱いにしない。窓の消去など段ごとの可変長処理も割込み停止中に一括実行しない。doorbell の静止点 ACK、戻り先書換え設置済みの予約、実際の巻き戻し完了は区別して記録する。ACK や書換え設置後に巻き戻しが保留中なら成功を返さない。
+ *計算ループと到達性*。D57 の記録では syscall を出さない純粋な計算ループは実行量が切れるまで止まらない。doorbell が対象コアに届き、対象コードの実行中に割込みがマスクされていない区間で受理されれば、syscall を待たずに止められる可能性がある。`PRIMASK` / `BASEPRI` で受理を妨げる区間や flash lockout 中には受理できない (§8)。停止要求が未処理のままなら成功を返さず、旧資源の回収も行わない。
+ *後始末と通知 (案)*。カーネルは停止と巻き戻しの仕組みを提供する。呼び先が保持していたロック、途中まで更新した共有状態の復旧はオブジェクト側の責務とし、直列化は呼び先が選んで使う。停止を知らせる口は、停止対象の世代と thread を、呼び先が登録した管理側の通知先へイベントとして渡す案とする。通知先は停止対象のコードへ入り直さずに後始末を行える必要がある。
+ *回収と進捗の観測*。全コア・全スレッドで巻き戻しを完了してから、§9 の条件に従いコード・stack・窓を回収する。旧世代を参照する call frame・capability・callback が残っていないことを確認するホットスワップ要件 (`docs/06_esp32_port_manifest.typ:28`) に従う。管理側から削除・差替え対象の世代ごとに巻き戻し待ちの段数と対象 thread を読み出せるようにし、どこで停止が保留されているかをデバッグ時に確認できるようにする。走査中は未走査分があることも示す。
+ *単一コア (C6)*。他コアへの doorbell や応答待ちはない。割込み可の管理メソッドが台帳と thread 表を §8 の定数時間単位で直接処理し、番兵 ID 書換えと強制巻き戻しを行う。対象段が管理メソッド自身の外側にある場合も、例外復帰前に巻き戻しを経て、存続する呼び手へ制御を返す。呼び手の特権と SP は台帳保存値から、貸与窓は復帰時点の `return_region` から復元し、他の保護窓は台帳保存値を使う。停止と回収の完了条件は多コアと共通である。

== 削減の推定

出発点は cf05747 の U→U API 33 = 729 命令 (*静的分類*)。行は `insn-classify.py` で全行を再分類して得た (出力はスクラッチのみ。原資料には書いていない)。初稿の数値 (合計 113〜255 削減、ddea26f 基準で *448〜584 命令*、CPI 1.81 換算で約 *810〜1056 cycles*) を含め、本節の数値はすべて `cf05747` の区分を流用した未検証の *設計試算* である。

停止要求の検査やフックを直接 CALL / EXIT 経路へ加えず、巻き戻し経路も通常の直接経路へ命令を追加しないことを設計条件とする。したがってこの設計上は直接経路の命令増分を見込まず、費用は低頻度の管理側で負担する。これは実測結果やアーキテクチャ性能の断定ではない。

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [区分 (729 中)], [消える (推定)], [消えるもの (file:line、cf05747)], [残すもの と理由],
  [A 108], [43〜47],
  [記述子の seqlock と写し: `sequence_snapshot.hpp:15` 中 41 (← `kernel_object.hpp:377-388`)、`:25` 1、`:32` 2、`atomic_base.h:144` 1 (計 45 から直接 load 6〜10 を残す = 35〜39)。持ち主世代・呼び先版・無効判定: `native_call.hpp:625` (2)、`:641` (3 → 状態語判定 約 2 で 1)、`:645` (3)、`:650` (2) の計 `2 + 1 + 3 + 2 = 8`。算術: 下限 `(45 − 10) + 8 = 43` (前回 38 に `owner_generation` 照合 5 を戻した値 `38 + 5 = 43`)、上限 `(45 − 6) + 8 = 47` (`42 + 5 = 47`)],
  [記述子欄の直接 load 6〜10 (入場に要る値)。新規呼出し用 ID 読み (現行 `identity_object`: `thread.hpp:268,290` 4 と `native_call.hpp:624` 1 の A 帰属分) と index・呼び手 ID 範囲検査 (`native_call.hpp:628`) 2。EXIT の `return_region` seqlock (計 44 から直接 load 約 6 を残す 38 命令、ddea の S6 で約 6 削れ済み) は当面残す (§8)。初稿上限 85 はこの 38 を含む値 (`47 + 38 = 85`)],
  [B 13], [0],
  [—],
  [`native_call.hpp:307,315,349-352` は台帳の連鎖・復帰先・`native_route` の復元であり、世代の検査ではない。決定 c で「exit で世代を再検証しない」ことは cf05747 で既に成り立っている],
  [C 57], [14〜16],
  [版の acquire: `kernel_object.hpp:231` 2、`:449` 2。`snapshot_descriptor` の制御: `:371,375,376,385` 13 のうち 10。`set_priv` 用の特権 bit の取出し (`native_call.hpp:494` 7 のうち 0〜2)],
  [cf05747 の API 33 の C にはメソッド表引きも認可も既に無い (§4)。残りは認可ではない: `armv8m.hpp:136,142,143` 11 (例外フレーム長と戻り SP)、`:470-491` 16 (caller stack の余地検査。SP に依存するので前計算できない)、`native_call.hpp:456,462` 3、`:494` 5〜7 (CONTROL)、`kernel_object.hpp:404` 5 (EXIT で呼び手の特権を表から引く)],
  [D 70], [0],
  [— (初稿の `0〜2` は不採用)],
  [台帳の push/pop・連鎖検査 (`native_call.hpp:69-96,253-279,483-490`)。`native_call.hpp:488` の `record->generation` (2 命令) は `ddea thread.hpp:294-300` → `ddea kernel.hpp:381-383` を通って `export_method` (`ddea handler.cpp:654-658`) と記述子作成 (`ddea handler.cpp:706-715`) が消費するため削れない],
  [E 125], [0],
  [—],
  [`armv8m_ctx.S:198-251` 24、`armv8m_resume.hpp`、`armv8m_svc.hpp:70,75`、`armv8m.hpp:437-458,552,560,645,646,1003`、`kernel.hpp:344`。PSP/PSPLIM/CONTROL と例外フレームは記述子の設計と無関係。`armv8m.hpp:447` は ABI],
  [F 215], [28〜54 (既存 shadow 維持時。token 併用でも 134 未満)],
  [既存 shadow 維持の前計算のみ: CALL 側の `ensure_object_window` (`armv8m.hpp:989` と `object_window.hpp:12-37` の往復 64 の半分 約 32 → 直接 load 約 6 で −26) と CALL 側 `grant_window_entry` (`armv8m.hpp:731` 4 の半分 −2) で 28 命令、§9 の退役規約のもとで EXIT 側の `s_object_windows[caller]` も直接 load にすれば 54 命令 (なお、この EXIT 側の −26 は `DATA`/`MMIO` 用の `ensure_object_window` であり、区分 A の `GRANT` 窓 `return_region` を融合した ddea S6 / `f4f8948` とは重複しない)。`window_token` で region 3〜5 の shadow 比較 (`:719,720,724,928,950-952`) を置換する場合は追加で削減余地があるが、region 3・4・5 の RNR 1 回 alias 統合 (`:930,935,939` 24 → 14、−10) は成立せず撤回、DSB の dirty 管理 (`:957-959` 14 → 6、−8) と動的 stack (region 2) の shadow 比較も独立に残すため、初稿の上限 152 から 10 と 8 と動的 stack 分を引いた 134 未満に留まる],
  [例外フレームの組立て `armv8m.hpp:136,532-539,896,906,907` 19 (分類上 F だが窓ではない)。動的 stack (region 2) と MPU レジスタへの実書込み (RNR/RBAR/RLAR 個別書込み)、全 region の `s_mpu_dirty` に基づく DSB。U 隔離の 8 region 構成は変えない。P→P は特権 callee の印で MPU に触れず、`mpu_writes = 0` を保つ],
  [G 137], [0],
  [—],
  [API 33 専用の G は ddea で解消済み (§4)。残りは SVC 入口・番号の switch・return stub・計測ループ],
  [H 4], [0], [—], [`armv8m.hpp:984,991` (`ensure_object_window` の呼出し枠)。F の上限側で一部消える可能性があるが、数えない],
  [計 729], [85〜117 (shadow 維持時)], [], [算術: `43 + 14 + 0 + 28 = 85` 〜 `47 + 16 + 0 + 54 = 117`。cf05747 基準の残り `612〜644` (`729 − 117 = 612`、`729 − 85 = 644`。`window_token` 併用時も削減上限 `47 + 16 + 134 = 197` 未満のため残り `729 − 197 = 532` 超)],
)

ddea26f 基準の見通しと限界 (未検証の *設計試算*):

- 既存 shadow 維持の最小構成 (削減 85〜117 命令) を ddea26f の 697 命令から単純に差し引くと `697 − 117 = 580` 〜 `697 − 85 = 612` の *約 580〜612 命令* になる (`window_token` を併用しても合計削減は `47 + 16 + 134 = 197` 未満で `697 − 197 = 500` 命令超となり、初稿の *448〜584 命令*・CPI 1.81 換算で約 *810〜1056 cycles* の下限 448 には届かない)。
- 初稿の 448〜584 命令も上記の改訂試算も、旧版分類器 (`insn-classify.py`) が `cf05747` の ELF・raw に固定された区分を再利用した試算であり、S11 (`ddea26f`) での出口融合後の帰属、動的 stack、必要な世代記録、新規呼出し用 ID 欄の分離・記録、token 更新・管理側同期の追加費用を S11 の同一区間で再帰属した結果ではない。よって採用根拠にはせず、S11 での再トレースと実測 (§12) で確定する。
- cycles は命令数 × 現 CPI (1260.5 / 697 ≈ 1.81) の平均換算にすぎず、個々の MPU store や barrier の限界費用を与えない。また追加する直接 load や token 比較のメモリ待ちも未測定である。
- P→P と U→P は、A と C の削減分 (`43 + 14 = 57` 〜 `47 + 16 = 63` の `57〜63` 命令のうち P→P のトレースに現れる分) が効く。F の削減は P→P ではほぼ効かない (F 66 のうち窓の seqlock の経路を通らない)。P→P の目標も ddea の再トレースで出す。

== seL4 との比較

事実 (出典を確認済み):

- Blackham の博士論文 (2013) §8.4 (印刷 p.159、PDF p.179) は、ARM1136 の seL4 の Call と ReplyWait の fastpath が「total around 120–130 instructions each」と述べる。§8.6 (印刷 p.166、PDF p.186) は「approximately 120 unique instructions executed by a one-way IPC」と述べる。いずれも片道あたりの命令数 (後者は unique) である。
- Lyons, McLeod, Almatary, Heiser, *Scheduling-Context Capabilities* (EuroSys 2018) の Table 2 は、ARM (i.MX6、Cortex-A9) で call が base 288 / MCS 350 cycles、replyRecv が base 313 / MCS 339 cycles とする。往復 (call + replyRecv) は base 601 / MCS 689 cycles になる。
- seL4 の fastpath の C 実体は `src/fastpath/fastpath.c` の `fastpath_call` と `fastpath_reply_recv` である。revoke は `src/object/cnode.c` の `cteRevoke` が `isMDBParentOf` で派生 cap を辿る反復処理である。endpoint の最後の cap の finalise は `src/object/objecttype.c` の `finaliseCap` から `src/object/endpoint.c` の `cancelAllIPC` を呼ぶ。行番号は版で動くので、ここでは挙げない (草稿の行番号つきリンクは未確認のため削除した)。

比較基準 (2026-10-29 ユーザー決定) と評価:

- *比較基準*: 2026-10-29 のユーザー決定により、RP2350 (Cortex-M33 + MPU) は Cortex-A9 の seL4 との cycles 比較を行わず、*(1) Cortex-M + MPU 上の OS の実測値* と、*(2) 計測区間と命令数の定義を明記した seL4 命令数* で比べる。C6 (ESP32-C6) は U54 基準を維持する。現時点の資料からは、Cortex-M + MPU 上の比較 OS に対する勝敗は決まらない (初稿の「A9 の seL4 に cycles で届かない」とする結論は削除した)。
- *命令数の条件差*: Blackham §8.4 の「120–130 instructions」はインライン化とコードサイズを論じた静的な目安であり、§8.6 の約 120 命令は片道で実行された *unique* 命令数である。Unicorn のトレース値 (697 命令。シミュレーションの命令数) や §10 の試算は往復の *動的実行命令数* であり、計測区間も数え方もそろっていない。片道の目安を単純に 2 倍した 240〜260 命令との比 (初稿の 1.7〜2.4 倍) は、条件をそろえた動的実行比ではない。
- *差の内訳 (推定)*: 本案は U→U で MPU region の書換えと DSB、動的 stack 窓の開閉、caller stack 上の台帳の連鎖検査を行う (E 125、D 70)。保護の単位が異なり、RP2350 の次に削る候補は E (`armv8m_ctx.S` 24 と `armv8m_resume.hpp`) と U→U で書き換える region 数と考えられる。

== 試験計画 (未実施)

各試験は状態だけでなく、戻り値・深さ・SP・入力レジスタ保持・副作用を assert する。host と実機は別に記録する。

+ *削除・差替えによる強制停止 (§9.1)*。旧コードが副作用を出し続ける呼出しと旧世代の base スレッドを用意し、削除・差替えの成功直後に副作用の累積値を読み、その後に全コアで切替えと復帰を起こしても増えないことを確かめる。実行中・中断中・移動中・入れ子の外側段を対象にし、巻き戻し待ちの段数と対象 thread が観測でき、成功時に残件がないことを確かめる。対象外の呼び手に中断エラーが返り、台帳深さ・特権・PSP / PSPLIM (C6 は SP) が台帳保存値に戻ることを assert する。巻き戻し後の貸与窓は変更直前の grant ではなく復帰時点の `return_region` と一致し、grant を取消して `{0, 0}` にした場合も、範囲を縮小した場合も旧範囲が復活しないことを assert する。他の保護窓は台帳保存値に戻ることを別に assert する。停止済みスレッドが切替え・`grant_unwind`・待機解除で再実行されないことも確かめる。実機では syscall を出さないループで、doorbell の受理が可能な場合とマスクで遅れる場合を区別し、停止を確認する前に成功が返らないことを確かめる。C6 でも管理側の直接処理で同じ停止・復帰条件を確かめる。

+ *作成時の認可と範囲検査*: self / 親 / 直接の子 / kernel role は成功し、兄弟や孫、`KERNEL_OBJECT`・現在の `svc_handler_object` は拒否されることを確かめる。拒否時に記述子表と台帳が変わらないことも見る。未割当て (`EMPTY`)、index 範囲外、`owner` 範囲外、および番兵 ID へ書き換えられた旧 activation からの呼出しが `BAD_DESCRIPTOR` を返し、取消し済み (`REVOKED`) が `STALE_DESCRIPTOR` を返すこと (`ddea source/selftest/test_dispatcher_v1.cpp:1213-1245` 互換。ただし `:1214,1229` の旧 `owner_generation` 不一致による `STALE_DESCRIPTOR` 試験は番兵 ID 書換え後の `BAD_DESCRIPTOR` 試験へ置き換えるか ABI 変更として記録する)、取消し済み slot が同一 owner 世代内で再利用されないこと (`ddea source/kernel_object/handler.cpp:726-740`) を確かめる。`call_ladder.cpp:1433-1449` 等の互換試験は維持する。
+ *前計算の正しさ*: 作成直後の記述子の `target_entry` と窓値が、API 4 の経路で解決した値と一致することを assert する。
+ *即時取消し (単一コア)*: 取消しメソッドの完了後、API 33 が `STALE_DESCRIPTOR` を返し、入口の副作用が増えないことを確かめる。完了前に開始した呼出しは完走し、台帳が元の深さに戻ることも確かめる。
+ *即時取消し (2 コア)*: コア 1 が同じ index を連続して呼ぶ間に、コア 0 が取り消す。取消しメソッドの戻り以後に開始した呼出しが 1 件も通らないことを assert する。コア 1 の呼出しの開始時刻と、取消しの戻り時刻の記録で判定する。
+ *番兵 ID による旧 activation 閉鎖*: `OBJECT_REPLACE` の入場閉鎖段階と持ち主取消しで (a) 相手コア走行中・中断中 (`SUSPENDED`)・待機/移動中 (`READY` / `WAIT_GRANT`)・入れ子の外側段にある旧 owner の activation が、書換え完了後にすべて番兵 ID を持つことを assert する。取消し単独で存続する旧 activation からの API 33 は、同じ数値 ID で新 owner の記述子を公開した後も `BAD_DESCRIPTOR` になることを確かめる。(b) 塊分割による書換え途中 (差替え用の新記述子公開前) に塊間で割込みが入って未書換えの旧 activation が API 33 を呼んでも、取消し済み旧表は `REVOKED`、空の番兵表・未割当て index は `EMPTY` としてそれぞれ `STALE_DESCRIPTOR` / `BAD_DESCRIPTOR` になり穴ができないことを確かめる。(c) 取消し単独で書換え開始時点で走行中だった呼出しおよび番兵書換え済みの旧 activation への EXIT・`armv8m_prepare_resume` 復帰が、復帰用 `object` 欄により正しい特権、復帰時点の貸与窓 (`return_region`)、他の台帳保存窓、台帳深さで正常に完走することを確かめる。(d) doorbell ACK と必要な戻り先書換えが先行し実際の巻き戻しが保留中の間は、差替えの新記述子が未公開で成功も返らず、実際の巻き戻し完了後に同じ ID の新記述子を公開してから成功を返す順序を assert する。削除では巻き戻し完了後に成功し、新記述子は公開されないことも確かめる。
+ *割込み停止区間の上限計測*: stack の大きさで決まる最大段数まで、およびスレッド数 (少数〜`THREAD_COUNT`) を変化させ、doorbell 受信ハンドラと管理側走査 (単一コア C6 の直接走査を含む)、強制停止の予約・巻き戻し (§9.1) の 1 塊あたり割込み停止区間の最大サイクル数と高優先 IRQ の割込み応答遅延を実機で計測する。段数・スレッド数に依存しない定数上限 ($C_"fix" + K dot C_"unit"$) に収まることと、塊間で保留中の上位 IRQ が受理されることを確かめる。
+ *同時取消し*: 両コアが同時に別々の取消しを行っても両方が完了すること (相互待ちが起きないこと) と、応答の seq が単調であることを確かめる。
+ *付替えと handler 登録*: (a) 同一世代内の付替え (§5.4) や取消し単独の開始前に *すでに入場を確定していた旧呼出しが正常に完走* し、復帰時の特権・窓・台帳深さが正しいことを成功条件に含める。(b) 更新と並行する新規呼出しが `STALE_DESCRIPTOR` か新値での入場のどちらかになり、新旧の入口と窓が混ざらないことを確かめる。(c) 通常オブジェクトを SVC handler へ登録したときは旧記述子が不可逆に `STALE_DESCRIPTOR` となり、登録解除後に API 4 が再び通っても旧 API 33 は通らないこと (`b7fa4e8`、`ddea tests/native_route_test.cpp:246-276`) を確かめる。
+ *入れ子と EXIT*: 子の中で親側の記述子を取り消しても、開始済みの段が台帳どおりに戻ることを確かめる。EXIT は世代を見ない。中断復帰 (`armv8m_prepare_resume`) で復帰時点の grant が適用されることも確かめる (`ddea tests/arm_inplace/armv8m_resume_window_test.cpp:169-208`)。
+ *MPU*: P→P API 33 で `mpu_writes == 0` になること、および U→U・U→P・P→U・PendSV 復帰の各遷移で 8 region それぞれについて *region 番号・有効 bit (`RLAR.EN`)・権限 (`AP` / `XN`)・正規化した上下限 (`BASE` / `LIMIT`)* が C0 と一致することを確かめる。自コア更新・doorbell 後・32 bit wrap 時に `core.token` が無効化されること、token 一致時にも動的 stack (region 2) と最終 DSB が正しく実行されることも見る。
+ *静止点でのカーソル再同定*: 書換え前に EXIT が先行して走査カーソルが古くなった場合 (§8 の静止点の区切り方) に、静止点で現在の例外フレーム・台帳から対象を捕まえ直し、必要な ID・戻り先の書換えを設置できることを確かめる。カーソルが指す段が既に抜けた場合と、内側へ進んだ場合の両方を assert する。
+ *計測*: ddea 系の ELF で U→U・U→P・P→P を再トレースし、§10 の区分ごとの推定と照合する。直接 CALL / EXIT 経路の命令数が改訂前と同じであること (停止要求の検査・フックを足さない設計条件、§10) も、この再トレースで確かめる。実機 `per_rt` も取る。

== 未決事項

- 強制巻き戻し (§9.1) で保存する特権・他の保護窓・SP の台帳上の配置、例外フレームからの巻き戻し経路とエラー ABI、停止通知先の登録・寿命、待ち段数・対象 thread の読出し口を決める。貸与窓は復帰時点の `return_region` を使う。旧世代自身が削除・差替えを要求したときの完了通知先、割込み停止の上限と停止を確認できない場合の扱いも確定する。
- 新規呼出し用 ID と復帰・保護復元用 ID の欄分離 (§5.5): 現行 `ddea26f` では `stack_call_record::object` (`ddea thread.hpp:164`)・`thread::base_object` (`:263`)・非 `IN_PLACE` の `current_call_object` / `caller_object` / `identity[].previous_caller_object` (`:110-111,128`、`ddea dispatch.cpp:383-388,403-411`) が両用途で共用されている。`sizeof(stack_call_record) == 32` (`ddea thread.hpp:172-173`) と RP2350 の thread stride 480 B (`ddea thread.hpp:115-118,134-138`) の制約のもとで、これらを別欄へ分ける具体レイアウト (例: `prev_native_route` の幅詰めや未使用の `call_top` の活用) と API 4・`GET_CALLER_OBJECT` 等が参照する欄の確定。
- 番兵 ID と空記述子表の配置 (§5.5): 現行 `m_descriptors[OBJECT_COUNT][16]` (`ddea kernel_object.hpp:892`) と `caller_id >= OBJECT_COUNT` 検査 (`ddea native_call.hpp:643`) に対し、(a) `m_descriptors[OBJECT_COUNT + 1][16]` へ常時全枠 `EMPTY` の 1 行を追加する (`ddea chips/esp32_c6/test_trap_static.py:391` 更新要)、(b) `0 .. OBJECT_COUNT - 1` の 1 枠 (例: `KERNEL_OBJECT_ID = 0` の記述子作成を禁止して常時空にする) を番兵用に予約する、(c) `NO_OBJECT` (`= OBJECT_COUNT`) を番兵 ID として既存の `owner >= OBJECT_COUNT` 検査で `BAD_DESCRIPTOR` へ落とす、のいずれを採るか。
- 定数時間の塊の実装方式と粒度 (§8): 受信ハンドラを (a) 走査カーソル + 自 IRQ 再保留、(b) 最内 1 段の $O(1)$ 書換え + thread 文脈委譲のどちらで実装するか、1 塊の粒度 $K$ を決める。移動・状態変更時の未設置書換えの所有権引継ぎ規約を確定する。
- 取消し完了と分離した資源回収 (オブジェクト行・世代・コード・stack・窓 backing) の一貫走査手順 (`base_object`、外側の台帳段、中断中・移動中スレッド、保存済み handler / 復帰先、API 4 等の新規参照閉鎖。番兵書換えと新記述子公開の完了だけを理由に、旧 activation が復帰時に参照する行・窓・資源を再利用しない。確定までは取消し完了を理由に再利用しない。§9)。
- EXIT・PendSV の `return_region` seqlock (当面維持) を将来削る場合に、固定プール内の不変な窓を 1 語参照で一括公開し旧版回収まで全読者を覆う別設計を入れるかどうか。
- F の段階導入方針: 既存の `s_programmed_region` shadow を保ったまま記述子の前計算だけ先に入れるか、region 3〜5 対象の `window_token` (動的 stack region 2 と DSB は独立) まで同時に入れるか。
- 新規作成 (`EMPTY → VALID` の fresh slot) の公開方式: 作成ごとの doorbell 猶予期間 (または複数件の一括公開) で読者 `state` を relaxed に保つか、fresh slot を release 公開 + 読者 `state` acquire (`lda`) にして作成時の他コア往復を省くか。
- 記述子の大きさ (現行 36 B − 削除 12 B + 追加窓・token 20 B + 逆リンク・`state`・`method_index` 8〜16 B = 約 52〜60 bytes の推定、§5.1) × `OBJECT_COUNT` (番兵行を足す場合は `OBJECT_COUNT + 1`) × 16 が SRAM に収まるかどうか。
- doorbell 応答遅延の実測値、有限待ちの束縛条件 (`PRIMASK`/`BASEPRI` マスク区間・高優先 IRQ・flash lockout・未起動/停止/WFI コア)、および応答不能時の失敗扱い (エラー返却か panic か)。
- 削減試算は `cf05747` の静的分類の流用であり、`ddea26f` (S11) 系 ELF での同一区間への区分別再帰属・再トレースが未実施であること。

== 参考資料

- Bernard Blackham, *Towards Verified Microkernels for Real-Time Mixed-Criticality Systems*, PhD thesis, UNSW, 2013. #link("https://trustworthy.systems/publications/nicta_full_text/7634.pdf")[PDF] (§8.4 p.159、§8.6 p.166)。
- Anna Lyons, Kent McLeod, Hesham Almatary, Gernot Heiser, *Scheduling-Context Capabilities: A Principled, Light-Weight Operating-System Mechanism for Managing Time*, EuroSys 2018. #link("https://trustworthy.systems/publications/full_text/Lyons_MAH_18.pdf")[PDF] (Table 2)。
- seL4 source: #link("https://github.com/seL4/seL4/blob/master/src/fastpath/fastpath.c")[fastpath.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/cnode.c")[cnode.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/objecttype.c")[objecttype.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/endpoint.c")[endpoint.c]。
- 証拠: `/Users/ishigakiyua/github/Shizuku/.evidence-inline-cnt/` の `carbon-svc-cuts-report.md`、`carbon-progress.log`、`insn-classify-cf05747.md`、`insn-classify.py`、`carbon-CutB-cf05747-loop.elf`、`carbon-CutB-cf05747-trace-uu-{4,33}.raw`。
- 行別差分: `docs/design/descriptor_eager_revoke_lines.tsv` (cf05747、U→U、API 4 と API 33 の命令数が異なる行)。

== 改訂履歴

2026-12-14 照合 2 回目を受けた修正:
- §9.1 の巻き戻し・C6・試験計画で、呼び手の貸与窓は復帰時点の `return_region` を適用し、取消し・縮小後の grant を復活させず、特権と PSP/PSPLIM (C6 は SP) は台帳保存値、他の保護窓も保存値とする (§9.1、§12)。
- 入れ子外側が停止対象の場合、次の doorbell 静止点で実行文脈・残段を再同定し、例外フレームまたは内側記録の `ret_pc` 等を書き換える条件を規定。ACK と予約・実巻き戻し完了を区別し、EXIT/再開フックを設けない (§5.5、§8、§9.1)。直接 CALL/EXIT の停止検査を増やさず、設計条件として直接経路の命令増分を生じさせず、巻き戻し費用を低頻度の管理側へ置いた (§10)。
- `OBJECT_REPLACE` 成功条件を番兵書換えと全コア・全スレッドの巻き戻し完了後の同一 ID 新記述子公開とし、ACK・予約・完了を区別。取消し済み旧表の `REVOKED` と未割当て/番兵表の `EMPTY` を区別した (§5.2、§5.3、§5.5、§6、§12)。
- handler 付替え時は同じ逆リンクで記述子の中身を無条件更新し、通常オブジェクトの SVC handler 登録のみ `b7fa4e8` 契約により不可逆失効とした。`GRANT_REGION` / `EXPORT_METHOD` の追従条件から handler 更新を独立させた。決定 b 直後の整合段落に C6 への後続決定を記録 (§2、§5.4)。
- §8 の「走行中呼出しは完走」を取消し単独に限定し、削除・差替えを §9.1 の強制停止へ接続 (§8、§9.1、§12)。
- `ddea26f:internal_headers/shizuku/native_call.hpp:470-477` を確認し、`MAX_DEPTH=32` を深さ上限とする記述を訂正。深さは stack サイズで決まり、試験上限も stack で決まる最大段数とした (§8、§12)。
- §11 の「差の内訳 (推定)」を復元し、`キャッシュ構成も異なる` は根拠が未確認のため削除した (§11)。
- 改訂履歴の CALL 時 `owner_generation` 照合維持は後の決定で撤回したと注記し、走行中完走の記録に取消し単独・削除差替え強制停止の後続決定を注記 (改訂履歴)。
- 旧表の割当て済み記述子は `REVOKED` / `STALE_DESCRIPTOR`、番兵 ID の空表・未割当ては `EMPTY` / `BAD_DESCRIPTOR` とし、取消し済み旧表の `VALID` 0 件を空表と区別した (§5.1、§5.3、§5.5、§6、§12)。

2026-12-14 (ユーザー決定: 削除・差替え時の強制停止):
- 取消し単独での完走 (決定 c) と、削除・差替えでの強制巻き戻しを規定し、番兵 ID による入場閉鎖・doorbell の静止点・回収条件を接続した (§1、§2、§5.3、§5.5、§6、§8、§9、§9.1)。
- 停止済み状態の復活防止、割込み停止の塊分割、進捗の観測、単一コア C6 の直接処理と、停止・復元・割込み上限の試験を追記した (§9.1、§12、§13)。

2026-12-14 (Astra レビュー `766b28d1` 反映、`ddea26f` 実コード照合済み):
- 指摘 1 (index 再利用): 「同じ持ち主に認可済みだから再利用可、cookie 不要」を撤回し、同一 owner 世代内の slot 非再利用 (`ddea source/kernel_object/handler.cpp:726-740`) は維持する。CALL 時の `owner_generation` 照合 (`ddea internal_headers/shizuku/native_call.hpp:639-666`) を当面維持し、照合を外す条件を未決事項へ移動 (§1、§4、§5.5、§6、§13) (後の決定 2026-12-14 で撤回、§5.5)。
- 指摘 2 (取消し完了と資源回収の分離): EXIT が `privileged_of` と `return_region` を現在の行から引き直す点 (`ddea native_call.hpp:269-286,318-345`) と中断復帰が復帰時点の grant を優先する点 (`ddea armv8m_resume.hpp:9-14,40-55`) を明記し、回収方法確定まで取消し完了だけで資源を再利用しないと規定 (§1、§9、§13)。
- 指摘 3 (doorbell 静止点と `return_region`): doorbell IRQ 優先度を「SVC 外」から「旧版を読む全区間 (PendSV 復帰経路を含む) に割り込まない優先度 (`kPriorityLowest`)」へ再定義し、EXIT・PendSV の `return_region` seqlock (`ddea kernel_object.hpp:474-499`) を維持 (§1、§6、§8、§13)。
- 指摘 4 (`window_token` と alias 書込み): `core.token` 一致条件を region 3・4・5 の全符号化値一致と定義し、初期化・全 writer・自コア無効化・32 bit wrap 手順を追加。動的 stack (region 2) と DSB を独立にし、region 3/4/5 の RNR 1 回 alias 統合を撤回 (§5.1、§6、§10、§13)。
- 指摘 5 (付替えと `method_index`): 変更を「不可逆に失効」「同じ認可対象への更新」「新規作成として再認可」に分け、`b7fa4e8` の SVC handler 登録による不可逆失効 (`ddea tests/native_route_test.cpp:246-276`) を維持し、`method_index` 保持を追加 (§5.1、§5.4)。
- 指摘 6 (メモリ順序と有限待ち): 「通常 (`volatile`) load で足りる」を撤回し明示的な `relaxed` atomic と規定、管理側同期の条件と fresh slot 公開の比較案を明記、有限待ちの束縛条件と応答不能時に未同期のまま成功させない規則を追加 (§1、§5.2、§7、§8、§13)。
- 指摘 7 (性能評価と seL4 比較): 448〜584 命令を `cf05747` 区分流用の未検証試算と明記し、D の `record->generation` 2 命令削減を不採用 (`ddea handler.cpp:654-658,706-715`)、F 上限から alias 統合・DSB/stack 独立分を控除、A9 seL4 勝敗結論を削除し 2026-10-29 決定 (Cortex-M+MPU / 定義明記の seL4 命令数、C6 は U54) と Blackham §8.4/§8.6 の条件差を追記 (§1、§3、§10、§11)。
- 細かな指摘 1〜4: `owner` 範囲検査維持 (§4、§6、§12)、`BAD_DESCRIPTOR` / `STALE_DESCRIPTOR` 区別維持または ABI 変更明記 (§4、§5.1、§12)、`record->generation` 消費者特定による D 維持 (§10)、付替え試験への旧呼出し完走追加と 8 region 比較の項目明記 (§12)。

2026-12-14 意味照合を受けた修正:
- §8 の flash lockout から出所のない「数十 ms/セクタ」を削除し、両コアを lockout victim として登録している事実 (`ddea boards/rp2350_pico2/board.cpp:81-105`) のみに限定。
- §5.1・§13 の記述子サイズ「約 56〜64 bytes (推定)」に、現行 36 bytes からの削除 (−8 B) と追加欄 (+20 B および +8〜16 B) の内訳を追記。
- §4 の `native_call.hpp:641` 置換後の命令数を、§10 の計算前提に合わせて「約 2〜3 命令」から「約 2 命令」に統一。
- §11 の「Shizuku の Unicorn 実測 (697 命令)」を「Unicorn のトレース値 (697 命令。シミュレーションの命令数)」に修正。
- §10 F の上限 54 に含まれる EXIT 側の −26 (`s_object_windows[caller]` の `DATA`/`MMIO`) が ddea S6 (`f4f8948`、区分 A の `GRANT` 窓 `return_region` 融合) と重複しないことを確認し注記を追加。
- §6 の「32 bit token カウンタ」と wrap 手順を「設計上の選択 (案)」と明示。

2026-12-14 (ユーザー決定: CALL 時 owner 世代照合を置かず、旧 owner activation の番兵 ID 書換えで塞ぐ方針を反映):
- `OBJECT_REPLACE` / 持ち主取消しに対し、CALL 時の `owner_generation` 照合を置かず、(1) 旧 owner の記述子をすべて取り消して表を空にする (後の改訂で、旧表は `REVOKED` のまま `EMPTY` に戻さない形に改めた。本文 §5.5 参照) → (2) doorbell 受信ハンドラで相手コア走行中の旧 activation の新規呼出し用 ID を番兵 ID へ書き換える (復帰情報は書き換えず走行中呼出しは完走。ただし後の決定 (B, 2026-12-14) で完走は取消し単独に限り、削除・差替えは §9.1 の強制停止) → (3) 管理側走査で非走行の旧 activation (中断中・移動中 thread、入れ子外側段) を同じく書き換える → (4) 完了まで同一数値 ID での新 owner 記述子公開を抑止する (単一コア C6 は管理メソッドが直接実行)、の 4 段階で塞ぐ方針と分割しても穴ができない論証を規定 (§1、§2、§4、§5.3、§5.5、§6、§8)。同一持ち主世代内の slot 非再利用 (`ddea handler.cpp:726-740`) は維持。
- `ddea26f` 実コード確認結果を追記: 現行の `stack_call_record::object` (`thread.hpp:164`)・`thread::base_object` (`:263`)・非 `IN_PLACE` の `current_call_object` 等は `identity_object()` (`:288-293`) と EXIT・`armv8m_prepare_resume`・C6 復帰の特権/窓復元 (`native_call.hpp:266-351`、`armv8m_resume.hpp:40-56`、`chips/esp32_c6/trap.cpp:528-541`) で共用されており欄の分離が必要である事実、および現行 `m_descriptors[OBJECT_COUNT][16]` (`kernel_object.hpp:892`) に番兵専用行が無い事実と配置選択肢を明記 (§5.5、§6、§9、§13)。
- 受信ハンドラと管理側走査を段数・thread 数に依存しない定数時間の塊 ($T_"mask,max" = C_"fix" + K dot C_"unit"$) に分け塊間で割込みを開ける分割方法 (自己再保留 / thread 文脈委譲)・単一コア C6 の扱い・上限見積り式を §8 に追記。
- §5.1・§13 の記述子サイズ推定 (`owner_generation` 削除の −12 B 反映で約 52〜60 B)、§10 の削減推定 (`owner_generation` 5 命令を「消える」側へ戻し A = 43〜47、計 85〜117、ddea26f 基準で約 580〜612 命令、P→P/U→P 向け A+C = 57〜63)、§12 の試験計画 (番兵書換え後の `BAD_DESCRIPTOR`・塊途中閉鎖・完走・割込み停止上限計測)、§13 の未決事項を更新。
