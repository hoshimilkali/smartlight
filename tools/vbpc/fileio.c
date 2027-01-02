// fileio.c - vbpc のファイルの形式 (2026/12/26)
//
// 読む:
//   .bin   そのまま base の番地から置く
//   .hex   Intel HEX。レコードの種類 00 (データ)、01 (終わり)、02 (拡張セグメント番地、値 << 4)、04 (拡張リニア番地、値 << 16) を使い、
//          03 と 05 (開始番地) は無視する。各行のチェックサム (全バイトの和の下位 8 ビットが 0) を確かめる
//   .srec  Motorola S-record。S1 (番地 2 バイト)、S2 (3 バイト)、S3 (4 バイト) をデータとし、S0、S5、S6、S7、S8、S9 は無視する。
//          チェックサム (数、番地、データの和の下位 8 ビットの 1 の補数) を確かめる
//   .img   mkwrimg.pl の像 (docs/loader-protocol.md の 6 節): "JLWI"、版 (2)、セクタの数 (2)、Flash の大きさ (4)、予約 (2)、
//          頭書きの CRC (2、先頭 14 バイトと表の CRC-16/CCITT-FALSE)、表 (16 バイト x 数: 番地 4、元の CRC 2、新しい CRC 2、
//          データの位置 4、予約 4)、データ (4KB x 数)。数はリトルエンディアン
// 書く (read の保存): .bin、.hex (1 行 32 バイト、上位 16 ビットが変わるたびに 04 のレコード)、.srec (S0、S2 を 32 バイトずつ、S8)

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "fileio.h"
#include "../../pi/lang.h"

static int ends_with(const char *s, const char *suf) {
    size_t n = strlen(s), m = strlen(suf);
    size_t i;

    if (n < m) {
        return 0;
    }
    for (i = 0; i < m; i++) {
        int a = s[n - m + i], b = suf[i];
        if (a >= 'A' && a <= 'Z') {
            a += 'a' - 'A';
        }
        if (a != b) {
            return 0;
        }
    }
    return 1;
}

enum ffmt ffmt_from_name(const char *path) {
    if (ends_with(path, ".hex") || ends_with(path, ".ihex") || ends_with(path, ".ihx")) {
        return F_HEX;
    }
    if (ends_with(path, ".srec") || ends_with(path, ".s19") || ends_with(path, ".s28") || ends_with(path, ".s37") ||
        ends_with(path, ".mot")) {
        return F_SREC;
    }
    if (ends_with(path, ".img")) {
        return F_IMG;
    }
    return F_BIN;
}

enum ffmt ffmt_from_word(const char *w) {
    if (strcmp(w, "bin") == 0) {
        return F_BIN;
    }
    if (strcmp(w, "hex") == 0 || strcmp(w, "ihex") == 0) {
        return F_HEX;
    }
    if (strcmp(w, "srec") == 0) {
        return F_SREC;
    }
    if (strcmp(w, "img") == 0) {
        return F_IMG;
    }
    return F_AUTO;
}

// ファイル全体を読む (*n にバイト数)。失敗で NULL
static uint8_t *read_all(const char *path, size_t *n) {
    FILE *f = fopen(path, "rb");
    uint8_t *b;
    long sz;

    if (f == NULL) {
        fprintf(stderr, TR("[ERROR] cannot open %s\n", "[ERROR] %s を開けません\n"), path);
        return NULL;
    }
    fseek(f, 0, SEEK_END);
    sz = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (sz < 0 || sz > 64L * 1024 * 1024) {
        fclose(f);
        fprintf(stderr, TR("[ERROR] %s: bad size\n", "[ERROR] %s: サイズが正しくありません\n"), path);
        return NULL;
    }
    b = malloc((size_t)sz + 1);
    if (b == NULL || fread(b, 1, (size_t)sz, f) != (size_t)sz) {
        fclose(f);
        free(b);
        fprintf(stderr, TR("[ERROR] cannot read %s\n", "[ERROR] %s を読み込めません\n"), path);
        return NULL;
    }
    fclose(f);
    b[sz] = 0;
    *n = (size_t)sz;
    return b;
}

static int hexv(int c) {
    if (c >= '0' && c <= '9') {
        return c - '0';
    }
    if (c >= 'a' && c <= 'f') {
        return c - 'a' + 10;
    }
    if (c >= 'A' && c <= 'F') {
        return c - 'A' + 10;
    }
    return -1;
}

// 16 進の 2 桁を 1 バイトにする。だめなら -1
static int hex2(const char *s) {
    int h = hexv((unsigned char)s[0]), l;

    if (h < 0) {
        return -1;
    }
    l = hexv((unsigned char)s[1]);
    if (l < 0) {
        return -1;
    }
    return h * 16 + l;
}

// 1 バイトを置く。512KB の外なら 0
static int put(struct fimage *im, unsigned long a, uint8_t v, const char *path, int ln) {
    if (a >= FLASH_SIZE) {
        fprintf(stderr, TR("[ERROR] %s:%d: address 0x%lX is outside the 512KB flash\n", "[ERROR] %s:%d: アドレス 0x%lX が 512KB の Flash の外にあります\n"), path, ln, a);
        return 0;
    }
    im->data[a] = v;
    im->mask[a] = 1;
    return 1;
}

// 行に切り分けて 1 行ずつ fn に渡す
typedef int (*line_fn)(struct fimage *im, const char *s, size_t n, const char *path, int ln, unsigned long *st, int *end);

static int each_line(struct fimage *im, uint8_t *b, size_t n, const char *path, line_fn fn) {
    size_t i = 0;
    int ln = 0, end = 0;
    unsigned long st = 0;   // Intel HEX の上位の番地

    while (i < n && !end) {
        size_t j = i, m;
        while (j < n && b[j] != '\n') {
            j++;
        }
        m = j - i;
        while (m > 0 && (b[i + m - 1] == '\r' || b[i + m - 1] == ' ' || b[i + m - 1] == '\t')) {
            m--;
        }
        ln++;
        if (m > 0 && !fn(im, (const char *)b + i, m, path, ln, &st, &end)) {
            return 0;
        }
        i = j + 1;
    }
    return 1;
}

static int hex_line(struct fimage *im, const char *s, size_t n, const char *path, int ln, unsigned long *st, int *end) {
    uint8_t r[300];
    size_t k, nb;
    unsigned int sum = 0, len, adr, type;

    if (s[0] != ':' || (n - 1) % 2 != 0 || (n - 1) / 2 < 5 || (n - 1) / 2 > sizeof(r)) {
        fprintf(stderr, TR("[ERROR] %s:%d: not an Intel HEX record\n", "[ERROR] %s:%d: Intel HEX のレコードではありません\n"), path, ln);
        return 0;
    }
    nb = (n - 1) / 2;
    for (k = 0; k < nb; k++) {
        int v = hex2(s + 1 + 2 * k);
        if (v < 0) {
            fprintf(stderr, TR("[ERROR] %s:%d: bad hex digit\n", "[ERROR] %s:%d: 16 進の数字が正しくありません\n"), path, ln);
            return 0;
        }
        r[k] = (uint8_t)v;
        sum += (unsigned int)v;
    }
    len = r[0];
    adr = ((unsigned int)r[1] << 8) | r[2];
    type = r[3];
    if (nb != len + 5u || (sum & 0xFFu) != 0) {
        fprintf(stderr, TR("[ERROR] %s:%d: bad length or checksum\n", "[ERROR] %s:%d: 長さかチェックサムが正しくありません\n"), path, ln);
        return 0;
    }
    switch (type) {
    case 0x00:
        for (k = 0; k < len; k++) {
            if (!put(im, *st + adr + k, r[4 + k], path, ln)) {
                return 0;
            }
        }
        return 1;
    case 0x01:
        *end = 1;
        return 1;
    case 0x02:
        *st = (((unsigned long)r[4] << 8) | r[5]) << 4;
        return 1;
    case 0x04:
        *st = (((unsigned long)r[4] << 8) | r[5]) << 16;
        return 1;
    case 0x03:
    case 0x05:
        return 1;
    default:
        fprintf(stderr, TR("[ERROR] %s:%d: unknown record type %02X\n", "[ERROR] %s:%d: 不明なレコードの種類 %02X です\n"), path, ln, type);
        return 0;
    }
}

static int srec_line(struct fimage *im, const char *s, size_t n, const char *path, int ln, unsigned long *st, int *end) {
    uint8_t r[300];
    size_t k, nb;
    unsigned int sum = 0, al;
    unsigned long adr = 0;

    (void)st;
    (void)end;
    if (s[0] != 'S' || n < 4 || (n - 2) % 2 != 0 || (n - 2) / 2 > sizeof(r)) {
        fprintf(stderr, TR("[ERROR] %s:%d: not an S-record\n", "[ERROR] %s:%d: S-record ではありません\n"), path, ln);
        return 0;
    }
    nb = (n - 2) / 2;
    for (k = 0; k < nb; k++) {
        int v = hex2(s + 2 + 2 * k);
        if (v < 0) {
            fprintf(stderr, TR("[ERROR] %s:%d: bad hex digit\n", "[ERROR] %s:%d: 16 進の数字が正しくありません\n"), path, ln);
            return 0;
        }
        r[k] = (uint8_t)v;
        if (k + 1 < nb) {
            sum += (unsigned int)v;     // 数、番地、データの和 (最後のチェックサムは除く)
        }
    }
    if (nb != (size_t)r[0] + 1u || ((~sum) & 0xFFu) != r[nb - 1]) {
        fprintf(stderr, TR("[ERROR] %s:%d: bad length or checksum\n", "[ERROR] %s:%d: 長さかチェックサムが正しくありません\n"), path, ln);
        return 0;
    }
    switch (s[1]) {
    case '1':
        al = 2;
        break;
    case '2':
        al = 3;
        break;
    case '3':
        al = 4;
        break;
    case '0':
    case '5':
    case '6':
    case '7':
    case '8':
    case '9':
        return 1;
    default:
        fprintf(stderr, TR("[ERROR] %s:%d: unknown record S%c\n", "[ERROR] %s:%d: 不明なレコード S%c です\n"), path, ln, s[1]);
        return 0;
    }
    if (nb < 1u + al + 1u) {
        fprintf(stderr, TR("[ERROR] %s:%d: record too short\n", "[ERROR] %s:%d: レコードが短すぎます\n"), path, ln);
        return 0;
    }
    for (k = 0; k < al; k++) {
        adr = (adr << 8) | r[1 + k];
    }
    for (k = 1 + al; k + 1 < nb; k++) {
        if (!put(im, adr + (k - 1 - al), r[k], path, ln)) {
            return 0;
        }
    }
    return 1;
}

static unsigned int le16(const uint8_t *p) {
    return (unsigned int)p[0] | ((unsigned int)p[1] << 8);
}

static unsigned long le32(const uint8_t *p) {
    return (unsigned long)p[0] | ((unsigned long)p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

static int load_img(struct fimage *im, const uint8_t *b, size_t n, const char *path) {
    unsigned int ver, cnt, i;
    uint8_t *t;

    if (n < 16 || memcmp(b, "JLWI", 4) != 0) {
        fprintf(stderr, TR("[ERROR] %s: not a JLWI image\n", "[ERROR] %s: JLWI のイメージではありません\n"), path);
        return 0;
    }
    ver = le16(b + 4);
    cnt = le16(b + 6);
    if (ver != 1 || cnt == 0 || cnt > NSECT || n < 16u + 16u * cnt) {
        fprintf(stderr, TR("[ERROR] %s: bad image header (version %u, %u sectors)\n", "[ERROR] %s: イメージのヘッダが正しくありません (バージョン %u、%u セクタ)\n"), path, ver, cnt);
        return 0;
    }
    // 頭書きの CRC は、先頭 14 バイトと表 (16 バイト目から) を続けたものの CRC
    t = malloc(14u + 16u * cnt);
    if (t == NULL) {
        return 0;
    }
    memcpy(t, b, 14);
    memcpy(t + 14, b + 16, 16u * cnt);
    if (crc16(t, 14u + 16u * cnt) != le16(b + 14)) {
        free(t);
        fprintf(stderr, TR("[ERROR] %s: header CRC does not match\n", "[ERROR] %s: ヘッダの CRC が一致しません\n"), path);
        return 0;
    }
    free(t);
    for (i = 0; i < cnt; i++) {
        const uint8_t *e = b + 16 + 16 * i;
        unsigned long adr = le32(e), off = le32(e + 8);
        unsigned int s;
        if ((adr % SECTOR) != 0 || adr >= FLASH_SIZE || off + SECTOR > n) {
            fprintf(stderr, TR("[ERROR] %s: bad table entry %u\n", "[ERROR] %s: テーブルの項目 %u が正しくありません\n"), path, i);
            return 0;
        }
        if (crc16(b + off, SECTOR) != le16(e + 6)) {
            fprintf(stderr, TR("[ERROR] %s: sector 0x%05lX: data CRC does not match the table\n", "[ERROR] %s: セクタ 0x%05lX: データの CRC がテーブルと一致しません\n"), path, adr);
            return 0;
        }
        s = (unsigned int)(adr / SECTOR);
        memcpy(im->data + adr, b + off, SECTOR);
        memset(im->mask + adr, 1, SECTOR);
        im->img_has[s] = 1;
        im->img_old[s] = (uint16_t)le16(e + 4);
        im->img_new[s] = (uint16_t)le16(e + 6);
    }
    im->is_img = 1;
    return 1;
}

int fimage_load(struct fimage *im, const char *path, enum ffmt fmt, unsigned int base) {
    size_t n;
    uint8_t *b;
    int ok = 0;

    memset(im, 0, sizeof(*im));
    memset(im->data, 0xFF, sizeof(im->data));
    if (fmt == F_AUTO) {
        fmt = ffmt_from_name(path);
    }
    b = read_all(path, &n);
    if (b == NULL) {
        return 0;
    }
    switch (fmt) {
    case F_BIN:
        if (n == 0 || (unsigned long)base + n > FLASH_SIZE) {
            fprintf(stderr, TR("[ERROR] %s: 0x%X + 0x%lX bytes does not fit in the 512KB flash\n", "[ERROR] %s: 0x%X + 0x%lX バイトが 512KB の Flash に収まりません\n"), path, base, (unsigned long)n);
        } else {
            memcpy(im->data + base, b, n);
            memset(im->mask + base, 1, n);
            ok = 1;
        }
        break;
    case F_HEX:
        ok = each_line(im, b, n, path, hex_line);
        break;
    case F_SREC:
        ok = each_line(im, b, n, path, srec_line);
        break;
    case F_IMG:
        ok = load_img(im, b, n, path);
        break;
    default:
        break;
    }
    free(b);
    return ok;
}

int file_save(const char *path, enum ffmt fmt, unsigned int adr, unsigned int len, const uint8_t *buf) {
    FILE *f;
    unsigned int i, k;
    int ok = 1;

    if (fmt == F_AUTO) {
        fmt = ffmt_from_name(path);
    }
    if (fmt == F_IMG) {
        fprintf(stderr, TR("[ERROR] read cannot write a JLWI image (use mkwrimg.pl)\n", "[ERROR] read では JLWI のイメージを作成できません (mkwrimg.pl を使ってください)\n"));
        return 0;
    }
    f = fopen(path, fmt == F_BIN ? "wb" : "w");
    if (f == NULL) {
        fprintf(stderr, TR("[ERROR] cannot create %s\n", "[ERROR] %s を作成できません\n"), path);
        return 0;
    }
    if (fmt == F_BIN) {
        ok = fwrite(buf, 1, len, f) == len;
    } else if (fmt == F_HEX) {
        unsigned int hi = 0xFFFFFFFFu;
        for (i = 0; i < len; i += 32) {
            unsigned int a = adr + i, n = len - i < 32 ? len - i : 32, sum;
            if ((a >> 16) != hi) {
                hi = a >> 16;
                sum = 2 + 4 + (hi >> 8) + (hi & 0xFF);
                fprintf(f, ":02000004%04X%02X\n", hi, (0x100u - (sum & 0xFFu)) & 0xFFu);
            }
            sum = n + ((a >> 8) & 0xFF) + (a & 0xFF);
            fprintf(f, ":%02X%04X00", n, a & 0xFFFFu);
            for (k = 0; k < n; k++) {
                fprintf(f, "%02X", buf[i + k]);
                sum += buf[i + k];
            }
            fprintf(f, "%02X\n", (0x100u - (sum & 0xFFu)) & 0xFFu);
        }
        fprintf(f, ":00000001FF\n");
    } else {
        const char *h = "vbpc";
        unsigned int sum = 3 + (unsigned int)strlen(h);
        fprintf(f, "S0%02X0000", 3 + (unsigned int)strlen(h));
        for (k = 0; h[k]; k++) {
            fprintf(f, "%02X", (unsigned char)h[k]);
            sum += (unsigned char)h[k];
        }
        fprintf(f, "%02X\n", (~sum) & 0xFFu);
        for (i = 0; i < len; i += 32) {
            unsigned int a = adr + i, n = len - i < 32 ? len - i : 32;
            sum = (n + 4) + ((a >> 16) & 0xFF) + ((a >> 8) & 0xFF) + (a & 0xFF);
            fprintf(f, "S2%02X%06X", n + 4, a);
            for (k = 0; k < n; k++) {
                fprintf(f, "%02X", buf[i + k]);
                sum += buf[i + k];
            }
            fprintf(f, "%02X\n", (~sum) & 0xFFu);
        }
        fprintf(f, "S804000000FB\n");
    }
    if (fclose(f) != 0) {
        ok = 0;
    }
    if (!ok) {
        fprintf(stderr, TR("[ERROR] write to %s failed\n", "[ERROR] %s への書き込みに失敗しました\n"), path);
    }
    return ok;
}
