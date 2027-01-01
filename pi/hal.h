// hal.h - vbisp のピンと時間の層 (2026/12/29)
//
// Raspberry Pi 4 以前は hal_bcm.c (/dev/gpiomem)。GPIO の無い PC で差分の処理だけを試すときは hal_none.c。
// Pi 5 (RP1) は、あとで別の hal_*.c を足す。
#ifndef HAL_H
#define HAL_H

#include <stdint.h>

// GPIO を使えるようにする。失敗したら理由を表示して 0
int hal_open(void);

// 使ったピンをすべて入力に戻す (プルアップの電源と電源の入れ切りのピンも)
void hal_close(void);

// オープンドレインの線 (D+、D-): LOW に引く、放す (HIGH は外付けのプルアップ)、読む
void hal_line_low(int pin);
void hal_line_rel(int pin);
int  hal_line(int pin);

// プッシュプルの出力 (プルアップの電源、ターゲットの電源)。level は 0 か 1
void hal_out(int pin, int level);

// 増え続ける時刻 (ns、64 ビット)。短い待ちは下位 32 ビットの差で数えてよい (約 4.3 秒で一周)
uint64_t hal_ns(void);

// ms だけ眠る (OS に任せる。精度は要らないところで使う)
void hal_sleep_ms(uint32_t ms);

// 実時間の優先度、メモリの固定、コアの固定。できなかったものは表示して続ける
void hal_realtime(void);

#endif
