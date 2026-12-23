#ifndef SHIZUKU_OBJECT_API_HPP
#define SHIZUKU_OBJECT_API_HPP
#include <cstdint>

// ===========================================================================
//  オブジェクトランドの API — カーネルオブジェクトが提供する syscall の語彙
// ===========================================================================
//  ★大部分の番号を持つのはここだが、V2a 以降の直接トラップ・メソッド記述子
//    (CREATE_METHOD_DESCRIPTOR=32, CALL_METHOD_DESCRIPTOR=33) 等の基礎機構は
//    カーネルディスパッチが直接処理する。
//  形は a0 = 番号, a1..a4 = 引数 / 戻り a0 = エラー (0 = 成功), a1 = 値。
//  GET_TIME_US だけは a2 に上位32bitも返す。ほかの API の a2 は従来どおり未保証。
//  ★将来 XNO (オブジェクト集合の別リポジトリ, D17) が使う公開 ABI はこれ。
//    今は internal_headers に置いているが、境界を切るときにここから公開ヘッダへ移す。
namespace shizuku {

enum struct object_api : uintptr_t {
  // オブジェクトを 1 つ作る。a1 = オブジェクト ID, a2 = main の入口,
  // a3 = object_flags のビット和。
  // ★最初のメソッドは生成側 (合成する側) が与える。オブジェクト自身はまだ一度も
  //   走っていないので自分では登録できない — 「方針は合成側」の最初の現れ。
  CREATE_OBJECT = 1,
  // メソッドから戻る。a1 = 絶対戻り先深さ d, a2 = 戻り値, a3 = エラーコード。
  // ★★この番号は**カーネルの RETURN と同じ値**にしてある。カーネルが呼び先の lr へ
  //   載せる戻り口は常に RETURN を撃つが、同じ svc が誰から出たかで意味が変わる:
  //   ハンドラから出れば巻き戻しプリミティブ、オブジェクトから出れば経路判定で
  //   ここへ届き「メソッドが戻った」という知らせになる。非KOBJ return stub の専用
  //   marker は a1 を呼出し元の unwind floor に変換して扱う。通常 API 呼出しは a1 の d を
  //   保持する。どちらも svc_dispatch が trap 内で current_depth - d 段を落とす (d の検査は
  //   カーネルの RETURN と同じ)。KOBJ の exit_thread に回るのは、スレッドの最外のメソッドが
  //   戻る場合 (d == 0 かつ呼出し段なし) だけ。
  EXIT_METHOD = 2,
  // 自分のメソッドを公開する。a1 = メソッド番号, a2 = 入口。
  // 誰のものとして登録するかは**発行元から導出**する (名乗らせない)。
  // 2 個目以降のメソッドを増やすときに使う (1 個目は CREATE_OBJECT が据える)。
  EXPORT_METHOD = 3,
  // 他オブジェクトのメソッドを呼ぶ。a1 = オブジェクト ID, a2 = メソッド番号,
  // a3 = 引数。戻り a1 = メソッドの戻り値。
  // ★svc_dispatch が trap 内で呼び先へ直接入る (kobj の中継なし)。呼び先から見た
  //   GET_CALLER_OBJECT は呼び出し元そのもの。
  // ★レジスタ ABI (RV32、2026-10-22): caller の frame はコピーされず、呼び先の入口ではレジスタが
  //   「全部 caller からの入力」として通る (引数 a0..、戻り口 ra、sp、pc だけがカーネルの決めた値)。
  //   戻りでカーネルが決めるのは a0 (error) / a1 (value) / sp / pc だけで、ほかのレジスタは素通し
  //   (callee の値が残る。隠したい callee は自分の stub で消してから戻る)。ただし callee が自分の
  //   意思で戻らない巻き戻し (2 段以上の EXIT_METHOD、FORWARD_CHILD_EXIT) と、別スレッドへ切り替わった
  //   あとの再開だけは、カーネルが a0 / a1 以外を 0 に消す。だから caller は a0 / a1 以外を信用せず、
  //   callee-saved・ra・gp・tp を自分で退避・復元する (ARCH::syscall がやる)。呼び先は入口 stub
  //   (shizuku::method_entry<ARCH, &fn>()) 経由で登録し、gp を自分のものへ入れる。
  //   全段で同じ (段数の上限は MAX_DEPTH だけ)。呼出しの記録 (戻り pc・caller の識別など) は
  //   caller stub が ecall の前に空けた枠に書かれ、callee の窓の外にある。ARM は従来のまま。
  CALL_METHOD = 4,
  // 今どのオブジェクトとして走っているか / 誰に呼ばれたか。戻り a1 = オブジェクト ID。
  // ★identity はカーネルではなくカーネルオブジェクトの台帳から答える
  //   (PORT §3.1「呼び出し元 identity はカーネル支援不要」)。
  GET_CURRENT_OBJECT = 5,
  GET_CALLER_OBJECT = 6,
  // オブジェクトのメソッドを**別のスレッドとして**起動する。
  // a1 = オブジェクト ID, a2 = メソッド番号, a3 = 引数。戻り a1 = スレッド ID。
  // ★呼び出し (CALL_METHOD) と違って戻りを待たない。「イベントを待つコードを
  //   書かせない」ためには、待つ側ではなく呼ばれる側になれる必要がある (§4.3)。
  SPAWN = 7,
  // 実行権を譲る。a1 = 0 なら次の走れるスレッドへ、非 0 ならその ID へ。
  // ★借り手として走っている最中なら、これは貸し手への早期復帰になる。
  YIELD = 8,
  // 実行権を量つきで貸す。a1 = スレッド ID, a2 = **クロック数**。
  // 戻り a1 = 0 なら使い切って取り上げ、1 なら相手が自分から返した。
  // ★量は quantum ではなく安全網。正常時は相手が使い切る前に返すので発火しない。
  // ★★単位が µs ではなくクロックなのは、貸し手が縛りたいのが「どれだけ**仕事**を
  //   してよいか」だから。µs で書くと、クロックを上げた瞬間に同じ数字が黙って
  //   倍の仕事を意味するようになる。さらに機構側 (SysTick) が数えているのも
  //   クロックなので、µs で持つと装填のたびに clk_sys で割り戻すことになり、
  //   その clk_sys が貸している最中に変わらない保証は無い。
  RUN_FOR = 9,
  // 自分のスレッドを終える。a1 = 終了コード。
  EXIT_THREAD = 10,
  // 締切まで自分を走らせない。a1 = µs。**待っている間は他へ CPU を渡す**ので、
  // 「待つ」ことが他の仕事を止めない (協調の要)。
  // ★こちらは µs のまま。RUN_FOR とは**違う量**だから — あちらは仕事量、
  //   こちらは壁時計 (「20ms 後に起こして」)。単位を揃えてはいけない。
  SLEEP_US = 11,
  // スケジューラがそのスレッドへ CPU を渡すときの量 [クロック]。
  // a1 = スレッド, a2 = クロック数。
  // 0 = 量なし (バトン渡し。自分から返さないと戻ってこない = 凍結の面になる)。
  // ★これは方針。期限つきで渡す限り、自分から返さないスレッドがいても系は凍らない。
  SET_BUDGET = 12,
  // ---- メモリ (授受できる資源) ----
  // ★参照実装の「オブジェクトごとに固定の語」は簡易な一形態でしかない。ここでは
  //   大きさを指定して借り、持ち主を付け替えて渡せる形にする。持ち主が分かるので
  //   会計にも解放にも使える (DESIGN §4.1 ルール 1・3)。
  MEMORY_ALLOCATE = 13,  // a1 = バイト数 → a1(戻) = 取っ手 (アドレス)
  MEMORY_RELEASE = 14,   // a1 = 取っ手 (自分のものだけ返せる)
  MEMORY_HAND_OVER = 15, // a1 = 取っ手, a2 = 渡す先 → 持ち主が移る
  MEMORY_OWNER = 16,     // a1 = 取っ手 → a1(戻) = 今の持ち主
  // ---- 名乗り (System Object が起動するまでの暫定の宿) ----
  // ★オブジェクトが**自分で名乗る**。どのオブジェクトとして登録するかは
  //   EXPORT_METHOD と同じく**発行元から導出する**ので、他人の名を騙れない。
  // ★★カーネルオブジェクトは名前を**持って返すだけ**で、**比較は一切しない**。
  //   比較は文字列処理であり、それを入れた瞬間にオブジェクトシステムが定数時間で
  //   なくなる (D26)。名前で引く (resolve) のは System Object の仕事で、
  //   起動したら OBJECT_NAME で全部読み出して自分の索引を作り、引き継ぐ。
  // ★名前は**コピーしない**。文字列リテラル等、系より長生きするものを渡すこと
  //   (flash 上のリテラルは XIP で常に見えており、非特権からも読める)。
  DECLARE_NAME = 17, // a1 = const char*。自分に名を付ける (付け直しは不可)
  OBJECT_NAME = 18,  // a1 = オブジェクト ID → a1(戻) = const char* (0 = 無名)
  // ---- ストリーム (形状・ring・席・data plane は kernel object が所有) ----
  STREAM_CREATE = 19, // a1 = record size, a2 = capacity, a3 = flags → ID
  STREAM_OPEN = 20,   // a1 = ID → 成功なら同じ ID
  // a1 = 番号, a2 = role。★席は 1 つずつしか無い (SPSC の強制)。
  //   誰が座るかは発行元から導出するので、他人の席は取れない。
  STREAM_BIND = 21,
  // a1 = src, a2 = dst。★src の consumer 席と dst の producer 席を DMA で直結する。
  //   以後 src へ流れたものは**中継オブジェクトの pop/push を通らずに** dst へ届く。
  //   DMA チャネルはカーネル側が握る (MPU を素通りするのでオブジェクトへ渡さない)。
  STREAM_CONNECT = 22,
  // ★軸 B (メモリ到達範囲) を**オブジェクト単位で動的に**開示する
  // (docs/record/kernel_v2_record.typ Q8)。a1 = 対象オブジェクト ID, a2 = base (XIP
  // アドレス), a3 = limit (内包)。対象オブジェクトへの CALL_METHOD/SPAWN の
  // たびに、この窓が読み専用で開く (a2=a3=0 で閉じる)。
  // ★呼び出しを基準にしない — 「誰が呼んだか」ではなく「対象オブジェクトが
  //   何者か」で決まる。開示できるのは特権オブジェクトだけ (region を誰が誰に
  //   見せるかを決める権限そのものが特権行為)。
  GRANT_REGION = 23,
  // a1 = オブジェクト ID, a2 = 走ってよいコアの集合 (0 = どこでも)。
  // ★生成時の宣言 (OBJECT_ON_CORE) を後から差し替える。**次の SPAWN から**
  //   効く — 既に走っているスレッドのアフィニティは変えない (走っている文脈を
  //   別コアへ移す手段は無いし、移してよいかは機構の話ではない)。
  // ★用途は「同じオブジェクトを、コアごとに 1 本ずつ起こす」形 (D49 の
  //   GDB agent)。宣言を書き換えてから spawn する、を繰り返す。
  SET_OBJECT_AFFINITY = 24,
  // a1 = thread_id。★**止めるだけ**で、記憶も枠もここでは返らない (D55)。
  //   GDB stub の停止と同じ機構 (SUSPENDED を書く) をそのまま使い、資源の回収は
  //   スケジューラが「どのコアでも走っていない」ことを確かめてから行う。
  //   特権オブジェクトのみ。貸し手として待っている相手には NOT_RUNNABLE を返す
  //   (期限で戻るので撃ち直せばよい)。
  KILL_THREAD = 25,
  // a1 = STREAM_CONNECT が返した接続番号。★**同期では畳まない** — 転送中なら
  //   「畳む」印だけ立て、ポンプが在庫を運び終えてから席と DMA を返す。
  //   カーネルの中で DMA の完了を待つと、その待ちがカーネルに入り込む (誰も進められない時間ができる)。
  // ★★これが無いと (1) DMA チャネルが漏れ (2) 席が CONNECTED のまま固定され
  //   二度と bind し直せず (3) **詰まった接続を外せない**。層を積む設計では
  //   下の口が死んだときに張り替えられる必要がある。
  STREAM_DISCONNECT = 26,
  STREAM_DESTROY = 28, // a1 = ID。owner のみ。接続中は拒否
  STREAM_PUSH_N = 29,  // a1 = ID, a2 = push_request* → value = 件数
  STREAM_POP_N = 30,   // a1 = ID, a2 = pop_request* → value = 件数
  STREAM_AVAILABLE = 31, // a1 = ID → value = available (capacity で飽和)
  // ABI: a1=target object, a2=method index; returns caller-owned descriptor index.
  // Thread-mode API. Creation authority (kernel_object.hpp create_method_descriptor):
  //   the caller may create a descriptor for itself, its creator (parent), or its
  //   directly created object (child). A caller holding the kernel role
  //   (kernel_role, not the object kind) may target any object. Siblings and
  //   deeper relatives get NOT_PRIVILEGED.
  CREATE_METHOD_DESCRIPTOR = 32,
  // ABI: a1=descriptor index, a2-a7=up to six register arguments (RISC-V).
  // The intended path uses creation-time authorization and a bounded lookup.
  CALL_METHOD_DESCRIPTOR = 33,
  // Bounded trap-local clock read. No arguments. a0=error, a1=low32,
  // a2=high32 (r0/r1/r2 on ARM); both value words are zero on failure.
  // Use ARCH::get_time_us() for a C++ three-word result; the ordinary
  // ARCH::syscall converter retains its historical two-word result ABI.
  GET_TIME_US = 34,
  // 専用ハンドラ (HANDLER) が配下の子オブジェクトの終了を Root KOBJ へ転送する。
  // a1 = 絶対戻り先深さ d, a2 = 戻り値, a3 = エラーコード。
  // Root は d を検証し、現在深さとの差分だけ RETURN する。
  FORWARD_CHILD_EXIT = 27,
  // ---- 割り込みと task (段 4) ----
  // 特権。a1 = irq_request* (呼び手の stack 上)。戻り a1 = 源の番号。
  REGISTER_IRQ = 35,
  // 特権。a1 = 源の番号。源のコアから呼ぶ。
  UNREGISTER_IRQ = 36,
  // a1 = 源の番号。登録したオブジェクトだけ。源のコアから呼ぶ。
  NOTIFY = 37,
  // a1 = スレッド。錠の持ち主が別の task のとき、自分の番に持ち主を走らせる。持ち主の YIELD で戻る。
  DONATE = 38,
  // 特権。a1 = task_request* (呼び手の stack 上)。このコアに task を作り、上限を決めて走らせる。
  TASK_CREATE = 39,
};

// REGISTER_IRQ の引数。irq = IRQ_REQUEST_NOTIFY は NOTIFY 専用の源。上限と周期は、その優先度の
// task をこの登録で作るときだけ使う (既にある task には 0 を渡す)。
constexpr uint32_t IRQ_REQUEST_NOTIFY = 0xffffffffu;
struct irq_request {
  uint32_t irq;
  uint32_t object, method; // 受付が呼ぶ先
  uint32_t priority;       // 送り先の task (1..7)
  uint32_t cap_cycles, period_us;
  uint32_t edge; // 0 = レベル (塞ぎを外す前に保留を消す)
};
// TASK_CREATE の引数。thread は READY のスレッド (SPAWN した直後など)。
struct task_create_request {
  uint32_t priority, thread;
  uint32_t cap_cycles, period_us; // cap_cycles = 0 は上限なし
};

// 生成時に宣言する、そのオブジェクトが必要とする走らせ方。
// ★静的な権限クラスではない (D6) — 「どう走らせるか」の宣言であって、誰が偉いかの
//   話ではない。ペリフェラルを直接叩くオブジェクトだけが PRIVILEGED を宣言し、
//   その上のドライバは非特権のままでいられる (DESIGN §11.2 の分業)。
constexpr uintptr_t OBJECT_PRIVILEGED = 1u << 0;
// ★既存の番号へ**上書きで**生成し直す (動的ロードの入れ替え)。番号を持っている
//   誰かを乗っ取る行為なので特権オブジェクトだけが立てられる。立てないときの
//   既定は「既にあるなら断る」— 番号の衝突を無音で失敗させないため (D28)。
constexpr uintptr_t OBJECT_REPLACE = 1u << 31;
// Fixed per-owner descriptor table size. Creation beyond this limit returns
// object_error::NO_DESCRIPTOR; indices are local to the creating object.
constexpr uintptr_t METHOD_DESCRIPTOR_CAPACITY = 16;
// ★非特権で走らせる。触れるのは region に張られた場所 (コードとヒープ) だけになり、
//   静的データもペリフェラルもカーネルの簿記も見えなくなる。
//   したがって非特権で走れるオブジェクトは「状態をヒープに置き、標準ライブラリを
//   直に呼ばない」ものに限られる (DESIGN §11.2.2)。当面は宣言した相手だけ。
constexpr uintptr_t OBJECT_UNPRIVILEGED = 1u << 1;
// ★★オブジェクトの**種別**はここ (flags) は無い。**あってはいけない**。
//   種別は object_kind (kernel_abi.hpp) として kobj のオブジェクト構造体の
//   独立したフィールドに持つ — 「役」は属性の一つではなく、そのオブジェクトが
//   何であるかそのものだから。
//   handler role の付与は Root Kernel Object の信頼済み composition のみが行える。
//   経緯 (作者の証言, 2026-09-05): 第 2 世代ではオブジェクトの種別はオブジェクト
//   構造体のフィールド (32bit の enum) として存在したが、AI エージェント
//   (別セッションの Opus) が削除し、以後カーネルは「ID 0 = カーネルオブジェクト」
//   という決め打ちで代用していた。2026-09-05 にフィールドとして復活させ、
//   カーネルの経路判定も種別に戻した (source/kernel/dispatch.cpp の冒頭を参照)。
//   ★方針 (2026-09-05): D1「カーネルはオブジェクトを知らない」は緩める。
//     カーネルが identity を持つこと自体は問題ではない。**問題は「役」を ID で
//     代用していたこと** — それだと kobj を差し替えることも多重化することも
//     できない。今カーネルが持つのは「今の文脈の種別」だけで、どの ID が何の役かは
//     こちら側の台帳にある。
//   ★種別を立てる口 (svc) はまだ無い。CREATE_OBJECT で作れるのは常に PLAIN で、
//     HANDLER を名乗るのは系の組み立てで据えたハンドラだけ。実行時の生成要求から
//     役を立てられると、作った者が全オブジェクトの svc を乗っ取れてしまう。

// ★このオブジェクトのスレッドを走らせてよいコアの集合 (0 = どこでもよい)。
//   flags の上位に載せる。**必要なのは「機械の都合で固定されている」相手だけ**で、
//   既定はどこでも走れる — 固定を既定にすると、渡す機構が効いていることを
//   確かめられなくなる (決めた通りに動いただけになる)。
//   実例 (2026-08-21 実測): CYW43 は初期化したコアからしか触れない。blink スレッドが
//   core1 へ移った瞬間に pico-sdk の assert が発火し、そのスレッドが止まった。
//   「気をつけて core0 に置く」ではなく、**オブジェクトの性質として宣言する**。
constexpr uintptr_t OBJECT_AFFINITY_SHIFT = 8;
constexpr uintptr_t OBJECT_AFFINITY_MASK = 0xFFu << OBJECT_AFFINITY_SHIFT;
constexpr uintptr_t OBJECT_ON_CORE(uintptr_t core) {
  return (1u << core) << OBJECT_AFFINITY_SHIFT;
}

// オブジェクトへ返るエラー (a0)。0 = 成功はワイヤ規約 (D12)。
// ★「未知の番号」はここに居る — 番号を解釈するのがオブジェクトランドだから。
//   黙って捨てず必ずこれを返す (DESIGN §11.2.0 の計測事故の教訓)。
enum struct object_error : uintptr_t {
  OK = 0,
  UNKNOWN_API,       // 未知の番号
  BAD_OBJECT,        // オブジェクト ID が範囲外 / 未生成
  BAD_METHOD,        // メソッド番号が範囲外
  UNDECLARED_METHOD, // 未 export のメソッドを呼んだ
  ALREADY_EXISTS,    // 既に生成済みのオブジェクト ID
  NO_STACK,          // 呼び出しフレームを積むスタックが足りない
  UNWIND_REJECTED,   // 巻き戻しがカーネルの検算で弾かれた
  NO_THREAD,         // スレッド枠かスタックが尽きた
  NOT_RUNNABLE,      // 対象スレッドが今は走れない (終了済み / 誰かが持っている)
  KERNEL_REFUSED,    // カーネルがそもそも届けられなかった (KERNEL_ERROR_MARK 付き)
  NO_MEMORY,         // 借りられる記憶が無い
  BAD_MEMORY,        // 取っ手が不正 (借りていない / 範囲外)
  NOT_OWNER,         // 自分のものではない記憶に触ろうとした
  // 自分に残っている実行権が、貸すに足りるだけ無かった。★「相手が走れない」
  // (NOT_RUNNABLE) とは別物 — 相手は走れるが**こちらに配れる持ち分が無い**。
  // 区別しないと、スケジューラが次の候補を延々と試して空回りする。
  NO_TIME,
  BAD_STREAM,    // ストリーム番号が範囲外 / 未登録
  SEAT_TAKEN,    // その席は既に埋まっている (SPSC を壊さないため断る)
  NO_STREAM,     // ストリームの枠が尽きた
  ALREADY_NAMED, // 名は付け直せない (誰かが控えた名が別物を指すようになるため)
  NOT_PRIVILEGED, // GRANT_REGION 等、特権オブジェクトしか撃てない番号を非特権が撃った
  STREAM_BUSY,    // 接続中のため destroy できない
  NO_DESCRIPTOR,  // 記述子テーブルが一杯 (容量 16 超過)
  BAD_DESCRIPTOR, // インデックス不正 / 未公開 / 権限なし
  STALE_DESCRIPTOR, // 呼び出し先世代が一致しない (stale)
  TIME_UNAVAILABLE, // bounded board clock read did not complete
  // 相手の状態が書換え中で判定できなかった。呼び先には入っておらず副作用も無い。
  // 同じ引数で呼び直してよい (カーネルの中では待たず、再試行もしない)。
  RETRY,
};

static_assert(static_cast<uintptr_t>(object_error::STREAM_BUSY) == 20);
static_assert(static_cast<uintptr_t>(object_error::NO_DESCRIPTOR) == 21);
static_assert(static_cast<uintptr_t>(object_error::BAD_DESCRIPTOR) == 22);
static_assert(static_cast<uintptr_t>(object_error::STALE_DESCRIPTOR) == 23);
static_assert(static_cast<uintptr_t>(object_error::TIME_UNAVAILABLE) == 24);
static_assert(static_cast<uintptr_t>(object_error::RETRY) == 25);

} // namespace shizuku
#endif // SHIZUKU_OBJECT_API_HPP
