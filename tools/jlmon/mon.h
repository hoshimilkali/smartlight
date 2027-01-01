// mon.h - VB6816D の常駐のモニタ (payload/usbcdc.c、MON=1) との通信 (jlmon、2026/12/26)
#ifndef MON_H
#define MON_H

#include <stdio.h>
#include <stdint.h>

#define FLASH_SIZE  0x80000u    // 512KB
#define SECTOR      0x1000u     // 消去の単位 (0x20)
#define PAGE        0x100u      // 書き込みの単位 (0x02)
#define NSECT       (FLASH_SIZE / SECTOR)
#define WIN_MAX     16

// I の答え
struct mon_info {
    unsigned int ver;           // モニタの版 (MON_VER)
    unsigned int jedec;         // 0x9F の ID
    unsigned int sr1, sr2;      // 0x05、0x35 の状態レジスタ
    unsigned int nwin;          // 書いてよい範囲の数
    unsigned int lo[WIN_MAX];   // 範囲 [lo, hi)
    unsigned int hi[WIN_MAX];
    char line[512];             // 答えの行そのもの
};

extern FILE *g_log;             // NULL でなければ、送った命令と答えを書く

// CRC-16/CCITT-FALSE (多項式 0x1021、初めの値 0xFFFF)。モニタの C と P の CRC と同じ
unsigned int crc16(const uint8_t *p, size_t n);

// ポートを待って開き、合図の行 "MON" を送って "MON ok" を受ける。
// port が空なら VID 1209、PID 0002 の機器を探す。wait_s 秒のうちにポートが現れなければ 0
int mon_connect(const char *port, unsigned int wait_s, char *used, size_t size);
void mon_close(void);

// 命令の行を送り、答えの行 (命令の文字か "E " で始まる行) を resp に入れる。成功で 1
int mon_cmd(const char *cmd, char *resp, size_t size, unsigned int timeout_ms);

int mon_get_info(struct mon_info *mi);
// [adr, adr + len) が書いてよい範囲のどれかに入っているか
int mon_in_window(const struct mon_info *mi, unsigned int adr, unsigned int len);

int mon_crc(unsigned int adr, unsigned int len, unsigned int *crc);

// R で読む。adr と len は 0x100 の倍数。progress が 1 なら 64KB ごとに進み具合を表示する
int mon_read(unsigned int adr, unsigned int len, uint8_t *buf, int progress);

// S でセクタを消去する。守る範囲の外を指定するとモニタが guard と答え、0 を返す
int mon_erase(unsigned int adr);

// L と P で 1 ページ (256 バイト) を書く。0xFF だけのページは書かずに 1 を返す
int mon_prog_page(unsigned int adr, const uint8_t *data);

// Q。答えを受けたら 1
int mon_reset(void);

#endif
