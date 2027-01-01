// isp.h - VB6816D (BR25) の ISP に入り、ローダを RAM に送って起動する (2026/12/29)
//
// User/main.c の isp_send、isp_recv、isp_try、isp_load、w_start を Raspberry Pi に写したもの。
// 手順は kagaimiq/jielie の isp.md の v3 方式 (docs/pi-firstwrite.md)。
#ifndef ISP_H
#define ISP_H

#include <stdint.h>

typedef struct {
    int dp;                 // D+ (ISP のクロック) の GPIO
    int dm;                 // D- (ISP のデータ) の GPIO
    int pu;                 // 4.7k ohm のプルアップの電源の GPIO
    int pwr;                // ターゲットの電源の GPIO (HIGH で入る)。-1 なら人が入れ切りする
    uint32_t isp_hz;        // ISP のクロック (既定 50000)
} isp_pins_t;

#define ISP_CHIP_ID   0x5Fu     // BR25 (命令 0x1F)
#define ISP_CHIP_ID2  0xA6u     // 命令 0x1E の値 (意味は不明)。回り込みで半分動いたチップは違う値を返す

void isp_setup(const isp_pins_t *pins);

// ISP に入る。電源の入れ直し (回り込みを防ぐ手順つき) から、チップ ID が読めるまで。timeout_ms を過ぎたら 0
int isp_enter(uint32_t timeout_ms);

// プログラム (RAM の 0x10000 から) を書き、CPU を起動し、D- が LOW (ローダが動き出した印) になるまでクロックを出す。
// 最後に D+ を放す (ここからローダの通信)。動き出さなければ 0
int isp_load_start(const uint8_t *prog, uint32_t len);

// ローダの通信の間、D+ の HIGH をプルアップに任せず、Pi が出力で駆動する (立ち上がりを速くする)。
// ローダが動き出したあとだけ使う (そのときターゲットの D+ は入力。ISP に入る前はターゲットが D+ にログを出すことがある)
void isp_dp_push(int on);

// 線を放し、プルアップの電源とターゲットの電源のピンを入力に戻す
void isp_release(void);

#endif
