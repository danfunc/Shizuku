#ifndef SHIZUKU_OBJECTS_USB_CDC_HPP
#define SHIZUKU_OBJECTS_USB_CDC_HPP
#include <cstdint>

// ===========================================================================
//  USB CDC を 2 本持つ (docs/03_porting_policy.md D42)
// ===========================================================================
//  ★1 本を診断と GDB で共有していたのが D41 の不具合の根だった。GDB が繋いだ瞬間も
//    [STRESS] が流れていて、最初の応答の前に人間向けの文字が混ざる → GDB は問い直し、
//    こちらは 2 回答える → 以後ずっと 1 つずれる。**混ざりようが無い形**にする。
//      channel 0 = 診断 (printf がここへ出る)
//      channel 1 = GDB stub
//  ★pico_stdio_usb は CDC 1 本前提で、記述子も weak ではないので差し替えられない。
//    そのため USB は自前で持つ。**リセットインターフェース (picotool -f が使う) は
//    必ず残す** — 無くすと固まったときに焼き直せなくなる。
namespace shizuku {
namespace objects {

// USB を立ち上げ、診断を channel 0 へ結ぶ。ブート直後に 1 回だけ呼ぶ。
void usb_cdc_init();

// channel 1 (GDB 用) の読み書き。★-1 = 今は何も来ていない。
int usb_cdc_read(uint32_t channel);
void usb_cdc_write(uint32_t channel, char value);
void usb_cdc_flush(uint32_t channel);
// あと何バイト積めるか (0 なら、そのまま書くと**捨てられる**)。
uint32_t usb_cdc_write_available(uint32_t channel);
bool usb_cdc_connected(uint32_t channel);
uint32_t usb_cdc_read_available(uint32_t channel);

// ★スレッドから CDC を書くときはこの 2 本を使う。usb_cdc_write / usb_cdc_flush は
//   排他なしで、1ms ごとの tud_task (IRQ) と同じ FIFO・エンドポイントを同時に触りうる。
//   割込み禁止 + tud_task と同じ spinlock の下で 1 回だけ tud_cdc_n_write を呼び、
//   書けたバイト数を返す (満杯なら 0。捨てず、呼ぶ側がロックの外で待って再試行する)。
//   flush = true なら同じロックの下で tud_cdc_n_write_flush も呼ぶ。
//   ロックが取れなかったときも 0 を返す。
uint32_t usb_cdc_write_locked(uint32_t channel, const char *data,
                              uint32_t length, bool flush);
// 同じ排他の下での空き容量。ロックが取れなければ 0。
uint32_t usb_cdc_write_available_locked(uint32_t channel);

// 診断 1 行を他コア・tud_task と排他して CDC 0 へ書く (溢れたら捨てる)。
void usb_cdc_diag_write_line(const char *line, uint32_t length);

// ★panic 用 (board.cpp)。USB (診断出力・picotool のリセット要求) を保つのに
//   要る IRQ (USBCTRL / tud_task を回す user IRQ / それを起こすタイマ IRQ)
//   だけを残して、他の全 IRQ (GPIO・DMA・ペリフェラルすべて) を止める。
//   ここに閉じ込めるのは、どの IRQ が要るかを知っているのが usb_cdc.cpp
//   自身だからで、呼ぶ側 (board.cpp) はその内訳を知らなくてよい。
void usb_cdc_isolate_for_panic();

} // namespace objects
} // namespace shizuku
#endif // SHIZUKU_OBJECTS_USB_CDC_HPP
