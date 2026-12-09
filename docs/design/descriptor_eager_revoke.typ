#set text(lang: "ja")
#set heading(numbering: "1.")

= 記述子の即時取消しと前計算入場 (設計メモ)

状態: 設計案。コード変更・試験なし。2026-12-09、branch `exp/ipc-svc-structural-cuts-20261209`、HEAD `ddea26f75a75fb9edcadf49a139f9f541261520c`。
命令の仕分けは `cf05747` の ELF とトレースによる (ddea26f の ELF での再トレースは未実施)。
本文では *実測*、*静的分類* (トレースの DWARF 行への仕分け)、*推定* を区別して書く。
ソース行は特記なき限り `git show cf05747:<path>` の行番号である。ddea26f の行番号を書くときは「ddea」と添える。

== 結論

- 記述子 (= capability) の取消しは即時に行う。取消しは kernel object へのメソッド呼出しとして実装し、オブジェクトから記述子への逆リンクを辿って有効 bit を落とす。svc ハンドラは定数時間のまま変えない。
- 取消しが即時なので、記述子の作成時に呼び先の入口 (メソッド表の解決結果) と MPU 窓値 (RBAR/RLAR) を解決して記述子に持たせる。呼出し時は有効 bit を見て、前計算した値で入場するだけにする。seqlock、持ち主の世代照合、呼び先の版照合は API 33 の経路から消える。
- 多コアでは RCU 型の猶予期間を取消し側に寄せる。取消し側は SIO DOORBELL で他コアを叩き、応答を待つ。呼出し側の `valid` は *通常の load で足りる* (§7 で論証)。
- 削減の推定 (cf05747 の U→U API 33 = 729 命令が出発点。§10): A 世代・seqlock で 43〜85、C で 14〜16、D で 0〜2、F MPU・窓で 56〜152 命令が消える。合計 113〜255 命令。ddea26f の 697 命令から見た目標は *448〜584 命令*。現 CPI ≈ 1.81 で換算すると *約 810〜1056 cycles* (現 1260.5) になる。換算値であり、実測ではない。
- seL4 (Cortex-A9、base の Call + ReplyRecv = 601 cycles) と比べると、この設計だけでは cycles で届かない見込みである (推定。§11)。

== 決定事項 (ユーザー決定。未決に戻さない)

+ *即時取消し*。記述子の取消しは即時である。オブジェクトから記述子への逆リンクを辿って無効化する。取消しは kernel object へのメソッド呼出しとして実装する。オブジェクト側の文脈で走り、割込み可である。svc ハンドラは定数時間で終わる。
+ *多コアは RCU 型*。猶予期間は取消し側に寄せる。SIO DOORBELL で他コアを叩き、応答を待つ。doorbell IRQ は SVC より低い優先度にする。応答は「相手コアが svc 経路の外にいる」ことの証明である。待ちは割込み可の文脈で行うので、同時に取り消しても相互待ちにならない。単一コア (C6) は印を付けるだけでよい。
+ *意味*。取消しメソッドが完了して戻った後に記述子が通れば、それはバグである。取消し中に始まった呼出しは有効であり、完走してよい。`exit_method` での世代の再検証はしない。入れ子は「開始時点」で判定する。メモリの解放・付替えは、走行中の呼出しが抜けるまで待つ。認可とメモリ再利用は別の話として扱う。
+ *前計算*。記述子の作成時に、呼び先の入口 (メソッド表の解決結果) と MPU 窓値 (RBAR/RLAR) を解決して記述子に持たせる。呼出し時は有効 bit を見て飛ぶだけにする。handler を付け替えたときは、同じ逆リンクで記述子の中身を更新する。
+ *API の位置付け*。API 33 が本命の高速経路である。API 4 はオブジェクトの存在確認の分だけ重くてよい。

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

U→U の CPI は 1260.5 / 697 ≈ 1.81 (API 33)、1292.6 / 724 ≈ 1.79 (API 4) である。以下の cycles の換算はこの値による。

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

`descriptor_eager_revoke_lines.tsv` は U→U で API 4 / API 33 の命令数が異なる行の全件である。その中で API 33 だけが実行する検証処理は次のとおり。新設計ではすべて消える。

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [file:line (cf05747)], [U→U API 33 命令], [処理], [新設計],
  [`native_call.hpp:624-625`、`thread.hpp:268,290` (A)], [3 + 4], [呼び手の `identity_object` と `identity_generation` を読む], [世代 (625、2 命令) は不要。持ち主の表を引く `identity_object` は残す],
  [`native_call.hpp:628` (A)], [2], [index・呼び手 ID の範囲検査], [index の範囲検査だけ残す],
  [`kernel_object.hpp:371,375,376,385` (C)], [13], [`snapshot_descriptor` の seq 読み・奇数判定・属性の分解], [消える。番地計算 (約 3 命令) は残る],
  [`sequence_snapshot.hpp:15` ← `kernel_object.hpp:377-388` (A)], [41], [記述子 12 欄を relaxed で読み、stack 上の snapshot へ写す], [消える。入場に要る欄を記述子から直接読む (推定 6〜10 命令)],
  [`sequence_snapshot.hpp:25,32` ← `kernel_object.hpp:375,389`、`atomic_base.h:144` (A)], [1 + 2 + 1], [seq の acquire 読み、閉じの再読、acquire fence], [消える],
  [`native_call.hpp:641` (A)], [3], [`callee == DESCRIPTOR_NONE` 判定], [有効 bit の判定 (約 2 命令) に置換],
  [`native_call.hpp:645` (A)], [3], [持ち主の世代照合 (`owner_generation`)], [消える。持ち主の差替え・破棄は逆リンクで記述子を取り消す],
  [`native_call.hpp:649-650` (A)、`kernel_object.hpp:231,449` (C)], [2 + 4], [呼び先の版 (`object_version`) の acquire 読みと照合], [消える。呼び先の差替え・破棄は逆リンクで取り消す],
)

逆に API 4 だけが実行するのは、メソッド表の引きと認可である (`native_call.hpp:171,563,572`、`kernel_object.hpp:625-687`、計 −38 命令。TSV 参照)。API 33 はこれを cf05747 時点で既に作成時 (`kernel_object.hpp:408` `publish_descriptor`) へ移している。API 4 は決定 e によりこのまま残す。

G の API 33 専用行 (`armv8m_svc.hpp:168,201,249,271-273`) は cf05747 で API 33 が lean 経路でなかった分である。ddea26f の a8386e5 で大半が解消済みなので、ここでは数えない。E の `armv8m.hpp:447` (3 命令、`r0 = r2` の引数ずらし) は ABI の一部なので残す。

== 記述子の中身と作成・更新・取消し

=== 記述子の欄 (案)

#table(
  columns: (auto, auto, auto),
  align: left,
  [欄], [内容], [用途],
  [`valid`], [有効 bit (語の単一コピー原子性がある幅)], [呼出し時に 1 回だけ読む],
  [`target_entry`], [呼び先の入口 PC (作成時にメソッド表から解決)], [入場],
  [`callee`、`kind`、`parent_handler_object`、属性], [詰めた 1 語。属性は特権、native route、MPU 不要 (特権 callee)], [台帳の記録、`set_priv`],
  [`parent_handler_entry`、`instance_generation`], [台帳の記録に写す値 (S3 再挑戦の報告どおり入場時の記録が要る)], [台帳],
  [`grant_rbar/rlar`、`data_rbar/rlar`、`mmio_rbar/rlar`], [呼び先の MPU 窓値。作成時に `grant_window_entry` と `s_object_windows[callee]` から計算済み], [入場時に MPU へ書く],
  [`window_token`], [窓値の組の識別子 (コアごとの「今書いてある組」との一致判定に使う)], [同じ組なら MPU 書込みを省く],
  [`target_next/prev`、`owner` の逆リンク], [固定プール内の index (16 bit)], [取消し・付替え],
)

cf05747 の `method_descriptor_entry` は 36 bytes である (ddea `kernel_object.hpp:321-338` 付近)。案の欄を足すと約 52〜56 bytes になる (推定)。静的配列 `OBJECT_COUNT × 16 × 約 56` bytes。上限 16/持ち主 は現行の `object_api.hpp:177-179` に従う。

=== 作成

作成は kernel object のメソッドである。認可は現行どおり作成時に行う。self、親、直接作った子、kernel role は任意 (`object_api.hpp:147-152`)。native call 拒否 (`ROW_FLAG_NATIVE_CALL_DENIED`) の判定も作成時に済ませる。入口と窓値を解決して欄を書く。逆リンクにつないでから、猶予期間 (§8) を 1 回取り、最後に `valid = 1` を書く。

=== 取消し

取消しは kernel object のメソッドである。対象オブジェクトの逆リンクを辿り、各記述子の `valid = 0` を書く。その後で猶予期間を 1 回取る。メソッドから戻った時点で、どのコアの以後の svc もこの記述子を通さない。これは決定 c の境界そのものである。持ち主の差替え・破棄では持ち主側の全記述子を、呼び先の差替え・破棄では呼び先側の全記述子を同じ手順で取り消す。

=== 付替え (handler・窓の更新)

`valid = 0`、猶予期間、中身の書換え、猶予期間、`valid = 1` の順に行う。中身を書き換えるときには、旧値を読み得る svc はもう残っていない。新値の公開にも猶予期間を挟むので、呼出し側に acquire は要らない (§7)。付替え中に始まった呼出しは `STALE_DESCRIPTOR` を受ける。

=== index の再利用

持ち主の寿命の中で slot を再利用しても安全上の問題はない。古い index が新しい記述子を指したとしても、両方とも同じ持ち主に対して作成時に認可済みだからである。誤用は持ち主自身の誤りであり、権限の越境にはならない。したがって ABI に cookie は加えない。

== 呼出し・復帰経路

```text
CALL (API 33)                       // svc 内、定数時間、再試行なし
  owner = identity_object()           // 持ち主の表を引くため (残す)
  if index >= CAPACITY: BAD_DESCRIPTOR
  d = &descriptors[owner][index]
  if d.valid == 0: STALE_DESCRIPTOR   // 通常の load
  stack room check (call_record_room_at)          // 残す
  push ledger record (object/handler/kind/generation)  // 残す
  set_priv(d.privileged); callee entry = d.target_entry
  if !d.privileged and core.token != d.window_token:
      MPU <- d.data/mmio/grant (RNR 1 回 + RBAR/RLAR と alias)
      core.token = d.window_token; DSB
  move r2 -> r0 (ABI)

EXIT (API 2)                        // 世代の再検証なし (決定 c)
  ledger depth / chain check (B, D)   // 残す
  restore caller privilege, frame, PSP
  caller window: 呼び手行の前計算窓を直接読む (seqlock なし)
  if core.token != caller token: MPU <- caller window; DSB
```

入れ子は開始時点で判定する。開始済みの段の EXIT は、取消し後であっても台帳どおりに戻る。

== メモリ順序: 呼出し側の `valid` に acquire は要るか

結論: *要らない*。通常の (relaxed / volatile の) load で足りる。条件は 3 つある。(1) `valid` の 0→1 (公開) と 1→0 (取消し)、中身の書換えのすべてで、書き手が猶予期間を取る。(2) doorbell 受信側が acquire (または DMB) を実行する。(3) `valid` が単一コピー原子的に読める幅 (byte または整列した語) である。

論証 (Armv8-M。RP2350 の Cortex-M33 を 2 コア):

+ Armv8-M の Normal メモリは弱い順序であり、アーキテクチャ上は同じコアの 2 つの load の観測順も保証されない。Cortex-M33 は実装上 in-order だが、論証はアーキテクチャのモデルで行う。例外の入口と出口は context synchronization event だが、DMB ではない。したがって「SVC 入口が barrier になる」とは主張しない。
+ *取消し (1→0)*。書き手 A は `valid = 0` を store し、DMB を打ってから SIO DOORBELL (Device メモリ) へ store する。受信 B の doorbell IRQ ハンドラは、doorbell を消した後に要求の seq を acquire で読み、応答を release で書く。A が応答を acquire で読めば、A の取消しメソッドの完了は B のハンドラ実行の後に順序付く。B の以後の svc はプログラム順でハンドラの acquire より後にある。acquire は同じ PE の以後のすべての load を順序付けるので、B の svc の `valid` の load は通常の load でも 0 を観測する。これは決定 c の「取消し完了後に通ればバグ」を満たす。
+ *SVC 実行中に叩かれた場合*。doorbell IRQ の優先度は SVC より低いので、B の svc が終わるまでハンドラは走らない (保留されて tail-chain する)。その svc は取消し完了前に始まった呼出しなので、完走してよい (決定 c)。
+ *公開・書換え (0→1)*。acquire が要るとすれば、B が新しい `valid = 1` を観測しつつ古い中身を先に読む場合である。本案では、書き手は中身を書く → DMB → 猶予期間 (doorbell と応答) → `valid = 1` の順に書く。B は応答時点で svc 外にいて、ハンドラの acquire で中身の新値と順序付けられている。その後の B の svc は、`valid` を 0 と読めば `STALE` を返す。1 と読めば、その 1 は猶予期間の後に書かれた値である。中身の load はプログラム順でハンドラの acquire より後にあるので新値を観測する。load 同士の順序 (valid → 中身) には依存しない。
+ *同じコア*。A 自身の svc はプログラム順なので問題ない。取消しはスレッド文脈の kobj メソッドであり、同じコアの SVC より高い優先度の IRQ からは呼ばない (呼ぶことを禁止する) ので、自コアの svc の途中に割り込んで書き換えることはない。
+ *単一コア (C6)*。猶予期間は不要で、印を付けるだけでよい。必要なのは書き手側のコンパイラ順序 (`__atomic_signal_fence` 相当、または volatile の store) だけである。

したがって acquire の費用は svc 経路から管理経路 (doorbell ハンドラと取消し側) へ移る。cf05747 で svc 経路にあった acquire は、`sequence_snapshot.hpp:25` (lda)、`atomic_base.h:144` (fence)、`kernel_object.hpp:231` (版の lda)、`armv8m.hpp:988-989` (窓 seq の acquire / seq_cst) である。これらは記述子経路から消える。

== 多コア: doorbell の手順と同時取消し

+ 要求側 A: 共有の変更 (`valid` や中身) を書く → `req_seq[A]++` を release で書く → DMB → SIO DOORBELL `OUT_SET` で B を叩く。
+ B の doorbell IRQ (SVC より低い優先度): `IN_CLR` で消す → `req_seq[A]` を acquire で読む → コアの MPU token キャッシュを無効化する → `ack_seq[B] = 読んだ値` を release で書く。ロックは取らない。
+ A は `ack_seq[B] >= 自分の seq` (wrap を考慮した比較) になるまで、割込み可のまま待つ。seq は単調増加なので、複数の要求は 1 回の応答にまとめてよい。1 件だけの mailbox で直列化する必要はない。
+ *同時取消し*。A と B が同時に取消しを待っていても、互いの doorbell IRQ は待ちに割り込んで応答するので、相互待ちにならない。記述子表と逆リンクを書く管理側同士の排他には、既存の表の錠を使う。この錠の取得中・保持中も doorbell IRQ を止めないことを条件とする。錠を保持したまま応答を待ってもデッドロックしない。
+ *待ち時間の上限*。svc は定数時間であり、SVC から thread へ戻る出口で保留中の IRQ が tail-chain する。したがって応答の遅れは高々 svc 1 回分と、より高い優先度の IRQ の分である (推定。実測は §12)。

== メモリの解放・付替えと取消しの分離

取消しは「以後の入場を閉じる」だけである。走行中の呼出しの窓・コード・stack は、その呼出しが抜けるまで解放しない (決定 c)。解放の可否判定は取消しとは別の管理処理で行い、svc 経路に参照カウントは足さない。案は 2 つある。両コアの台帳と中断中スレッドの記録を管理側で走査する案と、作成した窓ごとに入場数を持つ案である。後者は svc に atomics が増えるので不採用候補とする。窓を狭める変更も、走行中の呼出しには効かない。即時に効かせる必要があれば、強制中断を含む別設計になる。

== 削減の推定

出発点は cf05747 の U→U API 33 = 729 命令 (静的分類)。行は `insn-classify.py` で全行を再分類して得た (出力はスクラッチのみ。原資料には書いていない)。

#table(
  columns: (auto, auto, auto, auto),
  align: left,
  [区分 (729 中)], [消える (推定)], [消えるもの (file:line、cf05747)], [残すもの と理由],
  [A 108], [43〜85],
  [記述子の seqlock と写し: `sequence_snapshot.hpp:15` 中 41 (← `kernel_object.hpp:377-388`)、`:25` 1、`:32` 2、`atomic_base.h:144` 1。持ち主・呼び先の世代: `native_call.hpp:625` 2、`:641` 1、`:645` 3、`:650` 2。上限側は出口の `return_region` の seqlock も含める: `sequence_snapshot.hpp:15` 中 20 と `:32` 2 (← `kernel_object.hpp:479-482`)、`:25` 2、`kernel_object.hpp:474-483` 18、fence 2 (計 44。窓欄の直接 load 約 6 を残して −38)。内訳は下限 = 45 − 直接 load 10 + 世代 8 = 43、上限 = 45 − 6 + 8 + 38 = 85],
  [記述子欄の直接 load 6〜10 (入場に要る値)。`identity_object` (`thread.hpp:268,290`) 4 と index 検査 (`native_call.hpp:628`) 2。下限側では `return_region` を残す。呼び手行の窓欄の書き手すべてに猶予期間を課すまで、seqlock を外す根拠がないからである (§13)。ddea の S6 で `return_region` の約 6 命令が既に削れているので、上限から 6 を引いて目標を出す],
  [B 13], [0],
  [—],
  [`native_call.hpp:307,315,349-352` は台帳の連鎖・復帰先・`native_route` の復元であり、世代の検査ではない。決定 c で「exit で世代を再検証しない」ことは cf05747 で既に成り立っている],
  [C 57], [14〜16],
  [版の acquire: `kernel_object.hpp:231` 2、`:449` 2。`snapshot_descriptor` の制御: `:371,375,376,385` 13 のうち 10。`set_priv` 用の特権 bit の取出し (`native_call.hpp:494` 7 のうち 0〜2)],
  [cf05747 の API 33 の C にはメソッド表引きも認可も既に無い (§4)。残りは認可ではない: `armv8m.hpp:136,142,143` 11 (例外フレーム長と戻り SP)、`:470-491` 16 (caller stack の余地検査。SP に依存するので前計算できない)、`native_call.hpp:456,462` 3、`:494` 5〜7 (CONTROL)、`kernel_object.hpp:404` 5 (EXIT で呼び手の特権を表から引く)],
  [D 70], [0〜2],
  [`native_call.hpp:488` (`record->generation`、2)。消費者が API 33 の持ち主照合だけと確かめられた場合に限る],
  [台帳の push/pop・連鎖検査 (`native_call.hpp:69-96,253-279,483-490`)。unwind と識別に必須],
  [E 125], [0],
  [—],
  [`armv8m_ctx.S:198-251` 24、`armv8m_resume.hpp`、`armv8m_svc.hpp:70,75`、`armv8m.hpp:437-458,552,560,645,646,1003`、`kernel.hpp:344`。PSP/PSPLIM/CONTROL と例外フレームは記述子の設計と無関係。`armv8m.hpp:447` は ABI],
  [F 215], [56〜152],
  [下限: 窓の seqlock snapshot を直接 load に置換する。`armv8m.hpp:989` 32 と `object_window.hpp:12-37` 32 の計 64 を約 12 にし、`grant_window_entry` の計算 `armv8m.hpp:731` 4 を前計算にする (−56)。上限: 加えて、region ごとの shadow 比較 `:719,720,724` 50 と `:928` 22、shadow 更新 `:950-952` 20 を、コアごとの token 1 語の比較・更新 (両方向で約 14) に置換する。MPU 書込みは RNR 1 回と RBAR/RLAR alias にまとめる (`:930,935,939` 24 → 約 14)。DSB の dirty 管理 `:957-959` 14 → 約 6],
  [例外フレームの組立て `armv8m.hpp:136,532-539,896,906,907` 19 (分類上 F だが窓ではない)。MPU レジスタへの実書込み (U→U で 4 region) と DSB。U 隔離の 8 region 構成は変えない。P→P は特権 callee の印で MPU に触れず、`mpu_writes = 0` を保つ],
  [G 137], [0],
  [—],
  [API 33 専用の G は ddea で解消済み (§4)。残りは SVC 入口・番号の switch・return stub・計測ループ],
  [H 4], [0], [—], [`armv8m.hpp:984,991` (`ensure_object_window` の呼出し枠)。F の上限側で一部消える可能性があるが、数えない],
  [計 729], [113〜255], [], [cf05747 基準の残り 474〜616],
)

ddea26f 基準の目標 (推定):

- 下限側 (削減が小さい場合): 697 − 113 = *584 命令*。CPI 1.81 で換算すると約 *1056 cycles* (現 1260.5、−204)。
- 上限側 (削減が大きい場合): 697 − (255 − 6) = *448 命令*。換算で約 *810 cycles* (−451)。6 は ddea で既に削れた `return_region` の重複分である。
- cycles は命令数 × 現 CPI の換算にすぎない。消える命令には DMB、LDA、seq_cst の load、MPU レジスタ書込みが多く、平均より CPI が高いと見込む。そのため実際の削減はこの換算以上になり得る。逆に、追加する直接 load と token 比較のメモリ待ちは未測定である。
- P→P と U→P は、A と C の削減分 (57〜101 のうち P→P のトレースに現れる分) が効く。F の削減は P→P ではほぼ効かない (F 66 のうち窓の seqlock の経路を通らない)。P→P の目標は ddea の再トレースで出す。

== seL4 との比較

事実 (出典を確認済み):

- Blackham の博士論文 (2013) §8.4 (印刷 p.159、PDF p.179) は、ARM1136 の seL4 の Call と ReplyWait の fastpath が「total around 120–130 instructions each」と述べる。§8.6 (印刷 p.166、PDF p.186) は「approximately 120 unique instructions executed by a one-way IPC」と述べる。いずれも片道あたりの命令数 (後者は unique) である。
- Lyons, McLeod, Almatary, Heiser, *Scheduling-Context Capabilities* (EuroSys 2018) の Table 2 は、ARM (i.MX6、Cortex-A9) で call が base 288 / MCS 350 cycles、replyRecv が base 313 / MCS 339 cycles とする。往復 (call + replyRecv) は base 601 / MCS 689 cycles になる。
- seL4 の fastpath の C 実体は `src/fastpath/fastpath.c` の `fastpath_call` と `fastpath_reply_recv` である。revoke は `src/object/cnode.c` の `cteRevoke` が `isMDBParentOf` で派生 cap を辿る反復処理である。endpoint の最後の cap の finalise は `src/object/objecttype.c` の `finaliseCap` から `src/object/endpoint.c` の `cancelAllIPC` を呼ぶ。行番号は版で動くので、ここでは挙げない (草稿の行番号つきリンクは未確認のため削除した)。

推定:

- 命令数: seL4 の往復は約 240〜260 命令 (片道 120〜130 × 2。静的な総数からの粗い値)。本案の目標 448〜584 命令はその約 1.7〜2.4 倍である。
- cycles: 本案の換算 810〜1056 cycles は、seL4 base の 601 にも MCS の 689 にも届かない。この設計だけでは *cycles で勝てる見込みは低い*。
- 差の内訳 (推定): 本案は U→U で 4 region の MPU を書き換え、DSB を打つ。stack 窓の開閉と、caller stack 上の台帳の連鎖検査もある (E 125、D 70)。seL4 の A9 は ASID の切替えだけで TLB を flush しない。CPU (Cortex-M33 対 Cortex-A9) も保護の単位も異なるので、同じ物差しではない。次に削る候補は E (`armv8m_ctx.S` 24 と `armv8m_resume.hpp`) と、U→U で書く region の数である。

== 試験計画 (未実施)

各試験は状態だけでなく、戻り値と副作用を assert する。host と実機は別に記録する。

+ *作成時の認可*: self / 親 / 直接の子 / kernel role は成功し、兄弟や孫は拒否されることを確かめる。拒否時に記述子表と台帳が変わらないことも見る。`call_ladder.cpp:1433-1449` 等の互換試験は維持する。
+ *前計算の正しさ*: 作成直後の記述子の `target_entry` と窓値が、API 4 の経路で解決した値と一致することを assert する。
+ *即時取消し (単一コア)*: 取消しメソッドの完了後、API 33 が `STALE_DESCRIPTOR` を返し、入口の副作用が増えないことを確かめる。完了前に開始した呼出しは完走し、台帳が元の深さに戻ることも確かめる。
+ *即時取消し (2 コア)*: コア 1 が同じ index を連続して呼ぶ間に、コア 0 が取り消す。取消しメソッドの戻り以後に開始した呼出しが 1 件も通らないことを assert する。コア 1 の呼出しの開始時刻と、取消しの戻り時刻の記録で判定する。
+ *同時取消し*: 両コアが同時に別々の取消しを行っても両方が完了すること (相互待ちが起きないこと) と、応答の seq が単調であることを確かめる。
+ *付替え*: handler を付け替えている間に呼び出したとき、新旧の入口と窓が混ざらないことを確かめる。`STALE` を返すか新値で入場するかのどちらかになるはずである。
+ *入れ子と EXIT*: 子の中で親側の記述子を取り消しても、開始済みの段が台帳どおりに戻ることを確かめる。EXIT は世代を見ない。
+ *MPU*: P→P API 33 で `mpu_writes == 0` になること、U→U で RBAR/RLAR が C0 と同じ 8 region 構成になることを確かめる。doorbell の後で token キャッシュが無効化されることも見る。
+ *計測*: ddea 系の ELF で U→U・U→P・P→P を再トレースし、§10 の区分ごとの推定と照合する。実機 `per_rt` も取る。

== 未決事項

- `return_region` (呼び手行の窓欄) の書き手すべてに猶予期間を課すかどうか。課すなら A の上限側 (−44) が効く。課さないなら seqlock が残る。
- 解放の判定方式 (管理側の台帳走査か、それ以外か) と、中断中・移動中スレッドの扱い。
- F の token 方式が、P→P の `mpu_writes = 0` と U→P / P→U の全遷移で正しいかどうか。region 番号の並びが alias 書込みに合うかどうか。
- D の `record->generation` の消費者が、API 33 の持ち主照合以外にもあるかどうか。
- 記述子の大きさ (約 52〜56 bytes の推定) × `OBJECT_COUNT` × 16 が SRAM に収まるかどうか。
- doorbell の応答遅延の実測値 (高い優先度の IRQ が続く場合を含む)。
- 見積りは cf05747 の分類に基づく。ddea 系 ELF での再トレースが未実施である。

== 参考資料

- Bernard Blackham, *Towards Verified Microkernels for Real-Time Mixed-Criticality Systems*, PhD thesis, UNSW, 2013. #link("https://trustworthy.systems/publications/nicta_full_text/7634.pdf")[PDF] (§8.4 p.159、§8.6 p.166)。
- Anna Lyons, Kent McLeod, Hesham Almatary, Gernot Heiser, *Scheduling-Context Capabilities: A Principled, Light-Weight Operating-System Mechanism for Managing Time*, EuroSys 2018. #link("https://trustworthy.systems/publications/full_text/Lyons_MAH_18.pdf")[PDF] (Table 2)。
- seL4 source: #link("https://github.com/seL4/seL4/blob/master/src/fastpath/fastpath.c")[fastpath.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/cnode.c")[cnode.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/objecttype.c")[objecttype.c]、#link("https://github.com/seL4/seL4/blob/master/src/object/endpoint.c")[endpoint.c]。
- 証拠: `/Users/ishigakiyua/github/Shizuku/.evidence-inline-cnt/` の `carbon-svc-cuts-report.md`、`carbon-progress.log`、`insn-classify-cf05747.md`、`insn-classify.py`、`carbon-CutB-cf05747-loop.elf`、`carbon-CutB-cf05747-trace-uu-{4,33}.raw`。
- 行別差分: `docs/design/descriptor_eager_revoke_lines.tsv` (cf05747、U→U、API 4 と API 33 の命令数が異なる行)。
