# RP2350 P→P IPC 命令経路監査

[V3 設計に基づく安全性の再分類と ESP32-C6 の直接経路比較](rp2350-ipc-insn-audit-20261207-v3.md)

`33c6a74b0992ca8f89526e158f7c93c292d8a8df`、Pico 2、SRAM 配置、IPC フックなし。core 0、同一スレッド、両端特権、貸与窓なし、基本例外フレーム（FPCA=0）。子の本体は `u_cost_child_worker` の `adds r0, #1; bx lr`。引数 41 に対して `error=0, value=42`、各往復で CALL と EXIT が各 1 direct、generic 0。実機操作なし。

| 計数範囲 | API 4 深さ 0→1→0 | API 33 深さ 0→1→0 | API 4 深さ 1→2→1 | API 33 深さ 1→2→1 |
|---|---:|---:|---:|---:|
| 行きの SVC とディスパッチ | 14 | 14 | 14 | 14 |
| 行きの direct 本体から例外復帰 | 303 | 268 | 300 | 264 |
| call-entry、子本体、return stub（EXIT svc の直前まで） | 23 | 23 | 23 | 23 |
| EXIT の SVC とディスパッチ | 14 | 14 | 14 | 14 |
| EXIT の direct 本体から caller の例外復帰 | 219 | 219 | 243 | 243 |
| **合計** | **573** | **538** | **594** | **558** |

最初の `svc` から最後の EXC_RETURN を行う命令までを計数した。各 SVC の直前の ABI 準備と、最後に戻った caller が再開 PC で実行する命令は計数範囲の外。ハードウェアによるスタックへの退避・復元と例外遷移は命令として加算しない。条件分岐命令自体は数え、分岐先は実際に踏んだ側だけを収録した。Thumb IT の条件が偽のスロットは計数外。複数レジスタを扱う Thumb 命令は幅と転送語数にかかわらず 1 命令とした。

比較元の計測では ROOT が P caller に入ってから P→P の一往復を開始している。台帳深さの指定を文字どおりに取った 0→1→0 は ROOT→特権の子、旧ハーネスの入れ子に対応する 1→2→1 は ROOT→P caller の一段を残した状態で親→子を再現した。旧報告の一往復に対応するのは後者。親子規則で許可される通常の `PLAIN` オブジェクトを用い、カーネルオブジェクトを呼ぶ特例は用いていない。

## ELF と再生条件

```sh
bazel build --config=rp2350_pico2 --config=measure_ram //firmware:shizuku
bazel build --config=rp2350_pico2 --config=measure_ram --copt=-g //firmware:shizuku
```

両ビルドのトレースは PC、命令バイト、順序が全 5 ケースで一致した。ロードイメージの差は 4 バイト。DWARF 版をソース行の取得に使った。通常版は SHA-256 `7d9c159058b1c9172a07ab38cdbebdf81f8f9b8503c0e3945e15ecc396eb978d`、DWARF 版は `53e42076f138421a9a3d0419c0baed9b39c942ab7cac32e2d5bf962e27142ef9`。`nm -a` の `shizuku_ipc_` 一致は 0 件。コピー表の `.text` は `0x10000220 → [0x20000440, 0x20025d40)`、`.data` は `0x10025b20 → [0x20025e00, 0x20033484)`。トレース中の全 PC はこの SRAM 配置にある。SVC handler `0x20029284` は API 4 `0x200284d0`、API 33 `0x20028a4c`、EXIT `0x20027930` に末尾分岐し、CALL 側は `0x20006ef4` の stub を経て `0x20029582` の子に入る。EXIT は caller の `svc + 2` へ戻る。[ビルドと ELF の証跡](rp2350-ipc-insn-audit-20261207/build-and-elf.log)

Unicorn 2.1.4 の Cortex-M33 で、ELF から命令と初期データをロードした。ブートのボード初期化と周辺機器に依存するログ・メモリ確保はホスト側の fixture で代替し、カーネル初期化、オブジェクト作成（API 1）、記述子作成（API 32）の実装を ELF から実行した。API 32 の成功と index 0 を確認した。現行 ELF の `u_cost_parent_worker` の cmd 14 / 17 を実行して、実際の converter が SVC 用のレジスタとスタックを準備した地点から採録した。再生時は SVC の基本 PSP フレーム作成と EXC_RETURN の復元だけをモデル化し、その前後のソフトウェア命令を実行した。P→P の採録区間ではホスト側の関数代替なし、MMIO 書き込みなし、DSB/DMB/ISB なし。タイミング、MPU によるアクセス拒否、割込み介入時の挙動はこの再生の検証範囲外。

分岐を決める不変条件は、現行の [SVC の経路選択](../../../internal_headers/shizuku/armv8m_svc.hpp#L141)、[CALL の親子判定](../../../internal_headers/shizuku/templates/kernel_object.hpp#L622)、[記述子の世代照合](../../../internal_headers/shizuku/native_call.hpp#L544)、[EXIT の unwind](../../../internal_headers/shizuku/native_call.hpp#L626)、[復帰窓の設定](../../../internal_headers/shizuku/armv8m_resume.hpp#L13) と照合した。記述子作成の実施、P/FPCA=0、基本フレームの入口と復帰地点、台帳深さ、戻り値、generic 0 件、MPU 書き込みなしを [再生コード](rp2350-ipc-insn-audit-20261207/trace.py) と [実行ログ](rp2350-ipc-insn-audit-20261207/replay.log) に記録した。既存テストでは [call_ladder.cpp:1110](../../../source/selftest/call_ladder.cpp#L1110) が台帳深さと改変検出を、[call_ladder.cpp:1226](../../../source/selftest/call_ladder.cpp#L1226) が stale 拒否、callee 未実行、深さと call count の不変を、[call_ladder.cpp:1354](../../../source/selftest/call_ladder.cpp#L1354) が貸与窓の変更による記述子の失効を検査している。これらの実機テストは今回実行していない。

## 分類

分類は各命令の主目的で判定した。必須には例外・ABI、引数と戻り値、呼び先と活動の識別、保護状態、スタック・台帳更新を含む。安全上必要には有効性・認可・範囲・鎖の検査、並行更新の観測、例外フレームの消去を含む。候補は現行の命令列で局所的に識別できた部分。データ表現の変更で減らせる可能性がある現行の検査は、安全上必要に集計した。複数のソース行が融合した命令は一度だけ数えた。

| 分類 | API 4 深さ 1 | API 33 深さ 1 | API 4 入れ子 | API 33 入れ子 |
|---|---:|---:|---:|---:|
| 必須 | 299 | 327 | 301 | 328 |
| 安全上必要 | 255 | 192 | 270 | 207 |
| 無駄の候補 | 19 | 19 | 23 | 23 |
| **合計** | **573** | **538** | **594** | **558** |

API 33 も seq の前後、owner generation、callee の現世代を確認する。API 4 の対象 method 選択・両行の snapshot・親子判定を、API 32 で認可済みの記述子の検証に置き換えるため、出口が同じでも入口側で 35 / 36 命令少ない。

[深さ 1 API 4](rp2350-ipc-insn-audit-20261207/depth1-4.tsv) · [深さ 1 API 33](rp2350-ipc-insn-audit-20261207/depth1-33.tsv) · [入れ子 API 4](rp2350-ipc-insn-audit-20261207/nested-4.tsv) · [入れ子 API 33](rp2350-ipc-insn-audit-20261207/nested-33.tsv)。各 TSV の列は連番、PC、ELF 命令バイト、逆アセンブル、次の PC、分岐の結果、区間、分類、目的、`addr2line -a -f -i` のソース位置（内側から順）。`*-stores.tsv` は命令連番、書込先、バイト幅、値。

## 削減候補

見積もりは現行の列から数えた候補命令と、同等の判定に残る操作に基づく。変更版の ELF は作っていない。削減幅は重なりやレジスタ割付けで変わるため加算しない。表は条件付きの上限が大きい順。

| 順位 | 候補と観測 | 往復の削減見積もり | 修正案とリスク |
|---:|---|---:|---|
| 1 | EXIT の貸与窓復元。両 API で `0x20027b28..0x20027b8c` の成功側は 34 命令。常に閉じている今回の窓にも復帰時の行検証と base/limit の読出しが入る。 | **12–19**、データ表現の変更が条件 | [kernel_object.hpp:466](../../../internal_headers/shizuku/templates/kernel_object.hpp#L466) と [native_call.hpp:256](../../../internal_headers/shizuku/native_call.hpp#L256)。行の seq で保護した created と grant-present を同じ値で読み、閉じている場合は base/limit の復元を省く。並行の設定・取消し・オブジェクト再作成、閉じた窓の強制同期を保つ。P だから窓を省略するという条件にはしない。 |
| 2 | API 4 の method snapshot の一時コピー。例として `0x20028718`、`0x2002871c`、`0x2002872a`、`0x20028730` の spill と `0x20028720` の MSP 上のローカル値への acquire。 | **5–12**、API 4 のみ | [kernel_object.hpp:393](../../../internal_headers/shizuku/templates/kernel_object.hpp#L393) と [kernel_object.hpp:629](../../../internal_headers/shizuku/templates/kernel_object.hpp#L629)。snapshot 後の private copy には通常の読出しを使い、同じ view を直接組み立てる。上限側は scratch 使用と行アドレスの再計算も減る場合。共有表の acquire、両方の seq 照合、親子規則、エラー順序を維持する。 |
| 3 | P 復帰でも U 用の stack RLAR を計算する。行きは `0x2002890c..0x20028916` または `0x20028c5e..0x20028c68` の 4 命令。入れ子の帰りにも 4 命令。 | **1–4**、入れ子で **4–8** | [armv8m_resume.hpp:18](../../../internal_headers/shizuku/armv8m_resume.hpp#L18)。ceiling の整合性検査を保ち、shrink の式だけ U 分岐へ移す。U の境界、PSPLIM、特権側の Region 2 の閉鎖は従来どおり。 |
| 4 | pending debug-step 判定が CALL に 3、EXIT に 4 命令。予約なしでも読む。 | **7**、デバッグ機能を外した構成だけ。既定構成は **0** | [armv8m_resume.hpp:15](../../../internal_headers/shizuku/armv8m_resume.hpp#L15)、[kernel.hpp:346](../../../internal_headers/shizuku/templates/kernel.hpp#L346)。機能をコンパイル時に外せる構成を設ける。デバッガを備える構成ではステップ予約の消費を保持する。stack ceiling の panic 検査は別で、この候補に含めない。 |
| 5 | API 33 の復帰要否をフレームの再読出しから推定する。成功側で `0x20028b86..0x20028b8e` の 5 命令。 | **3–5**、API 33 のみ | [armv8m_svc.hpp:175](../../../internal_headers/shizuku/armv8m_svc.hpp#L175) と [armv8m_svc.hpp:224](../../../internal_headers/shizuku/armv8m_svc.hpp#L224)。API 4 と同じく入場成功を本体から返し、成功時だけ resume する。失敗時の応答とフレーム、API 32 の認可、API 33 の stale 判定は維持する。プロファイル構成ではスコープの寿命にも注意する。 |
| 6 | EXIT の基本フレームの先頭 2 語をゼロ化し、同じ場所を実際の応答で上書きする。`0x20027af4` の `strd` と `0x20027b98` / `0x20027b9e` の 2 store。 | **1–2** | [armv8m.hpp:870](../../../arch/armv8m/armv8m.hpp#L870)、[native_call.hpp:252](../../../internal_headers/shizuku/native_call.hpp#L252)。通常の EXIT だけ結果 2 語をフレーム構築時に一度書く。r2/r3/r12/LR の消去、PC/xPSR、強制 unwind、FP 経路を維持する。スタックの消去範囲は広げない。 |
| 7 | 台帳の `reserved` は両 API でゼロ生成・halfword store の 2 命令。generation のゼロ store は最終書込みに吸収済み。 | **0–2** | [native_call.hpp:70](../../../internal_headers/shizuku/native_call.hpp#L70)、[native_call.hpp:385](../../../internal_headers/shizuku/native_call.hpp#L385)、[thread.hpp:158](../../../internal_headers/shizuku/templates/thread.hpp#L158)。kind/via/reserved の書込みをまとめ、reserved のゼロと台帳の 32B レイアウトを保つ。dispatch に必要な generation=0 と通常 CALL の世代は維持する。 |
| 8 | return stub の `0x20006f62` の `movs r3,#0` は直後に上書きされる。 | **1** | [armv8m_ctx.S:244](../../../arch/armv8m/armv8m_ctx.S#L244)。最初のゼロだけ除き、marker と最終 r3=0 を保つ。 |

修正 B の再確認では、CALL の台帳は `ret_sp + 32`。API 4 の `0x200287f2` は offset 30 の `reserved` への一回の store。 `0x2002880c` の `strd` は offset 12 の handler entry と offset 16 の generation を一度ずつ書く。API 33 でも offset 16 の generation のゼロ先行書込みはない。ソース上の初期代入をそのまま削減命令数に加える根拠はない。

採録した現行の 4 経路では、子への `bx` を除いて別の小関数に入って戻る `bl/blx` は 0 件。通常の P→P で `memcpy/memset/memmove`、stack 窓消去、FP scrub の本体は踏まない。共有行の acquire は残っているため、単独で一律に弱める案は採らない。SVC 本体の `push/pop` は同じ handler の MSP 上の C ABI 保存で、caller から callee をまたいで r4–r11 を保持する IPC の退避ではない。ARM D1 を保ってこれを減らすなら、使用する callee-saved レジスタと spill 自体を減らした ELF が別途必要。

## 039e84b と seL4

保存された `039e84b` の ELF（SHA-256 `e4b78e444c3ed8254265a0dd780bd3fa7a6a5ce5d115bc275a40e18c8d3f1bb1`）と現行 ELF で、同じ `op_call → ROOT の子 cost_leaf → EXIT` を FPCA=0、引数 41 で再生した。こちらは `method_entry` の型付き wrapper から実際の `cost_leaf` を呼ぶ。

| 区間 | 039e84b XIP | 33c6a74 SRAM | 現行 − 旧 |
|---|---:|---:|---:|
| CALL SVC から行きの例外復帰 | 363 | 317 | −46 |
| 子側の stub と本体 | 33 | 34 | +1 |
| EXIT SVC から caller 復帰 | 257 | 233 | −24 |
| **合計** | **653** | **584** | **−69** |

旧 ELF は region 2 を行きと帰りで各 3 store し、現行は 0。旧 SVC の命令は XIP 領域にあり、現行は SRAM。これらの差をサイクル差には換算できない。保存ログの `call1=1045` は空ハーネスを差し引いたサイクル最小値で、当該標本の FPCA をログから確定できない。この差分は両 ELF で FPCA=0 にそろえた `svc` 窓の比較。 [039e84b 命令列](rp2350-ipc-insn-audit-20261207/old-cost-4.tsv) · [33c6a74 命令列](rp2350-ipc-insn-audit-20261207/cost-4.tsv)

seL4 の A9/i.MX6 Sabre 用 Call＋ReplyRecv について、717 cycles と同一条件の実行命令数は未確定。現行の公式 A9 表は Call 373、Reply 355 cycles、別々の平均の和は 728 cycles。Blackham の 2013 年の ARM1136 における fastpath 記述では Call と ReplyWait が各約 120–130 命令規模。単純和の 240–260 を歴史的なコード規模の目安に置くと、今回の深さ 1 の API 4 は約 2.20–2.39 倍、API 33 は約 2.07–2.24 倍。API の仕事、ISA、境界が違うため、A9 の実行命令数や削減可能数はこの比から求められない。[seL4 公式性能表](https://sel4.systems/performance.html) · [Blackham, 2013, 第8章 §8.4](https://trustworthy.systems/publications/nicta_full_text/7634.pdf#page=179)

## 再生成

`trace.py ELF PREFIX depth1|nested|cost` が ELF から `PREFIX-API.raw` と `PREFIX-API.stores` を生成する。 `annotate.py ELF PREFIX-API.raw > PREFIX-API.tsv` がソース行・分類・分岐を付ける。必要なのは Python、Unicorn 2.1.4、Capstone 5.0.9、pyelftools 0.33、`arm-none-eabi-nm`、`arm-none-eabi-addr2line`。旧 ELF は `.handoff/bench/rp-fp-ownership/bisect-039e84b/shizuku.elf` を `old-cost` prefix で用いた。今回の監査のために追加された変更は報告と監査用の証跡・再生コードに限る。
