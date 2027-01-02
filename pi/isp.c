// isp.c - VB6816D (BR25) の ISP に入り、ローダを RAM に送って起動する (2026/12/29)
//
// User/main.c の ISP の部分を写したもの。D+ = クロック (ISP ではアイドル LOW)、D- = データ、MSB から。
// チップはクロックの立ち下がりで取り込み、立ち上がりで出力を変える。
// 送る: クロックが LOW の間にデータを決め、HIGH にし、LOW に戻す (立ち下がりでチップが取り込む)。
// 受ける: データ線を放し、立ち上がりのあと半周期待って、立ち下がりの直前に読む。
// クロックは Pi が出すので、OS に止められても周期が延びるだけで、ビットはずれない。
//
// jlisp.c (ローダとの通信) の HAL もここに置く。時刻は ns なので jl_hal_tpu = 1000。
#include "isp.h"
#include "hal.h"
#include "lang.h"
#include "../User/jlisp.h"

#include <stdio.h>

#define START_CLKS 5000u        // 0x19 のあと、ローダが D- を LOW にするまで出すクロックの上限 (実測 218)
#define OFF_MS     5000u        // 回り込みを防ぐため、プルアップを切って電源を切ったまま待つ時間

static isp_pins_t g_p;
static uint32_t g_half;         // ISP のクロックの半周期 (ns)
static uint32_t g_late_max;     // 半周期の待ちが予定より遅れた最大 (ns)。OS に止められた長さの目安
static int g_push;              // 1 なら D+ の HIGH を出力で駆動する (isp_dp_push)

// ---- jlisp.c の HAL ----
uint32_t jl_hal_tpu = 1000;

void jl_hal_dp_low(void) {
    hal_line_low(g_p.dp);
}

void jl_hal_dp_rel(void) {
    if (g_push) hal_out(g_p.dp, 1); else hal_line_rel(g_p.dp);
}

int jl_hal_dm(void) {
    return hal_line(g_p.dm);
}

uint32_t jl_hal_now(void) {
    return (uint32_t)hal_ns();
}

// ---- ISP ----

void isp_setup(const isp_pins_t *pins) {
    g_p = *pins;
    g_half = 500000000u / (g_p.isp_hz ? g_p.isp_hz : 50000u);
}

// 予定の時刻 *t から半周期待つ (ずれを積み上げない)
static void half_wait(uint32_t *t) {
    uint32_t n;

    *t += g_half;
    while ((int32_t)((n = (uint32_t)hal_ns()) - *t) < 0) {
    }
    if (n - *t > g_late_max) g_late_max = n - *t;
    // 1us を超えて遅れたら、いまから数え直す (短いパルスを続けて出さない。jlisp.c の wait_from と同じ)
    if (n - *t > 1000u) *t = n;
}

// ピンを変えた直後に呼ぶ。変えたのが予定の時刻 *t より 1us を超えて遅れていたら (待ちが終わってからピンを変えるまでの間に
// OS に止められた)、変えた時刻から次の半周期を数える。予定から数えると次の HIGH や LOW が短くなる
// (2026/12/30、jlisp.c の応答の受け取りで HIGH 0.33us をオシロで見た。ローダの送り込みで起きれば RAM のビットが化け、
// "loader not running" になると推定)
static void pin_edge(uint32_t *t) {
    uint32_t n = (uint32_t)hal_ns();

    if ((int32_t)(n - *t) > 1000) *t = n;
}

static void isp_send(uint32_t *t, uint32_t v, int n) {
    while (n-- > 0) {
        if ((v >> n) & 1u) hal_line_rel(g_p.dm); else hal_line_low(g_p.dm);
        pin_edge(t);
        half_wait(t);
        hal_line_rel(g_p.dp);       // 立ち上がり
        pin_edge(t);
        half_wait(t);
        hal_line_low(g_p.dp);       // 立ち下がり (チップが取り込む)
        pin_edge(t);
    }
}

static uint32_t isp_recv(uint32_t *t, int n) {
    uint32_t v = 0;

    hal_line_rel(g_p.dm);
    while (n-- > 0) {
        half_wait(t);
        hal_line_rel(g_p.dp);       // 立ち上がり (チップが出力を変える)
        pin_edge(t);
        half_wait(t);
        v = (v << 1) | (hal_line(g_p.dm) ? 1u : 0u);
        hal_line_low(g_p.dp);       // 立ち下がり
        pin_edge(t);
    }
    return v;
}

// 1 回の試み: 0xFF、MODE_DET のキー 0x01F9A8、00 00 00 00 00 A8 00 00、チップ ID の命令 (op)、データバッファの読み出し (0x07)
static uint32_t isp_try(uint32_t op) {
    uint32_t t;

    hal_line_low(g_p.dp);           // クロックはアイドル LOW
    t = (uint32_t)hal_ns();
    half_wait(&t);
    isp_send(&t, 0xFFu, 8);
    isp_send(&t, 0x01F9A8u, 24);
    isp_send(&t, 0x00000000u, 32);
    isp_send(&t, 0x00A80000u, 32);
    isp_send(&t, op << 11, 16);     // オペコード 5 ビット + 0 が 11 ビット
    isp_send(&t, 0x07u << 3, 8);    // オペコード 5 ビット + 0 が 3 ビット
    return isp_recv(&t, 32);
}

static int lines_high(void) {
    hal_line_rel(g_p.dp);
    hal_line_rel(g_p.dm);
    return hal_line(g_p.dp) && hal_line(g_p.dm);
}

int isp_enter(uint32_t timeout_ms) {
    uint64_t t0;
    uint64_t lim = (uint64_t)timeout_ms * 1000000u;
    uint32_t tries = 0;
    uint32_t v = 0;
    uint32_t v2;
    int c;

    // 電源を切ったまま、プルアップも切って待つ (D+、D- の保護ダイオードを通る回り込みで半分動くのを防ぐ)
    hal_line_rel(g_p.dp);
    hal_line_rel(g_p.dm);
    hal_out(g_p.pu, 0);
    if (g_p.pwr >= 0) {
        hal_out(g_p.pwr, 0);
        printf(TR("target power off, waiting %u s\n", "ターゲットの電源を切りました。%u 秒待ちます\n"), OFF_MS / 1000u);
    } else {
        printf(TR("Turn the target power OFF, then press Enter: ", "ターゲットの電源を切ってから Enter を押してください: "));
        fflush(stdout);
        while ((c = getchar()) != '\n' && c != EOF) {
        }
        printf(TR("waiting %u s\n", "%u 秒待ちます\n"), OFF_MS / 1000u);
    }
    hal_sleep_ms(OFF_MS);
    hal_out(g_p.pu, 1);
    if (g_p.pwr >= 0) {
        hal_out(g_p.pwr, 1);
        printf(TR("target power on\n", "ターゲットの電源を入れました\n"));
    } else {
        printf(TR("Turn the target power ON now\n", "ターゲットの電源を入れてください\n"));
    }
    fflush(stdout);

    // 電源の切れたターゲットが線を引き下げていることがあるので、両方 HIGH になってから送る (User/main.c と同じ)
    t0 = hal_ns();
    while (!lines_high()) {
        if (hal_ns() - t0 > lim) {
            printf(TR("D+ or D- stays low (check the pull-ups and wiring)\n", "D+ か D- が LOW のままです (プルアップと配線を確認してください)\n"));
            return 0;
        }
        hal_sleep_ms(1);
    }
    t0 = hal_ns();
    while (hal_ns() - t0 < lim) {
        v = isp_try(0x1Fu);
        tries++;
        if (v == ISP_CHIP_ID) break;
        hal_line_rel(g_p.dm);
        hal_sleep_ms(1);
    }
    if (v != ISP_CHIP_ID) {
        hal_line_rel(g_p.dp);
        hal_line_rel(g_p.dm);
        printf(TR("no chip ID after %u tries (last value 0x%08X)\n", "%u 回試してもチップ ID を取得できません (最後の値 0x%08X)\n"), tries, v);
        return 0;
    }
    v2 = isp_try(0x1Eu);
    printf(TR("chip ID 0x%02X (BR25) after %u tries, another ID (0x1E) 0x%02X\n", "チップ ID 0x%02X (BR25)、%u 回目で取得。もう 1 つの ID (0x1E) 0x%02X\n"), v, tries, v2);
    if (v2 != ISP_CHIP_ID2) {
        hal_line_rel(g_p.dp);
        hal_line_rel(g_p.dm);
        printf(TR("0x1E is not 0x%02X: the target is probably half powered through the pull-ups.\n"
                  "Turn the power off, wait, and run again\n",
                  "0x1E が 0x%02X ではありません: ターゲットがプルアップ経由で給電され、中途半端に動いている可能性があります。\n"
                  "電源を切り、しばらく待ってからやり直してください\n"), ISP_CHIP_ID2);
        return 0;
    }
    return 1;
}

int isp_load_start(const uint8_t *prog, uint32_t len) {
    uint32_t t;
    uint32_t i;

    hal_line_low(g_p.dp);
    t = (uint32_t)hal_ns();
    half_wait(&t);
    g_late_max = 0;
    for (i = 0; i < len; i += 4) {
        // 4 バイトを、小さい番地のバイトが下位になる 32 ビットにして MSB から送る (tools/bin2c.pl と同じ)
        uint32_t w = (uint32_t)prog[i] | ((uint32_t)prog[i + 1] << 8) | ((uint32_t)prog[i + 2] << 16)
                   | ((uint32_t)prog[i + 3] << 24);

        isp_send(&t, 0x18u, 5);         // RAM 書き込み: オペコード 5 + データ 32 + 0 が 3
        isp_send(&t, w, 32);
        isp_send(&t, 0u, 3);
        isp_send(&t, 0x12u << 11, 16);  // RAM の番地を進める
    }
    isp_send(&t, 0x19u << 11, 16);      // CPU を起動
    printf(TR("loader sent (%u bytes), longest clock stretch %u us\n", "ローダを送信しました (%u バイト)。クロックの最大の引き延ばし %u us\n"), len, g_late_max / 1000u);
    hal_line_rel(g_p.dm);
    // 0x19 の最後のビットは 0 なので、放した直後の D- はまだ LOW のことがある (4.7k ohm と線の容量。
    // 2026/12/29 の Pi では、0 クロックで「動き出した」と誤った)。1 周期待ち、HIGH に戻ったのを確かめてから数える
    half_wait(&t);
    half_wait(&t);
    if (!hal_line(g_p.dm)) {
        printf(TR("D- does not go high after releasing it (check the D- pull-up)\n", "D- を解放しても HIGH になりません (D- のプルアップを確認してください)\n"));
        return 0;
    }
    // 0x19 のあとはクロックが要る。ローダが MODE_CON を戻して D- を LOW にするまで出す
    for (i = 0; i < START_CLKS && hal_line(g_p.dm); i++) {
        half_wait(&t);
        hal_line_rel(g_p.dp);
        pin_edge(&t);
        half_wait(&t);
        hal_line_low(g_p.dp);
        pin_edge(&t);
    }
    hal_line_rel(g_p.dp);               // ここからローダの通信 (D+ のアイドルは HIGH)
    hal_sleep_ms(1);
    if (hal_line(g_p.dm)) {
        printf(TR("loader not running (D- stays high after %u clocks)\n", "ローダが動作していません (%u クロック後も D- が HIGH のままです)\n"), i);
        return 0;
    }
    printf(TR("loader started after %u clocks\n", "%u クロック後にローダが起動しました\n"), i);
    return 1;
}

void isp_dp_push(int on) {
    g_push = on;
    if (on) hal_out(g_p.dp, 1);
}

void isp_release(void) {
    g_push = 0;
    hal_line_rel(g_p.dp);
    hal_line_rel(g_p.dm);
    hal_close();
}
