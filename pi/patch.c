// patch.c - 差分のファイル (.jlp) を読み、確かめ、当てる (2026/12/29)
//
// 形式は docs/pi-firstwrite.md の 4 節 (tools/mkpatch.pl と組)。
// 当て方: 新しいセクタ = ターゲットから読んだそのセクタに、命令を順に当てたもの。
//   LIT (1): 値をそのまま置く
//   COPY (2): P (読んだ像の暗号の範囲を復号したもの) の番地から写す
//   FILL (3): 同じ値で埋める
#include "patch.h"
#include "sha256.h"
#include "lang.h"
#include "../User/jlisp.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HDR_LEN 612u

static uint16_t rd16(const uint8_t *p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}

static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint32_t crc32_buf(const uint8_t *d, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    size_t i;
    int k;

    for (i = 0; i < n; i++) {
        c ^= d[i];
        for (k = 0; k < 8; k++) c = (c & 1u) ? (0xEDB88320u ^ (c >> 1)) : (c >> 1);
    }
    return c ^ 0xFFFFFFFFu;
}

// アプリの領域の暗号化と復号 (XOR なので同じ処理)。tools/relmodel.pl の sfc と同じ:
// 32 バイトのブロックごとに鍵 = chipkey ^ ((ブロック - 基準) >> 2)、1 バイトごとに下位 8 ビットで XOR し、
// 鍵を CRC-16 の多項式 0x1021 で 1 ビット進める
static void sfc(uint8_t *d, uint32_t from, uint32_t len, uint32_t chipkey, uint32_t base) {
    uint32_t end = from + len;
    uint32_t blk = base + ((from - base) / 32u) * 32u;
    uint32_t a;

    for (; blk < end; blk += 32u) {
        uint32_t key = (chipkey ^ ((blk - base) >> 2)) & 0xFFFFu;

        for (a = blk; a < blk + 32u; a++) {
            if (a >= from && a < end) d[a] ^= (uint8_t)key;
            key = ((key << 1) ^ ((key & 0x8000u) ? 0x1021u : 0u)) & 0xFFFFu;
        }
    }
}

static int fail(char *err, size_t errlen, const char *fmt, ...) {
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(err, errlen, fmt, ap);
    va_end(ap);
    return 0;
}

static int map_bit(const uint8_t map[16], uint32_t s) {
    return (map[s >> 3] >> (s & 7u)) & 1u;
}

int patch_load(const char *path, patch_t *p, char *err, size_t errlen) {
    FILE *f;
    long n;
    const uint8_t *b;
    const uint8_t *q;
    const uint8_t *end;
    uint32_t i;
    int j;
    int bits = 0;

    memset(p, 0, sizeof *p);
    f = fopen(path, "rb");
    if (!f) return fail(err, errlen, TR("cannot open the patch file", "差分ファイルを開けません"));
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n < (long)HDR_LEN + 20 || n > 1024L * 1024L) {
        fclose(f);
        return fail(err, errlen, TR("bad patch file size %u", "差分ファイルのサイズ %u が正しくありません"), (uint32_t)n);
    }
    p->buf = malloc((size_t)n);
    p->len = (size_t)n;
    if (!p->buf || fread(p->buf, 1, p->len, f) != p->len) {
        fclose(f);
        return fail(err, errlen, TR("cannot read the patch file", "差分ファイルを読み込めません"));
    }
    fclose(f);
    b = p->buf;
    end = b + p->len - 4;
    if (memcmp(b, "JLPT", 4) != 0) return fail(err, errlen, TR("not a JLPT file", "JLPT のファイルではありません"));
    if (crc32_buf(b, p->len - 4) != rd32(end)) return fail(err, errlen, TR("patch file CRC mismatch", "差分ファイルの CRC が一致しません"));
    if (rd16(b + 4) != 1) return fail(err, errlen, TR("unknown patch version %u", "不明な差分ファイルのバージョン %u です"), rd16(b + 4));
    if (rd32(b + 8) != PATCH_FLASH) return fail(err, errlen, TR("flash size 0x%X is not 512KB", "Flash のサイズ 0x%X が 512KB ではありません"), rd32(b + 8));
    memcpy(p->sha_orig, b + 12, 32);
    memcpy(p->sha_new, b + 44, 32);
    for (i = 0; i < PATCH_NSECT; i++) p->crc_orig[i] = rd32(b + 76 + 4 * i);
    p->chipkey = rd16(b + 588);
    p->encbase = rd32(b + 592);
    p->enc = rd32(b + 596);
    p->enclen = rd32(b + 600);
    if (p->enc < p->encbase || p->enc + p->enclen > PATCH_FLASH) return fail(err, errlen, TR("bad encrypted range", "エンクリプトの範囲が正しくありません"));
    p->nmask = rd16(b + 604);
    p->nsec = rd16(b + 606);
    p->loader_len = rd32(b + 608);
    if (p->nmask > PATCH_MAXMASK) return fail(err, errlen, TR("too many masks (%u)", "除外範囲が多すぎます (%u)"), (uint32_t)p->nmask);
    if (p->nsec < 1 || p->nsec > (int)PATCH_NSECT) return fail(err, errlen, TR("bad sector count %u", "セクタ数 %u が正しくありません"), (uint32_t)p->nsec);
    if (p->loader_len == 0 || p->loader_len >= 0x900u) return fail(err, errlen, TR("bad loader size %u", "ローダのサイズ %u が正しくありません"), p->loader_len);
    q = b + HDR_LEN;
    for (j = 0; j < p->nmask; j++) {
        p->mask[j].lo = rd32(q);
        p->mask[j].hi = rd32(q + 4);
        if (p->mask[j].lo >= p->mask[j].hi || p->mask[j].hi > PATCH_FLASH) return fail(err, errlen, TR("bad mask %u", "除外範囲 %u が正しくありません"), (uint32_t)j);
        q += 8;
    }
    memcpy(p->map, q, 16);
    q += 16;
    p->loader = q;
    p->loader_len = (p->loader_len + 3u) & ~3u;
    q += p->loader_len;
    if (q > end) return fail(err, errlen, TR("patch file truncated (loader)", "差分ファイルが途中で切れています (ローダ)"));
    if (map_bit(p->map, 0)) return fail(err, errlen, TR("sector map includes sector 0", "セクタのテーブルにセクタ 0 が含まれています"));

    for (j = 0; j < p->nsec; j++) {
        patch_sector_t *s = &p->sec[j];
        uint16_t k;

        if (q + 12 > end) return fail(err, errlen, TR("patch file truncated (sector %u)", "差分ファイルが途中で切れています (セクタ %u)"), (uint32_t)j);
        s->adr = rd32(q);
        s->crc_orig = rd16(q + 4);
        s->crc_new = rd16(q + 6);
        s->nops = rd16(q + 8);
        q += 12;
        s->ops = q;
        if (s->adr % PATCH_SECT || s->adr >= PATCH_FLASH) return fail(err, errlen, TR("bad sector address 0x%X", "セクタのアドレス 0x%X が正しくありません"), s->adr);
        if (!map_bit(p->map, s->adr / PATCH_SECT)) return fail(err, errlen, TR("sector 0x%05X is not in the sector map", "セクタ 0x%05X がセクタのテーブルにありません"), s->adr);
        if (j > 0 && s->adr <= p->sec[j - 1].adr) return fail(err, errlen, TR("sectors not in order at 0x%05X", "0x%05X でセクタがアドレス順になっていません"), s->adr);
        for (i = 0; i < (uint32_t)p->nmask; i++) {
            if (s->adr < p->mask[i].hi && s->adr + PATCH_SECT > p->mask[i].lo) {
                return fail(err, errlen, TR("sector 0x%05X overlaps a masked range", "セクタ 0x%05X が除外範囲と重なっています"), s->adr);
            }
        }
        // 命令の長さと範囲を確かめる (当てるときに確かめずに済むように)
        for (k = 0; k < s->nops; k++) {
            uint32_t off, len;

            if (q + 5 > end) return fail(err, errlen, TR("patch file truncated (ops of 0x%05X)", "差分ファイルが途中で切れています (0x%05X の命令)"), s->adr);
            off = rd16(q + 1);
            len = rd16(q + 3);
            if (len == 0 || off + len > PATCH_SECT) return fail(err, errlen, TR("op out of the sector 0x%05X", "命令がセクタ 0x%05X の外に出ています"), s->adr);
            if (q[0] == 1) {
                q += 5 + len;
            } else if (q[0] == 2) {
                if (q + 9 > end || rd32(q + 5) + len > PATCH_FLASH) return fail(err, errlen, TR("bad copy in 0x%05X", "0x%05X のコピー命令が正しくありません"), s->adr);
                q += 9;
            } else if (q[0] == 3) {
                q += 6;
            } else {
                return fail(err, errlen, TR("unknown op %u", "不明な命令 %u です"), q[0]);
            }
            if (q > end) return fail(err, errlen, TR("patch file truncated (ops of 0x%05X)", "差分ファイルが途中で切れています (0x%05X の命令)"), s->adr);
        }
    }
    if (q != end) return fail(err, errlen, TR("%u extra bytes at the end of the patch file", "差分ファイルの末尾に余分な %u バイトがあります"), (uint32_t)(end - q));
    for (i = 0; i < PATCH_NSECT; i++) bits += map_bit(p->map, i);
    if (bits != p->nsec) return fail(err, errlen, TR("sector map has %u bits, but the file has other sector count", "セクタのテーブルのビット数は %u ですが、ファイルのセクタ数と一致しません"), (uint32_t)bits);
    return 1;
}

void patch_free(patch_t *p) {
    free(p->buf);
    p->buf = 0;
}

void patch_masked(const patch_t *p, const uint8_t *img, uint8_t *out) {
    int j;

    memcpy(out, img, PATCH_FLASH);
    for (j = 0; j < p->nmask; j++) memset(out + p->mask[j].lo, 0xFF, p->mask[j].hi - p->mask[j].lo);
}

int patch_is_new(const patch_t *p, const uint8_t *img) {
    uint8_t *m = malloc(PATCH_FLASH);
    uint8_t h[32];

    if (!m) return 0;
    patch_masked(p, img, m);
    sha256(m, PATCH_FLASH, h);
    free(m);
    return memcmp(h, p->sha_new, 32) == 0;
}

int patch_check_orig(const patch_t *p, const uint8_t *img) {
    uint8_t *m = malloc(PATCH_FLASH);
    uint8_t h[32];
    uint32_t i;
    int bad = 0;

    if (!m) return 0;
    patch_masked(p, img, m);
    sha256(m, PATCH_FLASH, h);
    if (memcmp(h, p->sha_orig, 32) == 0) {
        free(m);
        return 1;
    }
    printf(TR("the target is NOT the expected original firmware (SHA-256 differs). Differing sectors:\n", "ターゲットは期待する購入時のファームウェアではありません (SHA-256 が一致しません)。異なるセクタ:\n"));
    for (i = 0; i < PATCH_NSECT; i++) {
        if (crc32_buf(m + i * PATCH_SECT, PATCH_SECT) != p->crc_orig[i]) {
            printf("  0x%05X\n", i * PATCH_SECT);
            bad++;
        }
    }
    printf(TR("%d sectors differ\n", "%d セクタが異なります\n"), bad);
    free(m);
    return 0;
}

int patch_apply(const patch_t *p, const uint8_t *img, uint8_t *out) {
    uint8_t *plain = malloc(PATCH_FLASH);
    uint8_t *m = malloc(PATCH_FLASH);
    uint8_t h[32];
    int j;
    int ok = 1;

    if (!plain || !m) {
        free(plain);
        free(m);
        return 0;
    }
    memcpy(plain, img, PATCH_FLASH);
    sfc(plain, p->enc, p->enclen, p->chipkey, p->encbase);
    memcpy(out, img, PATCH_FLASH);
    for (j = 0; j < p->nsec; j++) {
        const patch_sector_t *s = &p->sec[j];
        uint8_t *d = out + s->adr;
        const uint8_t *q = s->ops;
        uint16_t k;

        if (jl_crc16(0xFFFFu, img + s->adr, PATCH_SECT) != s->crc_orig) {
            printf(TR("sector 0x%05X: the original CRC differs from the patch file\n", "セクタ 0x%05X: 元の CRC が差分ファイルと一致しません\n"), s->adr);
            ok = 0;
            continue;
        }
        for (k = 0; k < s->nops; k++) {
            uint32_t off = rd16(q + 1);
            uint32_t len = rd16(q + 3);

            if (q[0] == 1) {
                memcpy(d + off, q + 5, len);
                q += 5 + len;
            } else if (q[0] == 2) {
                memcpy(d + off, plain + rd32(q + 5), len);
                q += 9;
            } else {
                memset(d + off, q[5], len);
                q += 6;
            }
        }
        if (jl_crc16(0xFFFFu, d, PATCH_SECT) != s->crc_new) {
            printf(TR("sector 0x%05X: the new CRC differs after applying the patch\n", "セクタ 0x%05X: 差分を適用したあとの新しい CRC が一致しません\n"), s->adr);
            ok = 0;
        }
    }
    if (ok) {
        patch_masked(p, out, m);
        sha256(m, PATCH_FLASH, h);
        if (memcmp(h, p->sha_new, 32) != 0) {
            printf(TR("the new image's SHA-256 differs from the patch file\n", "新しいイメージの SHA-256 が差分ファイルと一致しません\n"));
            ok = 0;
        }
    }
    free(plain);
    free(m);
    return ok;
}

int patch_same_unit(const patch_t *p, const uint8_t *a, const uint8_t *b) {
    int j;

    for (j = 0; j < p->nmask; j++) {
        if (memcmp(a + p->mask[j].lo, b + p->mask[j].lo, p->mask[j].hi - p->mask[j].lo) != 0) return 0;
    }
    return 1;
}
