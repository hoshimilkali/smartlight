// fileio.h - jlmon が読み書きするファイルの形式 (.bin、Intel HEX、S-record、mkwrimg.pl の像) (2026/12/26)
#ifndef FILEIO_H
#define FILEIO_H

#include <stdint.h>
#include "mon.h"

enum ffmt { F_AUTO, F_BIN, F_HEX, F_SREC, F_IMG };

// 読んだファイルの中身。番地は Flash の番地 (0-0x7FFFF)。mask[a] が 1 のバイトだけがファイルで決まっている
struct fimage {
    uint8_t data[FLASH_SIZE];
    uint8_t mask[FLASH_SIZE];
    int is_img;                     // mkwrimg.pl の像 (JLWI) なら 1
    uint8_t img_has[NSECT];         // 像に入っているセクタ
    uint16_t img_old[NSECT];        // 像の元の CRC (いまの中身がこれか新しい CRC でなければ書かない)
    uint16_t img_new[NSECT];        // 像の新しい CRC
};

// 拡張子から形式を決める (.bin、.hex/.ihex/.ihx、.srec/.s19/.s28/.s37/.mot、.img)。分からなければ F_BIN
enum ffmt ffmt_from_name(const char *path);
// "bin"、"hex"、"srec"、"img" から形式を決める。分からなければ F_AUTO
enum ffmt ffmt_from_word(const char *w);

// ファイルを読む。base は .bin を置く番地 (ほかの形式ではファイルの中の番地を使う)。成功で 1
int fimage_load(struct fimage *im, const char *path, enum ffmt fmt, unsigned int base);

// buf の len バイト (Flash の番地 adr から) を書く。成功で 1
int file_save(const char *path, enum ffmt fmt, unsigned int adr, unsigned int len, const uint8_t *buf);

#endif
