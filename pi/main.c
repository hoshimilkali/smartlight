// main.c - vbisp: Raspberry Pi の GPIO から ISP で VB6816D (BR25) の Flash を読み書きする (2026/12/29)
//
// 設計は docs/pi-firstwrite.md。買ったばかりの VB6816D に、dump1.bin との差分のファイル (.jlp、tools/mkpatch.pl) だけで
// 最新のファームウェアを書く。元のファームウェアの中身は持たない (ターゲットから読んだものを使う)。
//
// 命令:
//   vbisp [options] check <patch.jlp>             読んで、元の像と同じかと、差分が当たるかを確かめる (書かない)
//   vbisp [options] write <patch.jlp>             確かめてから書き、読み直して照合し、リセットしてアプリを起動する
//   vbisp [options] restore <patch.jlp> <backup>  書くセクタだけを、その台の控え (write のときに残したもの) に戻す
//   vbisp [options] read <patch.jlp> <out.bin>    512KB を読んで保存する (ローダは差分のファイルのものを使う)
//   vbisp apply <patch.jlp> <in.bin> <out.bin>    ターゲットにつながず、像のファイルに差分を当てる (試験用)
//   vbisp info <patch.jlp>                        差分のファイルの中身を表示する
//
// 安全のため (CLAUDE.md の「安全上の注意」):
//   - 書くのは差分のファイルのセクタだけで、ローダも同じ表のセクタにしか 0x02 と 0x20 を送らない (ローダの MAP と照らし合わせる)
//   - 書く前に 512KB を 2 回読んで一致を確かめ、元の像の SHA-256 と比べる。違えば何も書かない
//   - セクタごとに、いまの CRC が元の CRC と違えば止める。書いたあとは新しい CRC を確かめ、最後に 512KB を読み直して照合する
//   - 状態レジスタは書かない。保護のビットが立っていれば止める
//   - 読んだ中身を backup_<BTIF>_<時刻>.bin に残す。元の像と確かめたら、<backup-dir>/backup.bin が無ければ作る
//     (上書きしない。fsync と読み戻しの照合つき。作れなければ書かない) (2026/12/31)
#include "hal.h"
#include "isp.h"
#include "patch.h"
#include "../User/jlisp.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#ifdef _WIN32
#include <io.h>                 // hal_none で apply と info を試す Windows のビルド用
#define fsync _commit
#else
#include <unistd.h>
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

// 通信の誤りでやり直す回数 (命令ごと)。2026/12/30 に 8 から 64 にした: Pi 3 では PROG (約 2100 記号) の約 7 割が
// 命令の誤り (ローダは CRC を確かめてから実行するので、何も書いていない) になり、8 回続けて誤る確率が 1 ページで約 5% あり、
// 272 ページの書き込みが 0x63000 で止まった (r5.log)。やり直しにかかるのは時間だけ (1 回約 40ms)
#define RETRY_MAX   64
#define SECT_TRIES  3           // セクタの書き込みをやり直す回数
#define ENTER_TRIES 5           // ISP に入ってローダを起動するまでを、電源の切り直しからやり直す回数 (チャタリングなど)
#define READ_TIMES  4           // 2 回続けて一致するまで読む上限

typedef struct {
    isp_pins_t pins;
    uint32_t clk_hz;            // 応答のクロック
    int clk_set;                // --clk を指定した (bench はそのクロックだけで読む)
    uint32_t timeout_s;         // ISP に入るのを待つ時間
    uint32_t sym_tol_us;        // 記号の LOW の許容 (0 = 見ない)
    uint32_t ts_us;             // 命令の記号の「短」と「長」の LOW (us)
    uint32_t tl_us;
    const char *backup_dir;
    int dry;
    int force;
    int dp_push;                // ローダの通信の間、D+ の HIGH を Pi が駆動する
    int diag;                   // 応答の CRC の誤りを、読み直した正しいデータと比べて表示する
} opts_t;

static opts_t g_o;
static uint32_t g_retries;
static uint64_t g_tm[5];        // read_all の段階ごとの時間 (ns)。0-3 は jl_tm と同じ、4 = 誤ったあとの jl_resync
static uint8_t g_bad[256];      // --diag: CRC が合わなかった応答のデータ
static int g_have_bad;

// ---- 進み具合の . (2027/01/01) ----
// 読み出しは 16KB ごと、書き込みはページ (256 バイト) ごとに . を出し、止まっていないことを示す。
// tee に通しても見えるよう、毎回 fflush する。途中で再試行などの行を出すときは dot_break で改行し、
// そのあとの . は行の頭に見出し (例: "read 1:") を付け直してから続ける
static char g_dot_label[32];    // いまの見出し。空なら . の表示中ではない
static int g_dot_open;          // 見出しで始めた行が開いている (まだ改行していない)

static void dot_begin(const char *label) {
    snprintf(g_dot_label, sizeof g_dot_label, "%s", label);
    printf("%s ", g_dot_label);
    g_dot_open = 1;
    fflush(stdout);
}

static void dot(void) {
    if (!g_dot_label[0]) return;
    if (!g_dot_open) {
        printf("%s ", g_dot_label);
        g_dot_open = 1;
    }
    putchar('.');
    fflush(stdout);
}

// 再試行などの行を出す前に呼ぶ。開いている行を閉じる
static void dot_break(void) {
    if (g_dot_open) {
        putchar('\n');
        g_dot_open = 0;
    }
}

// . を終える。続けて同じ行に結果を出せるようにする (呼び出し側が " ...\n" を出す)。
// 再試行で行が閉じていたら、見出しを付け直す。stop が 1 なら、行を閉じて終える (誤りで止めるとき)
static void dot_end(int stop) {
    if (stop) {
        dot_break();
    } else if (g_dot_label[0] && !g_dot_open) {
        printf("%s", g_dot_label);
    }
    g_dot_label[0] = 0;
    g_dot_open = 0;
}

static int bit_at(const uint8_t *d, uint32_t k) {
    return (d[k >> 3] >> (7u - (k & 7u))) & 1;
}

// --diag: 誤った応答 bad と正しいデータ good を比べる。最初に違うビットから後ろが、1 ビット遅れているか
// (ローダが立ち下がりを 1 回取りこぼし、同じビットを 2 回読んだ)、1 ビット進んでいるか (ローダが余分な立ち下がりを
// 数えた)、どちらでもないか (反転) を表示する (2026/12/30 に、遅れと進みの説明が逆だったのを直した)
static void diag_print(uint32_t adr, const uint8_t *bad, const uint8_t *good, uint32_t n) {
    uint32_t nb = n * 8u;
    uint32_t first = nb;
    uint32_t k;
    uint32_t flips = 0;
    int late = 1;
    int early = 1;

    dot_break();
    for (k = 0; k < nb; k++) {
        if (bit_at(bad, k) != bit_at(good, k)) {
            if (first == nb) first = k;
            flips++;
        }
    }
    if (first == nb) {
        printf("diag 0x%05X: data same (the error was in the header or CRC)\n", adr);
        return;
    }
    for (k = first + 1; k < nb; k++) {
        if (bit_at(bad, k) != bit_at(good, k - 1)) late = 0;
        if (k + 1 < nb && bit_at(bad, k) != bit_at(good, k + 1)) early = 0;
    }
    printf("diag 0x%05X: first bad bit %u (byte %u), %u bits differ, %s\n", adr, first, first / 8u, flips,
           late ? "then 1 bit LATE (the loader missed an edge)" : early ? "then 1 bit EARLY (the loader saw an extra edge)" : "not a shift (bit flips)");
}

// ---- ローダの命令 (通信の誤りならやり直す) ----

// 通信の誤り (ドングル側の誤りと、ローダがフレームを受け損ねた結果) か。GUARD、PROT などはやり直さない
static int retryable(int r) {
    return r < 0 || r == JL_ST_SYNC || r == JL_ST_MAGIC || r == JL_ST_LEN || r == JL_ST_CRC;
}

static int recover(int r, const char *what, uint32_t adr) {
    uint64_t t0;
    int k;

    g_retries++;
    dot_break();
    printf("%s 0x%05X: %s, retry\n", what, adr, jl_status_name(r));
    t0 = hal_ns();
    k = jl_resync(4000);
    g_tm[4] += hal_ns() - t0;
    if (k < 0) {
        printf("cannot resync with the loader\n");
        return 0;
    }
    return 1;
}

static int x_read(uint32_t adr, uint8_t *buf, uint16_t n) {
    int r = 0;
    int i;

    for (i = 0; i < RETRY_MAX; i++) {
        r = jl_read(adr, buf, n);
        if (g_o.diag && r == JL_E_RESP_CRC && n == 256) {
            memcpy(g_bad, buf, 256);
            g_have_bad = 1;
        }
        if (r == JL_ST_OK && g_have_bad) {
            diag_print(adr, g_bad, buf, n);
            g_have_bad = 0;
        }
        if (!retryable(r) || !recover(r, "READ", adr)) break;
    }
    g_have_bad = 0;
    return r;
}

static int x_crc(uint32_t adr, uint16_t *crc) {
    int r = 0;
    int i;

    for (i = 0; i < RETRY_MAX; i++) {
        r = jl_flash_crc(adr, PATCH_SECT, crc);
        if (!retryable(r) || !recover(r, "CRC", adr)) break;
    }
    return r;
}

// ERASE と PROG は、応答だけを受け損ねたときにやり直しても害は無い (消去はもう一度消すだけ、
// 同じページに同じ値を書くのはビットを 0 にするだけなので同じ値になる)
static int x_erase(uint32_t adr) {
    uint16_t polls;
    int r = 0;
    int i;

    for (i = 0; i < RETRY_MAX; i++) {
        r = jl_erase(adr, &polls);
        if (!retryable(r) || !recover(r, "ERASE", adr)) break;
    }
    return r;
}

static int x_prog(uint32_t adr, const uint8_t *page) {
    uint16_t polls;
    uint16_t mism;
    int r = 0;
    int i;

    for (i = 0; i < RETRY_MAX; i++) {
        r = jl_prog(adr, page, &polls, &mism);
        if (!retryable(r) || !recover(r, "PROG", adr)) break;
    }
    return r;
}

// ---- 接続 ----

// ISP に入ってローダを起動し、準備完了まで待つ (1 回分)。失敗したら線を放して 0 を返す
static int enter_once(const patch_t *p) {
    if (!isp_enter(g_o.timeout_s * 1000u)) {
        isp_release();
        return 0;
    }
    if (!isp_load_start(p->loader, p->loader_len)) {
        isp_release();
        return 0;
    }
    jl_init();
    jl_cfg.ts_us = g_o.ts_us;
    jl_cfg.tl_us = g_o.tl_us;
    jl_cfg.th_us = 10;
    jl_cfg.clk_hz = g_o.clk_hz;
    jl_cfg.ready_delay_us = 100;
    jl_cfg.sym_tol_us = g_o.sym_tol_us;
    if (!jl_wait_ready(3000)) {
        printf("loader not ready\n");
        isp_release();
        return 0;
    }
    return 1;
}

// ISP に入ってローダを起動し、INFO と MAP を確かめる
static int session_start(const patch_t *p) {
    uint8_t info[16];
    uint8_t map[16];
    int r;
    int j;
    int n;

    if (!hal_open()) return 0;
    hal_realtime();
    {
        // 時刻の読み取りの速さ (clock_gettime が vDSO でなく OS の呼び出しなら 1us 近くかかり、記号の長さがずれる)
        uint64_t a = hal_ns();
        uint64_t b;
        int k;

        for (k = 0; k < 1000; k++) (void)hal_ns();
        b = hal_ns();
        printf("clock read takes %u ns\n", (uint32_t)((b - a) / 1000u));
    }
    isp_setup(&g_o.pins);
    // 電源のスイッチのチャタリングで、チップ ID のあとにターゲットがリセットされ、ローダが起動しないことがある
    // (2026/12/31、mypi2/chat.log の "loader not running")。0x1E の誤り (回り込み) も電源を切り直せば直る。
    // ここまでは Flash の命令を送らないので、失敗したら電源の切り直しから ENTER_TRIES 回までやり直す。
    // isp_release が hal_close を呼ぶので、2 回目からは hal_open し直す
    for (n = 1;; n++) {
        if (enter_once(p)) break;
        if (n >= ENTER_TRIES) {
            printf("could not start the loader after %d tries\n", n);
            return 0;
        }
        printf("try again (%d of %d): power the target off and on again\n", n + 1, ENTER_TRIES);
        if (!hal_open()) return 0;
    }
    if (g_o.dp_push) {
        isp_dp_push(1);
        printf("D+ is driven push-pull from now on (--dp-push)\n");
    }
    // INFO と MAP も READ と同じく、誤ったら同期を戻してやり直す (2026/12/30、c3.log で INFO が CRC で止まった)
    for (j = 0; j < RETRY_MAX; j++) {
        r = jl_info(info);
        if (!retryable(r) || !recover(r, "INFO", 0)) break;
    }
    if (r != JL_ST_OK) {
        printf("INFO: %s\n", jl_status_name(r));
        isp_release();
        return 0;
    }
    printf("loader ver %u, JEDEC %02X%02X%02X, SR1 %02X, SR2 %02X\n", info[0], info[1], info[2], info[3], info[4], info[5]);
    if (info[0] < 4) {
        printf("the loader in the patch file is older than version 4 (no MAP)\n");
        isp_release();
        return 0;
    }
    if (info[4] & 0xFCu) {
        printf("protect bits set in SR1, stop (the status register is never written)\n");
        isp_release();
        return 0;
    }
    for (j = 0; j < RETRY_MAX; j++) {
        r = jl_map(map);
        if (!retryable(r) || !recover(r, "MAP", 0)) break;
    }
    if (r != JL_ST_OK || memcmp(map, p->map, 16) != 0) {
        printf("MAP: %s, the loader's sector map differs from the patch file\n", r == JL_ST_OK ? "OK" : jl_status_name(r));
        isp_release();
        return 0;
    }
    return 1;
}

// 終わり: RESET (PWR_CON) でアプリを普段どおり起動させ、線を放す
static void session_end(int reset) {
    if (reset) {
        int r = jl_reset(JL_RESET_PWR);
        int k;

        // ローダが命令の誤り (CRC、SYNC、MAGIC、LEN) を返したときは、まだリセットしていないのでやり直す。
        // 応答が来ない (r < 0) ときはリセットした後かもしれないので、やり直さない (2026/12/30、b7.log で RESET が CRC で止まった)
        for (k = 0; k < RETRY_MAX && r > 0 && retryable(r) && recover(r, "RESET", 0); k++) {
            r = jl_reset(JL_RESET_PWR);
        }

        printf(r == JL_ST_OK ? "reset sent; the app starts\n" : "RESET: %s (power the target off and on)\n",
               jl_status_name(r));
    } else {
        printf("stopped; power the target off and on\n");
    }
    isp_release();
}

// 先頭から len バイトを読む。誤りが続けば 0
static int read_part(uint8_t *img, uint32_t len, const char *label) {
    uint32_t adr;
    uint32_t retries0 = g_retries;
    uint64_t t0 = hal_ns();
    uint64_t tt;
    int k;

    memset(g_tm, 0, sizeof g_tm);
    memset(jl_tm, 0, sizeof jl_tm);
    dot_begin(label);
    for (adr = 0; adr < len; adr += 256u) {
        int r = x_read(adr, img + adr, 256);

        // jl_tm は 32 ビットの ns で約 4.3 秒であふれるので、READ ごとに 64 ビットへ移す
        for (k = 0; k < 4; k++) {
            g_tm[k] += jl_tm[k];
            jl_tm[k] = 0;
        }

        if (r != JL_ST_OK) {
            dot_end(1);
            printf("READ 0x%05X: %s, stop\n", adr, jl_status_name(r));
            return 0;
        }
        if ((adr & 0x3FFFu) == 0x3F00u) dot();     // 16KB ごと (512KB で 32 個)
    }
    tt = hal_ns() - t0;
    dot_end(0);
    printf(" %uKB in %u ms\n", len / 1024u, (uint32_t)(tt / 1000000u));
    // 内訳 (2026/12/30)。ready = 命令の準備完了の待ち、send = フレームの送信、busy = 準備中から応答の準備完了まで
    // (ローダの処理)、recv = 応答の受け取り、resync = 誤ったあとの同期の戻し、other = 残り (表示など)
    printf("%s time (ms): ready %u, send %u, busy %u, recv %u, resync %u, other %u, retries %u\n", label,
           (uint32_t)(g_tm[0] / 1000000u), (uint32_t)(g_tm[1] / 1000000u), (uint32_t)(g_tm[2] / 1000000u),
           (uint32_t)(g_tm[3] / 1000000u), (uint32_t)(g_tm[4] / 1000000u),
           (uint32_t)((tt - g_tm[0] - g_tm[1] - g_tm[2] - g_tm[3] - g_tm[4]) / 1000000u), g_retries - retries0);
    return 1;
}

// 512KB を読む。誤りが続けば 0
static int read_all(uint8_t *img, const char *label) {
    return read_part(img, PATCH_FLASH, label);
}

// 2 回続けて一致するまで読む (READ_TIMES 回まで)
static int read_two(uint8_t *img) {
    uint8_t *prev = malloc(PATCH_FLASH);
    char label[16];
    int i;

    if (!prev) return 0;
    for (i = 0; i < READ_TIMES; i++) {
        snprintf(label, sizeof label, "read %d:", i + 1);
        if (!read_all(img, label)) break;
        if (i > 0 && memcmp(prev, img, PATCH_FLASH) == 0) {
            printf("read %d and %d match\n", i, i + 1);
            free(prev);
            return 1;
        }
        if (i > 0) printf("read %d and %d differ, read again\n", i, i + 1);
        memcpy(prev, img, PATCH_FLASH);
    }
    free(prev);
    printf("could not get two matching reads\n");
    return 0;
}

static int write_file(const char *path, const uint8_t *d, size_t n) {
    FILE *f = fopen(path, "wb");
    int ok;

    if (!f) {
        printf("cannot create %s\n", path);
        return 0;
    }
    ok = fwrite(d, 1, n, f) == n;
    ok = (fclose(f) == 0) && ok;
    if (!ok) printf("cannot write %s\n", path);
    return ok;
}

static uint8_t *read_image(const char *path) {
    FILE *f = fopen(path, "rb");
    uint8_t *d;

    if (!f) {
        printf("cannot open %s\n", path);
        return 0;
    }
    d = malloc(PATCH_FLASH + 1u);
    if (!d || fread(d, 1, PATCH_FLASH + 1u, f) != PATCH_FLASH) {
        printf("%s: size must be 512KB\n", path);
        free(d);
        fclose(f);
        return 0;
    }
    fclose(f);
    return d;
}

// その台の控え: backup_<BTIF の 10 バイト>_<時刻>.bin
static int save_backup(const uint8_t *img) {
    char path[512];
    char ts[32];
    char id[24];
    time_t now = time(0);
    int i;

    strftime(ts, sizeof ts, "%Y%m%d-%H%M%S", localtime(&now));
    for (i = 0; i < 10; i++) snprintf(id + 2 * i, 3, "%02x", img[0x7EF00 + i]);
    snprintf(path, sizeof path, "%s/backup_%s_%s.bin", g_o.backup_dir, id, ts);
    if (!write_file(path, img, PATCH_FLASH)) return 0;
    printf("backup saved to %s\n", path);
    return 1;
}

// 購入時のファームウェアの控え <backup-dir>/backup.bin (2026/12/31)。
// 読んだ 512KB が元の像の SHA-256 と一致したあとに呼ぶ。backup.bin が無ければ作り、あれば上書きしない。
// 作るときは O_EXCL で作り (あとから上書きしない)、fsync で SD カードに書き出し、読み戻して照合する。
// 照合が合わなければ壊れたファイルを消して 0 を返す (書く処理には進まない)。あるときは比べた結果を表示するだけで 1 を返す
static int save_orig_backup(const patch_t *p, const uint8_t *img) {
    char path[512];
    uint8_t *rb;
    size_t done = 0;
    int fd;
    int ok;

    snprintf(path, sizeof path, "%s/backup.bin", g_o.backup_dir);
    fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, 0444);
    if (fd < 0) {
        if (errno != EEXIST) {
            printf("cannot create %s: %s\n", path, strerror(errno));
            return 0;
        }
        // もうある: 上書きしない。どの台の控えかを知らせる
        rb = read_image(path);
        if (!rb) {
            printf("%s exists but cannot be read; kept as is\n", path);
        } else if (memcmp(rb, img, PATCH_FLASH) == 0) {
            printf("%s exists and is the same as this unit's original firmware; kept\n", path);
        } else if (!patch_same_unit(p, rb, img)) {
            printf("WARNING: %s exists but is of another unit (the VM or BTIF differs); kept as is.\n"
                   "  This unit's original firmware is only in the backup_*.bin above\n", path);
        } else {
            printf("WARNING: %s exists but differs from this unit's original firmware; kept as is\n", path);
        }
        free(rb);
        return 1;
    }
    while (done < PATCH_FLASH) {
        ssize_t n = write(fd, img + done, PATCH_FLASH - done);
        if (n <= 0) break;
        done += (size_t)n;
    }
    ok = done == PATCH_FLASH;
    ok = (fsync(fd) == 0) && ok;
    ok = (close(fd) == 0) && ok;
    if (ok) {
        rb = read_image(path);
        ok = rb && memcmp(rb, img, PATCH_FLASH) == 0;
        free(rb);
    }
    if (!ok) {
        printf("cannot write %s (or it reads back wrong); removed\n", path);
        remove(path);
        return 0;
    }
    printf("original firmware saved to %s (written, synced and read back)\n", path);
    return 1;
}

static int all_ff(const uint8_t *d, uint32_t n) {
    uint32_t i;

    for (i = 0; i < n; i++) {
        if (d[i] != 0xFF) return 0;
    }
    return 1;
}

// 1 つのセクタを書く。いまの CRC が crc_cur でなければ止める。戻り値: 1 = 書いた、0 = もう新しい中身、-1 = 誤り
static int write_sector(uint32_t adr, const uint8_t *data, uint16_t crc_cur, uint16_t crc_new) {
    uint8_t rb[256];
    char label[16];
    uint16_t crc = 0;
    uint32_t pg;
    int tries;
    int r;

    r = x_crc(adr, &crc);
    if (r != JL_ST_OK) {
        printf("0x%05X: CRC %s\n", adr, jl_status_name(r));
        return -1;
    }
    if (crc == crc_new) {
        printf("0x%05X: already new (crc %04X)\n", adr, crc);
        return 0;
    }
    if (crc != crc_cur) {
        printf("0x%05X: crc %04X is neither the expected old %04X nor the new %04X, stop\n", adr, crc, crc_cur, crc_new);
        return -1;
    }
    if (g_o.dry) {
        printf("0x%05X: dry run, would write (crc %04X -> %04X)\n", adr, crc, crc_new);
        return 1;
    }
    snprintf(label, sizeof label, "0x%05X:", adr);
    for (tries = 1; tries <= SECT_TRIES; tries++) {
        // . は消去で 1 個、書いたページ (すべて 0xFF のページは飛ばす) ごとに 1 個 (1 セクタで最大 17 個)
        dot_begin(label);
        r = x_erase(adr);
        if (r != JL_ST_OK) {
            dot_end(1);
            printf("0x%05X: ERASE %s\n", adr, jl_status_name(r));
            return -1;
        }
        dot();
        for (pg = 0; pg < PATCH_SECT; pg += 256u) {
            uint32_t before = jl_sym_bad;

            if (all_ff(data + pg, 256)) continue;
            r = x_prog(adr + pg, data + pg);
            if (r != JL_ST_OK) {
                dot_end(1);
                printf("0x%05X: PROG %s\n", adr + pg, jl_status_name(r));
                break;
            }
            dot();
            // 記号の LOW が許容を外れた (ローダが取り違えたおそれ): CRC が偶然合った場合に備えて読み返す
            if (jl_sym_bad != before) {
                if (x_read(adr + pg, rb, 256) != JL_ST_OK || memcmp(rb, data + pg, 256) != 0) {
                    dot_end(1);
                    printf("0x%05X: page differs after a disturbed frame\n", adr + pg);
                    r = JL_ST_VERIFY;
                    break;
                }
            }
        }
        if (r == JL_ST_OK) {
            r = x_crc(adr, &crc);
            if (r == JL_ST_OK && crc == crc_new) {
                dot_end(0);
                printf(" written and verified (crc %04X)\n", crc);
                return 1;
            }
            dot_end(1);
            printf("0x%05X: crc %04X after writing, expected %04X\n", adr, crc, crc_new);
        }
        dot_end(1);     // 誤りで抜けたとき、まだ閉じていなければ行を閉じる (閉じていれば何もしない)
        if (r == JL_ST_GUARD || r == JL_ST_PROT || r == JL_ST_WEL) return -1;
        printf("0x%05X: try %d failed, write the sector again\n", adr, tries);
    }
    return -1;
}

// 書き込みのあと 512KB を読み直し、期待する像と比べる
static int verify_all(const uint8_t *want) {
    uint8_t *img = malloc(PATCH_FLASH);
    uint32_t s;
    int bad = 0;

    if (!img) return 0;
    if (!read_all(img, "verify:")) {
        free(img);
        return 0;
    }
    for (s = 0; s < PATCH_FLASH; s += PATCH_SECT) {
        if (memcmp(img + s, want + s, PATCH_SECT) != 0) {
            printf("verify: 0x%05X differs\n", s);
            bad++;
        }
    }
    free(img);
    printf(bad ? "verify: %d sectors differ\n" : "verify: 128 sectors match\n", bad);
    return bad == 0;
}

// 遅れの分布を 1 行で表示する (段は <1, 1-2, 2-4, ..., 64-128, >=128 us)
static void hist_print(const char *name, const uint32_t *h) {
    int k;

    printf("%s:", name);
    for (k = 0; k < JL_HIST_N; k++) printf(" %u", h[k]);
    printf("\n");
}

static void summary(uint64_t t0) {
    printf("%u s, %u retries, %u disturbed symbols\n", (uint32_t)((hal_ns() - t0) / 1000000000u), g_retries, jl_sym_bad);
    printf("symbols %u, LOW overrun / wait late histogram (us: <1 1-2 2-4 4-8 8-16 16-32 32-64 64-128 >=128)\n", jl_nsym);
    hist_print("  low overrun", jl_lowx);
    hist_print("  wait late  ", jl_late);
}

// check と write
static int cmd_write(const patch_t *p, int do_write) {
    uint8_t *img = malloc(PATCH_FLASH);
    uint8_t *nw = malloc(PATCH_FLASH);
    uint64_t t0;
    int ok = 0;
    int wrote = 0;
    int i;

    if (!img || !nw) return 0;
    if (!session_start(p)) goto out;
    t0 = hal_ns();
    if (!read_two(img) || !save_backup(img)) {
        session_end(0);
        goto out;
    }
    if (patch_is_new(p, img)) {
        printf("the target already has the new firmware, nothing to write\n");
        ok = 1;
        session_end(1);
        summary(t0);
        goto out;
    }
    if (!patch_check_orig(p, img)) {
        printf("nothing written\n");
        session_end(1);
        goto out;
    }
    printf("the target has the expected original firmware\n");
    if (!save_orig_backup(p, img)) {
        printf("nothing written\n");
        session_end(1);
        goto out;
    }
    if (!patch_apply(p, img, nw)) {
        printf("nothing written\n");
        session_end(1);
        goto out;
    }
    printf("patch applied in memory: %d sectors, new SHA-256 matches\n", p->nsec);
    if (!do_write) {
        ok = 1;
        session_end(1);
        summary(t0);
        goto out;
    }
    for (i = 0; i < p->nsec; i++) {
        uint32_t a = p->sec[i].adr;
        int r = write_sector(a, nw + a, p->sec[i].crc_orig, p->sec[i].crc_new);

        if (r < 0) {
            printf("STOPPED at 0x%05X after %d sectors. Run restore with the backup to undo\n", a, wrote);
            session_end(0);
            summary(t0);
            goto out;
        }
        wrote += r;
    }
    if (g_o.dry) {
        printf("dry run: %d sectors would be written\n", wrote);
        ok = 1;
    } else {
        printf("%d sectors written\n", wrote);
        ok = verify_all(nw);
    }
    session_end(ok);
    summary(t0);
out:
    free(img);
    free(nw);
    return ok;
}

static int cmd_restore(const patch_t *p, const char *bpath) {
    uint8_t *bk = read_image(bpath);
    uint8_t *img = malloc(PATCH_FLASH);
    uint8_t *want = malloc(PATCH_FLASH);
    uint64_t t0;
    int ok = 0;
    int wrote = 0;
    int i;

    if (!bk || !img || !want) goto out;
    // 控えは元の像 (dump1.bin と同じ、除く範囲のほかは) でなければならない
    if (!patch_check_orig(p, bk)) {
        printf("%s is not an original image, nothing done\n", bpath);
        goto out;
    }
    if (!session_start(p)) goto out;
    t0 = hal_ns();
    if (!read_two(img) || !save_backup(img)) {
        session_end(0);
        goto out;
    }
    if (!patch_same_unit(p, img, bk)) {
        printf("the VM or BTIF differs from %s (another unit?)%s\n", bpath, g_o.force ? ", --force: go on" : ", nothing done");
        if (!g_o.force) {
            session_end(1);
            goto out;
        }
    }
    memcpy(want, img, PATCH_FLASH);
    for (i = 0; i < p->nsec; i++) {
        uint32_t a = p->sec[i].adr;
        int r;

        memcpy(want + a, bk + a, PATCH_SECT);
        if (memcmp(img + a, bk + a, PATCH_SECT) == 0) {
            printf("0x%05X: same as the backup\n", a);
            continue;
        }
        r = write_sector(a, bk + a, jl_crc16(0xFFFFu, img + a, PATCH_SECT), jl_crc16(0xFFFFu, bk + a, PATCH_SECT));
        if (r < 0) {
            printf("STOPPED at 0x%05X after %d sectors\n", a, wrote);
            session_end(0);
            summary(t0);
            goto out;
        }
        wrote += r;
    }
    if (g_o.dry) {
        printf("dry run: %d sectors would be restored\n", wrote);
        ok = 1;
    } else {
        printf("%d sectors restored\n", wrote);
        ok = verify_all(want);
    }
    session_end(ok);
    summary(t0);
out:
    free(bk);
    free(img);
    free(want);
    return ok;
}

static int cmd_read(const patch_t *p, const char *out) {
    uint8_t *img = malloc(PATCH_FLASH);
    int ok = 0;

    if (!img) return 0;
    if (!session_start(p)) goto done;
    ok = read_two(img) && write_file(out, img, PATCH_FLASH);
    if (ok) printf("saved to %s\n", out);
    session_end(1);
done:
    free(img);
    return ok;
}

// 測定 (2026/12/30): 1 回の ISP のセッションの中で、応答のクロックを変えて先頭の kb KB を読み、時間の内訳と
// やり直しの数、化けた記号の数を表示する。最初に読んだものと比べて、中身が同じかも確かめる。最後に RESET。
// --clk を指定したときは、そのクロックだけで 1 回読む (オシロで長く見るため)
static int cmd_bench(const patch_t *p, uint32_t kb) {
    static uint32_t clks[] = { 25000u, 50000u, 100000u, 200000u };
    int nclk = (int)(sizeof clks / sizeof clks[0]);
    uint32_t len = kb * 1024u;
    uint8_t *ref = malloc(len);
    uint8_t *img = malloc(len);
    char label[32];
    int ok = 0;
    int i;

    if (!ref || !img) goto done;
    if (!session_start(p)) goto done;
    if (g_o.clk_set) {
        clks[0] = g_o.clk_hz;
        nclk = 1;
    }
    for (i = 0; i < nclk; i++) {
        uint32_t bad0 = jl_sym_bad;
        int r;

        jl_cfg.clk_hz = clks[i];
        snprintf(label, sizeof label, "clk %u", clks[i]);
        memset(jl_lowx, 0, sizeof jl_lowx);
        memset(jl_late, 0, sizeof jl_late);
        jl_nsym = 0;
        r = read_part(i == 0 ? ref : img, len, label);
        printf("%s: %s, %u disturbed symbols, data %s\n", label, r ? "done" : "failed", jl_sym_bad - bad0,
               !r ? "-" : i == 0 ? "is the reference" : memcmp(ref, img, len) == 0 ? "same" : "DIFFERENT");
        printf("%s: symbols %u (ts %u, tl %u us), histogram (us: <1 1-2 2-4 4-8 8-16 16-32 32-64 64-128 >=128)\n",
               label, jl_nsym, jl_cfg.ts_us, jl_cfg.tl_us);
        hist_print("  low overrun", jl_lowx);
        hist_print("  wait late  ", jl_late);
        if (!r) break;
        if (i == nclk - 1) ok = 1;
    }
    jl_cfg.clk_hz = g_o.clk_hz;
    session_end(1);
done:
    free(ref);
    free(img);
    return ok;
}

// 命令の届き方の試験 (2026/12/30)。書いてよいセクタの表に無いセクタ 0x7D000 (テスト用のセクタ) へ PROG を n 回送る。
// ローダは命令の CRC を確かめてから表を見るので、正しく届けば GUARD、化ければ CRC、LEN、MAGIC、SYNC が返る。
// 表に無いセクタでは、ローダの flash_guarded は Flash の命令を何も送らない (0x06 も 0x02 も送らない)。
// 「長」の長さ (12、20、30、40us) とデータ (すべて 0、乱数) を変え、届いた率と遅れの分布を表示する。最後に RESET
#define CT_ADR  0x7D000u
static int cmd_cmdtest(const patch_t *p, uint32_t n) {
    static const uint32_t tls[] = { 12u, 20u, 30u, 40u };
    static const char *const pats[] = { "zero", "random" };
    uint8_t page[256];
    uint32_t seed = 12345u;
    int pat;
    int t;

    // 念のため vbisp でも確かめる: 差分のファイルの表 (session_start でローダの表と一致を確かめる) にセクタ 125 が無いこと
    if ((p->map[(CT_ADR >> 12) >> 3] >> ((CT_ADR >> 12) & 7u)) & 1u) {
        printf("sector 0x%05X is in the write map of the loader, cmdtest refused\n", CT_ADR);
        return 0;
    }
    if (!session_start(p)) return 0;
    for (pat = 0; pat < 2; pat++) {
        int i;

        for (i = 0; i < 256; i++) {
            seed = seed * 1103515245u + 12345u;
            page[i] = pat == 0 ? 0u : (uint8_t)(seed >> 16);
        }
        for (t = 0; t < (int)(sizeof tls / sizeof tls[0]); t++) {
            uint32_t ok = 0;
            uint32_t bad = 0;
            uint32_t noresp = 0;
            uint32_t other = 0;
            uint32_t k;
            uint64_t t0 = hal_ns();

            jl_cfg.tl_us = tls[t];
            memset(jl_lowx, 0, sizeof jl_lowx);
            memset(jl_late, 0, sizeof jl_late);
            jl_nsym = 0;
            jl_sym_bad = 0;
            for (k = 0; k < n; k++) {
                uint16_t polls;
                uint16_t mism;
                int r = jl_prog(CT_ADR, page, &polls, &mism);

                if (r == JL_ST_GUARD) {
                    ok++;
                    continue;
                }
                if (r > 0 && retryable(r)) bad++;
                else if (r < 0) noresp++;
                else other++;
                if (r == JL_ST_OK || r == JL_ST_VERIFY) {
                    // 起きないはず (ローダの表に無い)。起きたら止める
                    printf("PROG 0x%05X returned %s: stop\n", CT_ADR, jl_status_name(r));
                    jl_cfg.tl_us = g_o.tl_us;
                    session_end(1);
                    return 0;
                }
                if (jl_resync(4000) < 0) {
                    printf("cannot resync with the loader\n");
                    session_end(0);
                    return 0;
                }
            }
            printf("%s tl %u: %u frames in %u ms, delivered %u, bad %u, no response %u, other %u, disturbed %u\n",
                   pats[pat], tls[t], n, (uint32_t)((hal_ns() - t0) / 1000000u), ok, bad, noresp, other, jl_sym_bad);
            printf("  symbols %u, histogram (us: <1 1-2 2-4 4-8 8-16 16-32 32-64 64-128 >=128)\n", jl_nsym);
            hist_print("  low overrun", jl_lowx);
            hist_print("  wait late  ", jl_late);
            fflush(stdout);
        }
    }
    jl_cfg.tl_us = g_o.tl_us;
    session_end(1);
    return 1;
}

static int cmd_apply(const patch_t *p, const char *in, const char *out) {
    uint8_t *img = read_image(in);
    uint8_t *nw = malloc(PATCH_FLASH);
    int ok = 0;

    if (img && patch_is_new(p, img)) {
        printf("%s already has the new firmware\n", in);
    } else if (img && nw && patch_check_orig(p, img) && patch_apply(p, img, nw)) {
        ok = write_file(out, nw, PATCH_FLASH);
        if (ok) printf("%s: %d sectors patched, new SHA-256 matches\n", out, p->nsec);
    }
    free(img);
    free(nw);
    return ok;
}

static void cmd_info(const patch_t *p) {
    int i;
    int j;

    printf("loader %u bytes, chipkey %04X, encrypted 0x%X+0x%X, %d masks, %d sectors\n",
           p->loader_len, p->chipkey, p->enc, p->enclen, p->nmask, p->nsec);
    for (j = 0; j < p->nmask; j++) printf("mask 0x%05X-0x%05X\n", p->mask[j].lo, p->mask[j].hi);
    for (i = 0; i < p->nsec; i++) {
        printf("0x%05X: crc %04X -> %04X, %u ops\n", p->sec[i].adr, p->sec[i].crc_orig, p->sec[i].crc_new, p->sec[i].nops);
    }
}

static void usage(void) {
    printf("vbisp - write the VB6816D (BR25) flash through ISP from Raspberry Pi GPIO\n\n"
           "usage: sudo ./vbisp [options] check <patch.jlp>\n"
           "       sudo ./vbisp [options] write <patch.jlp>\n"
           "       sudo ./vbisp [options] restore <patch.jlp> <backup.bin>\n"
           "       sudo ./vbisp [options] read <patch.jlp> <out.bin>\n"
           "       sudo ./vbisp [options] bench <patch.jlp> [kb]   (read kb KB (default 64) at 25k-200kHz, or at --clk only)\n"
           "       sudo ./vbisp [options] cmdtest <patch.jlp> [n]   (n PROG frames (default 200) to 0x7D000, outside the map)\n"
           "       ./vbisp apply <patch.jlp> <in.bin> <out.bin>   (no target, for tests)\n"
           "       ./vbisp info <patch.jlp>\n"
           "options:\n"
           "  --dp <gpio>        D+ (ISP clock), default 17 (header pin 11)\n"
           "  --dm <gpio>        D- (ISP data), default 27 (pin 13)\n"
           "  --pu <gpio>        power of the 4.7k pull-ups, default 22 (pin 15)\n"
           "  --pwr <gpio>       target power switch (HIGH = on); default none (you switch it)\n"
           "  --isp-clk <hz>     ISP clock, default 50000\n"
           "  --clk <hz>         loader response clock, default 200000\n"
           "  --sym-tol <us>     symbol LOW tolerance, default 2 (0 = do not check)\n"
           "  --ts <us>, --tl <us>  command symbol LOW for 0 and 1, default 4 and 40 (tl >= 2 ts + 2)\n"
           "  --timeout <s>      wait for the chip ID, default 60\n"
           "  --backup-dir <d>   where the 512KB backup goes, default .\n"
           "  --dry-run          send no ERASE or PROG\n"
           "  --force            restore even if the VM or BTIF differs from the backup\n"
           "  --dp-push          drive D+ high (push-pull) while talking to the loader\n"
           "  --diag             compare each bad READ response with the good one read again\n");
}

static int num(const char *s, uint32_t *v) {
    char *e;
    unsigned long x = strtoul(s, &e, 0);

    if (*s == 0 || *e != 0) return 0;
    *v = (uint32_t)x;
    return 1;
}

int main(int argc, char **argv) {
    patch_t *p = malloc(sizeof *p);
    char err[256];
    const char *cmd;
    uint32_t v;
    uint32_t kb;
    int i;
    int ok = 0;

    // | tee などのパイプに出すと、標準出力はバッファが満ちるまで溜める方式になり、"waiting 5 s" やチップ ID の行が
    // 十数秒遅れて出る (2026/12/31)。行ごとに出す。表示は命令と命令の間だけで、通信の途中では出さないので時間には響かない
    setvbuf(stdout, NULL, _IOLBF, 0);
    if (!p) return 2;
    g_o.pins.dp = 17;
    g_o.pins.dm = 27;
    g_o.pins.pu = 22;
    g_o.pins.pwr = -1;
    g_o.pins.isp_hz = 50000;
    g_o.clk_hz = 200000;            // 2026/12/30: 100kHz から変えた (版 6 のローダ、Pi 3 で応答の誤り 0。半周期 3us で実際は約 167kHz)
    g_o.timeout_s = 60;
    g_o.sym_tol_us = 2;
    g_o.ts_us = 4;
    // 「長」は 12us から 40us にした (2026/12/30、cmdtest の t1.log)。Pi 3 では記号の LOW が 4us を超えて延びることが
    // 1 秒に約 70 回あり、12us (しきい値までの余裕 4us) では PROG の命令の約 6 割が化けた。40us (余裕 18us) で 97-99% 届く
    g_o.tl_us = 40;
    g_o.backup_dir = ".";
    for (i = 1; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
        const char *a = argv[i];
        int has = i + 1 < argc;

        if (strcmp(a, "--dry-run") == 0) {
            g_o.dry = 1;
        } else if (strcmp(a, "--force") == 0) {
            g_o.force = 1;
        } else if (strcmp(a, "--dp-push") == 0) {
            g_o.dp_push = 1;
        } else if (strcmp(a, "--diag") == 0) {
            g_o.diag = 1;
        } else if (strcmp(a, "--backup-dir") == 0 && has) {
            g_o.backup_dir = argv[++i];
        } else if (has && num(argv[i + 1], &v)) {
            i++;
            if (strcmp(a, "--dp") == 0) g_o.pins.dp = (int)v;
            else if (strcmp(a, "--dm") == 0) g_o.pins.dm = (int)v;
            else if (strcmp(a, "--pu") == 0) g_o.pins.pu = (int)v;
            else if (strcmp(a, "--pwr") == 0) g_o.pins.pwr = (int)v;
            else if (strcmp(a, "--isp-clk") == 0) g_o.pins.isp_hz = v;
            else if (strcmp(a, "--clk") == 0) {
                g_o.clk_hz = v;
                g_o.clk_set = 1;
            }
            else if (strcmp(a, "--sym-tol") == 0) g_o.sym_tol_us = v;
            else if (strcmp(a, "--ts") == 0) g_o.ts_us = v;
            else if (strcmp(a, "--tl") == 0) g_o.tl_us = v;
            else if (strcmp(a, "--timeout") == 0) g_o.timeout_s = v;
            else {
                printf("unknown option %s\n", a);
                return 2;
            }
        } else {
            printf("bad option %s\n", a);
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    cmd = argv[i++];
    {
        int pins[4] = {g_o.pins.dp, g_o.pins.dm, g_o.pins.pu, g_o.pins.pwr};
        int a, b;

        for (a = 0; a < 4; a++) {
            if (a == 3 && pins[a] < 0) continue;
            if (pins[a] < 2 || pins[a] > 27) {
                printf("GPIO %d: use 2-27\n", pins[a]);
                return 2;
            }
            for (b = 0; b < a; b++) {
                if (pins[a] == pins[b]) {
                    printf("GPIO %d is used twice\n", pins[a]);
                    return 2;
                }
            }
        }
    }
    if (g_o.pins.isp_hz < 1000 || g_o.pins.isp_hz > 100000 || g_o.clk_hz < 1000 || g_o.clk_hz > 200000) {
        printf("clock out of range (ISP 1000-100000 Hz, loader 1000-200000 Hz)\n");
        return 2;
    }
    // ローダは物差しの「長」が「短」の 2 倍未満なら SYNC の誤りにする。余裕を見て 2 倍 + 2us 以上
    if (g_o.ts_us < 2 || g_o.tl_us < g_o.ts_us * 2u + 2u || g_o.tl_us > 200) {
        printf("symbol length out of range (ts >= 2, tl >= 2 ts + 2, tl <= 200 us)\n");
        return 2;
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    if (!patch_load(argv[i], p, err, sizeof err)) {
        printf("%s: %s\n", argv[i], err);
        return 2;
    }
    if (strcmp(cmd, "check") == 0 && argc - i == 1) ok = cmd_write(p, 0);
    else if (strcmp(cmd, "write") == 0 && argc - i == 1) ok = cmd_write(p, 1);
    else if (strcmp(cmd, "restore") == 0 && argc - i == 2) ok = cmd_restore(p, argv[i + 1]);
    else if (strcmp(cmd, "read") == 0 && argc - i == 2) ok = cmd_read(p, argv[i + 1]);
    else if (strcmp(cmd, "bench") == 0 && argc - i == 1) ok = cmd_bench(p, 64);
    else if (strcmp(cmd, "cmdtest") == 0 && argc - i == 1) ok = cmd_cmdtest(p, 200);
    else if (strcmp(cmd, "cmdtest") == 0 && argc - i == 2 && num(argv[i + 1], &kb) && kb >= 1 && kb <= 10000) ok = cmd_cmdtest(p, kb);
    else if (strcmp(cmd, "bench") == 0 && argc - i == 2 && num(argv[i + 1], &kb) && kb >= 1 && kb <= 512) ok = cmd_bench(p, kb);
    else if (strcmp(cmd, "apply") == 0 && argc - i == 3) ok = cmd_apply(p, argv[i + 1], argv[i + 2]);
    else if (strcmp(cmd, "info") == 0 && argc - i == 1) {
        cmd_info(p);
        ok = 1;
    } else {
        usage();
        return 2;
    }
    patch_free(p);
    free(p);
    return ok ? 0 : 1;
}
