// jldec.c - Jieli BR25 (AC696N) の 512KB の Flash の像の暗号を解く (vbpc decrypt、2027/01/02)
//
// tools/jl_unpack.py の暗号を解く部分を C に書き直したもの。jl_unpack.py は kagaimiq/jl-misctools
// (https://github.com/kagaimiq/jl-misctools、MIT License、Copyright (c) 2023 Andrey Grigoryev (kagaimiq)) の
// firmware/fwunpack_newfw.py と jltech/cipher.py、crc.py、chipkeybin.py の手順を書き直したもの。
// 元のライセンスは次のとおり (MIT License の条件により、著作権の表示と許諾の文をここに残す):
//
// MIT License
//
// Copyright (c) 2023 Andrey Grigoryev (kagaimiq)
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.
//
// 形式の資料は https://kagaimiq.github.io/jielie/datafmt/ (jlfs、newfw、bankcb)。
//
// 解く所 (jl_unpack.py と同じ順):
//   1. 上位の一覧: 0x20 から 32 バイトの項目が続き、どれも鍵 0xFFFF で暗号化されている。index が 0 でない項目が最後
//      - 最初の項目 (uboot) のデータは bankcb: 16 バイトのバンクの頭書きが並び、頭書きとバンクの中身を鍵 0xFFFF で解く
//      - flags 0x81 の "app_dir_head" のデータの番地がアプリの領域の始め (appbase)
//      - "isd_config.ini" のデータの先頭 32 バイトと CRC から chipkey を求める (jl_unpack.py の式)
//   2. アプリの領域: appbase から、SFC の暗号 (32 バイトごとに鍵 = chipkey ^ ((番地 - appbase) >> 2)) を、
//      項目の頭書きと中身の順に解く (jl_unpack.py の iterate の issfc の場合と同じ範囲)
// 暗号化 (vbpc encrypt、2027/01/02、ユーザの指示): 暗号は XOR なので、同じ範囲に同じ鍵をもう一度当てれば元に戻る。
//   範囲と鍵は平文の頭書きから決まるので、解くときは「XOR してから読む」、暗号化するときは「手を付けない平文の写しから読み、
//   元の像に XOR する」。下の関数は、XOR する先 x と読む元 r を分けて受け取る (解くときは x == r)
// 項目の頭書き (32 バイト): CRC-16 (下の 30 バイトの)、データの CRC、offset、size、flags、予約、index、名前 (16 バイト)
#include "jldec.h"
#include "../../pi/lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ENT 256             // 一覧の項目の数の上限 (壊れた像で回り続けないため)

// 鍵 key で size バイトを XOR する。1 バイトごとに下位 8 ビットで XOR し、鍵を CRC-16 の多項式 0x1021 で 1 ビット進める
static void enc(uint8_t *b, uint32_t off, uint32_t size, uint32_t key) {
    uint32_t i;

    key &= 0xFFFFu;
    for (i = 0; i < size; i++) {
        b[off + i] ^= (uint8_t)key;
        key = ((key << 1) ^ ((key & 0x8000u) ? 0x1021u : 0u)) & 0xFFFFu;
    }
}

// SFC の暗号: off から 32 バイトごとに、鍵 = key ^ ((番地 - base) >> 2) で enc する (jl_unpack.py の sfc)
static void sfc(uint8_t *b, uint32_t off, uint32_t size, uint32_t base, uint32_t key) {
    uint32_t i;

    for (i = 0; i < size; i += 32u) {
        enc(b, off + i, size - i < 32u ? size - i : 32u, key ^ ((off + i - base) >> 2));
    }
}

// CRC-16/XMODEM (初期値 0、多項式 0x1021。jl_unpack.py の crc16)
static unsigned int crc16x(const uint8_t *d, uint32_t n) {
    unsigned int c = 0;
    uint32_t i;
    int k;

    for (i = 0; i < n; i++) {
        c ^= (unsigned int)d[i] << 8;
        for (k = 0; k < 8; k++) {
            c = (c & 0x8000u) ? ((c << 1) ^ 0x1021u) & 0xFFFFu : (c << 1) & 0xFFFFu;
        }
    }
    return c;
}

static uint32_t rd16(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t rd32(const uint8_t *p) {
    return rd16(p) | (rd16(p + 2) << 16);
}

static uint32_t align32(uint32_t v) {
    return (v + 31u) & ~31u;
}

struct ent {
    uint32_t offset, size, data_offset;
    unsigned int flags, index;
    char name[17];
};

// off の 32 バイトの項目 (もう解いたもの) を読む。dah = 1 ならデータは頭書きの直後 (アプリの領域)、0 なら offset + database
static int ent_read(const uint8_t *b, uint32_t off, uint32_t database, int dah, struct ent *e, char *err, size_t errlen) {
    if (off + 32u > JLDEC_SIZE) {
        snprintf(err, errlen, TR("entry at 0x%X is outside 512KB", "0x%X の項目が 512KB の外にあります"), off);
        return 0;
    }
    if (crc16x(b + off + 2, 30) != rd16(b + off)) {
        snprintf(err, errlen, TR("entry CRC mismatch at 0x%X (not an encrypted BR25 image, or already decrypted?)", "0x%X の項目の CRC が一致しません (エンクリプトされた BR25 のイメージではないか、すでにデクリプト済みです)"), off);
        return 0;
    }
    e->offset = rd32(b + off + 4);
    e->size = rd32(b + off + 8);
    e->flags = b[off + 12];
    e->index = rd16(b + off + 14);
    memcpy(e->name, b + off + 16, 16);
    e->name[16] = 0;
    e->data_offset = dah ? off + 32u : e->offset + database;
    return 1;
}

// uboot のバンク (bankcb) を解く
static int bankcb(uint8_t *x, const uint8_t *r, uint32_t base, struct jldec_info *inf, char *err, size_t errlen) {
    uint32_t cnt = 1, i;

    for (i = 0; i < cnt; i++) {
        uint32_t h = base + i * 16u, bsz, boff;

        if (h + 16u > JLDEC_SIZE || i >= MAX_ENT) {
            snprintf(err, errlen, TR("bank header %u at 0x%X is bad", "バンクのヘッダ %u (0x%X) が正しくありません"), i, h);
            return 0;
        }
        enc(x, h, 16, 0xFFFFu);
        if (crc16x(r + h, 14) != rd16(r + h + 14)) {
            snprintf(err, errlen, TR("bank %u header CRC mismatch at 0x%X", "バンク %u のヘッダの CRC が一致しません (0x%X)"), i, h);
            return 0;
        }
        if (i == 0) {
            cnt = rd16(r + h);          // 最初の頭書きの id がバンクの数
        }
        bsz = rd16(r + h + 2);
        boff = rd32(r + h + 8);
        if (boff > JLDEC_SIZE - base || bsz > JLDEC_SIZE - base - boff) {
            snprintf(err, errlen, TR("bank %u data is outside 512KB", "バンク %u のデータが 512KB の外にあります"), i);
            return 0;
        }
        enc(x, base + boff, bsz, 0xFFFFu);
        inf->nbank++;
    }
    return 1;
}

// isd_config.ini のデータの先頭 32 バイトと CRC から chipkey を求める (jl_unpack.py と同じ式)
static int chipkey_of(const uint8_t *b, uint32_t off, unsigned int *key) {
    const uint8_t *ck = b + off;
    unsigned int t = 0, k = 0;
    int j;

    if (off + 34u > JLDEC_SIZE || crc16x(ck, 32) != rd16(ck + 32)) {
        return 0;
    }
    for (j = 0; j < 16; j++) {
        t += ck[j];
    }
    t &= 0xFFu;
    t = t >= 0xE0u ? 0xAAu : (t <= 0x10u ? 0x55u : t);
    for (j = 0; j < 16; j++) {
        if ((unsigned int)(ck[16 + j] ^ ck[15 - j]) < t) {
            k |= 1u << j;
        }
    }
    *key = k;
    return 1;
}

// x に XOR し、頭書きは r から読む (解くときは x == r で、XOR したあとに読むので平文が読める)
static int walk(uint8_t *x, const uint8_t *r, struct jldec_info *inf, char *err, size_t errlen) {
    struct ent e;
    uint32_t off, dec;
    int have_key = 0, have_app = 0, i, over;

    memset(inf, 0, sizeof(*inf));
    // 1. 上位の一覧
    for (i = 0, off = 32, over = 0; !over; i++, off += 32u) {
        if (i >= MAX_ENT || off + 32u > JLDEC_SIZE) {
            snprintf(err, errlen, TR("the top list has no last entry", "上位の一覧に最後の項目がありません"));
            return 0;
        }
        enc(x, off, 32, 0xFFFFu);
        if (!ent_read(r, off, 0, 0, &e, err, errlen)) {
            return 0;
        }
        over = e.index != 0;
        inf->ntop++;
        if (i == 0) {
            if (!bankcb(x, r, e.data_offset, inf, err, errlen)) {
                return 0;
            }
        } else if (e.flags == 0x81u) {
            if (strcmp(e.name, "app_dir_head") == 0 && !have_app) {
                inf->appbase = e.data_offset;
                have_app = 1;
            }
        } else if (e.flags & 0x10u) {
            // 予約の項目
        } else if (strcmp(e.name, "isd_config.ini") == 0) {
            have_key = chipkey_of(r, e.data_offset, &inf->chipkey);
        }
    }
    if (!have_app || !have_key) {
        snprintf(err, errlen, TR("%s not found in the top list", "上位の一覧に %s がありません"),
                 !have_app ? "app_dir_head" : TR("a valid isd_config.ini key", "正しい isd_config.ini の鍵"));
        return 0;
    }
    // 2. アプリの領域 (jl_unpack.py の iterate(fw, appbase, 0, chipkey, True) と同じ範囲を解く)
    dec = inf->appbase;
    for (i = 0, off = 0, over = 0; !over; i++) {
        uint32_t eo = inf->appbase + off, nx;

        nx = align32(eo + 32u);
        if (i >= MAX_ENT || nx > JLDEC_SIZE) {
            snprintf(err, errlen, TR("the app area list is bad at 0x%X", "アプリ領域の一覧が 0x%X で正しくありません"), eo);
            return 0;
        }
        if (dec < nx) {
            sfc(x, dec, nx - dec, inf->appbase, inf->chipkey);
            dec = nx;
        }
        if (!ent_read(r, eo, inf->appbase, 1, &e, err, errlen)) {
            return 0;
        }
        over = e.index != 0;
        inf->napp++;
        if (e.size < 32u || e.size > JLDEC_SIZE - eo) {
            snprintf(err, errlen, TR("app area entry at 0x%X has a bad size 0x%X", "アプリ領域の 0x%X の項目のサイズ 0x%X が正しくありません"), eo, e.size);
            return 0;
        }
        off += e.size;
        nx = inf->appbase + off;
        if (!over) {
            nx = align32(nx + 32u);
        }
        if (nx > JLDEC_SIZE) {
            snprintf(err, errlen, TR("the app area goes past 512KB", "アプリ領域が 512KB を超えています"));
            return 0;
        }
        if (dec < nx) {
            sfc(x, dec, nx - dec, inf->appbase, inf->chipkey);
            dec = nx;
        }
    }
    return 1;
}

int jl_decrypt(uint8_t *b, struct jldec_info *inf, char *err, size_t errlen) {
    return walk(b, b, inf, err, errlen);
}

// 平文の b (512KB) をその場で暗号化する。平文の写しから範囲を読み、b に XOR する。
// そのあと写しを解き直して元の平文に戻ることを確かめる (戻らなければ 0、b は元の平文に戻す)
int jl_encrypt(uint8_t *b, struct jldec_info *inf, char *err, size_t errlen) {
    uint8_t *plain = malloc(JLDEC_SIZE), *chk = malloc(JLDEC_SIZE);
    struct jldec_info i2;
    int ok = 0;

    if (plain == NULL || chk == NULL) {
        snprintf(err, errlen, "%s", TR("out of memory", "メモリが足りません"));
        goto out;
    }
    memcpy(plain, b, JLDEC_SIZE);
    if (!walk(b, plain, inf, err, errlen)) {
        memcpy(b, plain, JLDEC_SIZE);
        goto out;
    }
    memcpy(chk, b, JLDEC_SIZE);
    if (!jl_decrypt(chk, &i2, err, errlen) || memcmp(chk, plain, JLDEC_SIZE) != 0) {
        if (memcmp(chk, plain, JLDEC_SIZE) != 0) {
            snprintf(err, errlen, "%s", TR("decrypting the result does not give the plain image back", "エンクリプトした結果をデクリプトしても元の平文に戻りません"));
        }
        memcpy(b, plain, JLDEC_SIZE);
        goto out;
    }
    ok = 1;
out:
    free(plain);
    free(chk);
    return ok;
}

// 上位の一覧の最初の項目 (0x20) を見て、暗号化された像 (JL_ENCRYPTED) か、復号済みの像 (JL_PLAIN) かを返す。
// どちらの CRC も合わなければ JL_UNKNOWN (BR25 の像ではない、または壊れている)
int jl_kind(const uint8_t *b) {
    uint8_t h[32];

    if (crc16x(b + 0x22, 30) == rd16(b + 0x20)) {
        return JL_PLAIN;
    }
    memcpy(h, b + 0x20, 32);
    enc(h, 0, 32, 0xFFFFu);
    if (crc16x(h + 2, 30) == rd16(h)) {
        return JL_ENCRYPTED;
    }
    return JL_UNKNOWN;
}
