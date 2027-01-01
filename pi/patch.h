// patch.h - 差分のファイル (.jlp、tools/mkpatch.pl が作る) を読み、確かめ、当てる (2026/12/29)
//
// 形式は docs/pi-firstwrite.md の 4 節。数は小さい桁が先。
#ifndef PATCH_H
#define PATCH_H

#include <stddef.h>
#include <stdint.h>

#define PATCH_FLASH   0x80000u
#define PATCH_SECT    0x1000u
#define PATCH_NSECT   (PATCH_FLASH / PATCH_SECT)
#define PATCH_MAXMASK 8

typedef struct {
    uint32_t lo, hi;                // [lo, hi)
} patch_range_t;

typedef struct {
    uint32_t adr;                   // セクタの先頭
    uint16_t crc_orig;              // 元の中身の CRC-16 (ローダの CRC 命令と同じ)
    uint16_t crc_new;               // 新しい中身の CRC-16
    uint16_t nops;
    const uint8_t *ops;             // 命令の並び
} patch_sector_t;

typedef struct {
    uint8_t *buf;                   // ファイルの全体
    size_t len;
    uint8_t sha_orig[32];           // 元の像 (除く範囲を 0xFF) の SHA-256
    uint8_t sha_new[32];            // 新しい像 (同じ) の SHA-256
    uint32_t crc_orig[PATCH_NSECT]; // 元の像のセクタごとの CRC32 (除く範囲を 0xFF)
    uint16_t chipkey;
    uint32_t encbase, enc, enclen;  // 暗号の基準、暗号化された範囲
    int nmask;
    patch_range_t mask[PATCH_MAXMASK];
    uint8_t map[16];                // 書くセクタの表 (バイト j のビット b = セクタ 8 x j + b)
    const uint8_t *loader;
    uint32_t loader_len;            // 4 の倍数に切り上げた長さ (送るのはこの長さ)
    int nsec;
    patch_sector_t sec[PATCH_NSECT];
} patch_t;

// ファイルを読み、形式と中身の整合を確かめる。失敗したら理由を err に入れて 0
int patch_load(const char *path, patch_t *p, char *err, size_t errlen);
void patch_free(patch_t *p);

// 除く範囲を 0xFF にした写しを out に作る
void patch_masked(const patch_t *p, const uint8_t *img, uint8_t *out);

// 像がもう新しい像か (除く範囲を除いて)
int patch_is_new(const patch_t *p, const uint8_t *img);

// 像が元の像 (dump1.bin) と同じか (除く範囲を除いて)。違えば違うセクタを表示して 0
int patch_check_orig(const patch_t *p, const uint8_t *img);

// 像 img (512KB) に差分を当てて out (512KB) を作り、新しい CRC と SHA-256 を確かめる。失敗したら表示して 0
int patch_apply(const patch_t *p, const uint8_t *img, uint8_t *out);

// 像の 2 つの範囲が同じか (除く範囲だけを比べる。restore で同じ台かを確かめる)
int patch_same_unit(const patch_t *p, const uint8_t *a, const uint8_t *b);

uint32_t crc32_buf(const uint8_t *d, size_t n);

#endif
