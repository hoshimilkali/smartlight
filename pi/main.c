// main.c - vbpi: Raspberry Pi の GPIO から ISP で VB6816D (BR25) の Flash を読み書きする (2026/12/29)
//
// 設計は docs/pi-firstwrite.md。買ったばかりの VB6816D に、dump1.bin との差分のファイル (.jlp、tools/mkpatch.pl) だけで
// 最新のファームウェアを書く。元のファームウェアの中身は持たない (ターゲットから読んだものを使う)。
//
// 命令:
//   vbpi [options] check <patch.jlp>              読んで、元の像と同じかと、差分が当たるかを確かめる (書かない)
//   vbpi [options] write <patch.jlp>              確かめてから書き、読み直して照合し、リセットしてアプリを起動する
//   vbpi [options] restore <patch.jlp> <origin>   書くセクタだけを、その台の購入時の控え (backup/origin_<BTIF>.bin) に戻す
//   vbpi [options] read <patch.jlp> <out.bin>     512KB を読んで保存する (ローダは差分のファイルのものを使う)
//   vbpi [options] read <out.bin>                 同じ。ローダは組み込みの読み出し専用のもの (2027/01/02)
//   vbpi [options] clone <image.bin>              512KB の像のとおりに全セクタを書く (組み込みの全セクタ用のローダ、2027/01/02)
//   vbpi apply <patch.jlp> <in.bin> <out.bin>     ターゲットにつながず、像のファイルに差分を当てる (試験用)
//   vbpi info <patch.jlp>                         差分のファイルの中身を表示する
//
// 安全のため (CLAUDE.md の「安全上の注意」):
//   - 書くのは差分のファイルのセクタだけで、ローダも同じ表のセクタにしか 0x02 と 0x20 を送らない (ローダの MAP と照らし合わせる)
//   - 書く前に 512KB を 2 回読んで一致を確かめ、元の像の SHA-256 と比べる。違えば何も書かない
//   - セクタごとに、いまの CRC が元の CRC と違えば止める。書いたあとは新しい CRC を確かめ、最後に 512KB を読み直して照合する
//   - 状態レジスタは書かない。保護のビットが立っていれば止める
//   - 書く前に、読んだ中身を <backup-dir>/backup_<BTIF>_<連番>.bin に残す (同じ中身の控えがあれば作らない。pi/backup.c)。
//     check と write では、元の像と確かめたら <backup-dir>/origin_<BTIF>.bin が無ければ作る
//     (上書きしない。fsync と読み戻しの照合つき。作れなければ書かない) (2026/12/31、名前と置き場所は 2027/01/02 に変えた)
//   - clone だけは全セクタ用のローダ (jlloader.c の WR_ALL=1) で、ヘッダ、VM、BTIF、key_mac を含むどのセクタも書く。
//     CLAUDE.md の「安全上の注意」の「全体の書き込み」による (cmd_clone の前の説明)
#include "hal.h"
#include "isp.h"
#include "patch.h"
#include "backup.h"
#include "lang.h"
#include "../User/jlisp.h"
#include "loader_all.h"         // g_loader_all: 全セクタ用のローダ (jlloader.c 版 7、-DWR_ALL=1)
#include "loader_ro.h"          // g_loader_ro: 読み出し専用のローダ (同じ版、WR_MAP0-3 = 0)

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
    int all;                    // clone: 同じセクタも書く (--all)
    int copy_btif;              // clone: 像の BTIF も書く (--copy-btif)
    int yes;                    // clone: CLONE を打ったものとして進む (--yes、2027/01/02)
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
    printf(TR("%s 0x%05X: %s, retry\n", "%s 0x%05X: %s、再試行します\n"), what, adr, jl_status_name(r));
    t0 = hal_ns();
    k = jl_resync(4000);
    g_tm[4] += hal_ns() - t0;
    if (k < 0) {
        printf(TR("cannot resync with the loader\n", "ローダとの同期を回復できません\n"));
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
        printf(TR("loader not ready\n", "ローダの準備ができていません\n"));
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
        printf(TR("clock read takes %u ns\n", "時刻の読み取りの所要時間は %u ns\n"), (uint32_t)((b - a) / 1000u));
    }
    isp_setup(&g_o.pins);
    // 電源のスイッチのチャタリングで、チップ ID のあとにターゲットがリセットされ、ローダが起動しないことがある
    // (2026/12/31、mypi2/chat.log の "loader not running")。0x1E の誤り (回り込み) も電源を切り直せば直る。
    // ここまでは Flash の命令を送らないので、失敗したら電源の切り直しから ENTER_TRIES 回までやり直す。
    // isp_release が hal_close を呼ぶので、2 回目からは hal_open し直す
    for (n = 1;; n++) {
        if (enter_once(p)) break;
        if (n >= ENTER_TRIES) {
            printf(TR("could not start the loader after %d tries\n", "%d 回試してもローダを起動できませんでした\n"), n);
            return 0;
        }
        printf(TR("try again (%d of %d): power the target off and on again\n", "再試行します (%d / %d): ターゲットの電源を入れ直してください\n"), n + 1, ENTER_TRIES);
        if (!hal_open()) return 0;
    }
    if (g_o.dp_push) {
        isp_dp_push(1);
        printf(TR("D+ is driven push-pull from now on (--dp-push)\n", "ここから D+ をプッシュプルで駆動します (--dp-push)\n"));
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
    printf(TR("loader ver %u, JEDEC %02X%02X%02X, SR1 %02X, SR2 %02X\n", "ローダのバージョン %u、JEDEC %02X%02X%02X、SR1 %02X、SR2 %02X\n"), info[0], info[1], info[2], info[3], info[4], info[5]);
    if (info[0] < 4) {
        printf(TR("the loader in the patch file is older than version 4 (no MAP)\n", "差分ファイルのローダがバージョン 4 より古いです (MAP がありません)\n"));
        isp_release();
        return 0;
    }
    if (info[4] & 0xFCu) {
        printf(TR("protect bits set in SR1, stop (the status register is never written)\n", "SR1 に保護ビットが設定されているため中止します (ステータスレジスタへの書き込みは行いません)\n"));
        isp_release();
        return 0;
    }
    for (j = 0; j < RETRY_MAX; j++) {
        r = jl_map(map);
        if (!retryable(r) || !recover(r, "MAP", 0)) break;
    }
    if (r != JL_ST_OK || memcmp(map, p->map, 16) != 0) {
        printf(TR("MAP: %s, the loader's sector map differs from the patch file\n", "MAP: %s、ローダのセクタのテーブルが差分ファイルと一致しません\n"), r == JL_ST_OK ? "OK" : jl_status_name(r));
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

        printf(r == JL_ST_OK ? TR("reset sent; the app starts\n", "リセットを送信しました。アプリが起動します\n")
                              : TR("RESET: %s (power the target off and on)\n", "RESET: %s (ターゲットの電源を入れ直してください)\n"),
               jl_status_name(r));
    } else {
        printf(TR("stopped; power the target off and on\n", "中止しました。ターゲットの電源を入れ直してください\n"));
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
            printf(TR("READ 0x%05X: %s, stop\n", "READ 0x%05X: %s、中止します\n"), adr, jl_status_name(r));
            return 0;
        }
        if ((adr & 0x3FFFu) == 0x3F00u) dot();     // 16KB ごと (512KB で 32 個)
    }
    tt = hal_ns() - t0;
    dot_end(0);
    printf(TR(" %uKB in %u ms\n", " %uKB を %u ms で読み出しました\n"), len / 1024u, (uint32_t)(tt / 1000000u));
    // 内訳 (2026/12/30)。ready = 命令の準備完了の待ち、send = フレームの送信、busy = 準備中から応答の準備完了まで
    // (ローダの処理)、recv = 応答の受け取り、resync = 誤ったあとの同期の戻し、other = 残り (表示など)
    printf(TR("%s time (ms): ready %u, send %u, busy %u, recv %u, resync %u, other %u, retries %u\n", "%s 所要時間 (ms): 準備 %u、送信 %u、処理 %u、受信 %u、同期 %u、その他 %u、再試行 %u\n"), label,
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
        snprintf(label, sizeof label, TR("read %d:", "読み出し %d:"), i + 1);
        if (!read_all(img, label)) break;
        if (i > 0 && memcmp(prev, img, PATCH_FLASH) == 0) {
            printf(TR("read %d and %d match\n", "%d 回目と %d 回目の読み出しが一致しました\n"), i, i + 1);
            free(prev);
            return 1;
        }
        if (i > 0) printf(TR("read %d and %d differ, read again\n", "%d 回目と %d 回目の読み出しが一致しません。もう一度読み出します\n"), i, i + 1);
        memcpy(prev, img, PATCH_FLASH);
    }
    free(prev);
    printf(TR("could not get two matching reads\n", "2 回続けて一致する読み出しができませんでした\n"));
    return 0;
}

static int write_file(const char *path, const uint8_t *d, size_t n) {
    FILE *f = fopen(path, "wb");
    int ok;

    if (!f) {
        printf(TR("cannot create %s\n", "%s を作成できません\n"), path);
        return 0;
    }
    ok = fwrite(d, 1, n, f) == n;
    ok = (fclose(f) == 0) && ok;
    if (!ok) printf(TR("cannot write %s\n", "%s に書き込めません\n"), path);
    return ok;
}

static uint8_t *read_image(const char *path) {
    FILE *f = fopen(path, "rb");
    uint8_t *d;

    if (!f) {
        printf(TR("cannot open %s\n", "%s を開けません\n"), path);
        return 0;
    }
    d = malloc(PATCH_FLASH + 1u);
    if (!d || fread(d, 1, PATCH_FLASH + 1u, f) != PATCH_FLASH) {
        printf(TR("%s: size must be 512KB\n", "%s: サイズが 512KB ではありません\n"), path);
        free(d);
        fclose(f);
        return 0;
    }
    fclose(f);
    return d;
}

// 書く前の 512KB の控え (2027/01/02): <backup-dir>/backup_<BTIF>_<連番>.bin (pi/backup.c の決まり)。
// 同じ BTIF のいちばん新しい控えか origin_<BTIF>.bin と同じ中身なら作らない。
// ディレクトリが作れない、書けないときは 0 を返す (呼び出し側は何も書かずに止まる)
static int save_backup(const uint8_t *img) {
    char path[512];
    int r = bk_save(g_o.backup_dir, img, path, sizeof path);

    if (r == BK_ERR) {
        printf(TR("%s; no backup, nothing written\n", "%s。バックアップを作成できないため、書き込みを中止しました\n"), bk_msg);
        return 0;
    }
    if (r == BK_SAME) printf(TR("backup: the same as %s (no new file)\n", "バックアップ: %s と同じ内容のため、新しいファイルは作成しません\n"), path);
    else printf(TR("backup saved to %s\n", "バックアップを %s に保存しました\n"), path);
    return 1;
}

// いま作った origin ファイルの名前 (2027/01/02)。cmd_write の終わりに、PC へ写すよう知らせる。作らなかったときは空
static char g_orig_new[512];

// 購入時のファームウェアの控え <backup-dir>/origin_<BTIF>.bin (2027/01/02、前は backup.bin)。
// check と write で、読んだ 512KB が元の像の SHA-256 と一致したあとに呼ぶ。無ければ作り、あれば上書きしない。
// 作れなければ 0 を返す (書く処理には進まない)。あって中身が違う (VM は使ううちに変わる) ときは知らせて 1 を返す
static int save_orig_backup(const uint8_t *img) {
    char path[512];
    int r = bk_origin(g_o.backup_dir, img, path, sizeof path);

    if (r == BK_ERR) {
        printf("%s\n", bk_msg);
        return 0;
    }
    if (r == BK_NEW) {
        printf(TR("original firmware saved to %s (written, synced and read back)\n", "購入時のファームウェアを %s に保存しました (書き込み、同期、読み直しを確認済み)\n"), path);
        snprintf(g_orig_new, sizeof g_orig_new, "%s", path);
    } else if (r == BK_SAME) printf(TR("%s exists and is the same as this unit's original firmware; kept\n", "%s はすでにあり、このターゲットの購入時のファームウェアと同じ内容です。そのまま残します\n"), path);
    else printf(TR("WARNING: %s exists but differs from what was read now (the VM changes in use, or another unit has the same BTIF); kept as is\n", "WARNING: %s はすでにありますが、いま読み出した内容と異なります (使用中に VM が変わったか、同じ BTIF の別のターゲットです)。そのまま残します\n"), path);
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
        printf(TR("0x%05X: CRC %s\n", "0x%05X: CRC %s\n"), adr, jl_status_name(r));
        return -1;
    }
    // clone の --all は、同じ中身 (crc_cur == crc_new) でも書く
    if (crc == crc_new && !(g_o.all && crc_cur == crc_new)) {
        printf(TR("0x%05X: already new (crc %04X)\n", "0x%05X: すでに新しい内容です (crc %04X)\n"), adr, crc);
        return 0;
    }
    if (crc != crc_cur) {
        printf(TR("0x%05X: crc %04X is neither the expected old %04X nor the new %04X, stop\n", "0x%05X: crc %04X が期待する元の値 %04X とも新しい値 %04X とも一致しないため、中止します\n"), adr, crc, crc_cur, crc_new);
        return -1;
    }
    if (g_o.dry) {
        printf(TR("0x%05X: dry run, would write (crc %04X -> %04X)\n", "0x%05X: ドライラン、書き込む予定 (crc %04X -> %04X)\n"), adr, crc, crc_new);
        return 1;
    }
    snprintf(label, sizeof label, "0x%05X:", adr);
    for (tries = 1; tries <= SECT_TRIES; tries++) {
        // . は消去で 1 個、書いたページ (すべて 0xFF のページは飛ばす) ごとに 1 個 (1 セクタで最大 17 個)
        dot_begin(label);
        r = x_erase(adr);
        if (r != JL_ST_OK) {
            dot_end(1);
            printf(TR("0x%05X: ERASE %s\n", "0x%05X: ERASE %s\n"), adr, jl_status_name(r));
            return -1;
        }
        dot();
        for (pg = 0; pg < PATCH_SECT; pg += 256u) {
            uint32_t before = jl_sym_bad;

            if (all_ff(data + pg, 256)) continue;
            r = x_prog(adr + pg, data + pg);
            if (r != JL_ST_OK) {
                dot_end(1);
                printf(TR("0x%05X: PROG %s\n", "0x%05X: PROG %s\n"), adr + pg, jl_status_name(r));
                break;
            }
            dot();
            // 記号の LOW が許容を外れた (ローダが取り違えたおそれ): CRC が偶然合った場合に備えて読み返す
            if (jl_sym_bad != before) {
                if (x_read(adr + pg, rb, 256) != JL_ST_OK || memcmp(rb, data + pg, 256) != 0) {
                    dot_end(1);
                    printf(TR("0x%05X: page differs after a disturbed frame\n", "0x%05X: 乱れたフレームのあとでページの内容が異なります\n"), adr + pg);
                    r = JL_ST_VERIFY;
                    break;
                }
            }
        }
        if (r == JL_ST_OK) {
            r = x_crc(adr, &crc);
            if (r == JL_ST_OK && crc == crc_new) {
                dot_end(0);
                printf(TR(" written and verified (crc %04X)\n", " 書き込み、確認しました (crc %04X)\n"), crc);
                return 1;
            }
            dot_end(1);
            printf(TR("0x%05X: crc %04X after writing, expected %04X\n", "0x%05X: 書き込み後の crc %04X、期待値 %04X\n"), adr, crc, crc_new);
        }
        dot_end(1);     // 誤りで抜けたとき、まだ閉じていなければ行を閉じる (閉じていれば何もしない)
        if (r == JL_ST_GUARD || r == JL_ST_PROT || r == JL_ST_WEL) return -1;
        printf(TR("0x%05X: try %d failed, write the sector again\n", "0x%05X: %d 回目が失敗しました。セクタを書き直します\n"), adr, tries);
    }
    return -1;
}

// 書き込みのあと 512KB を読み直し、期待する像と比べる
static int verify_all(const uint8_t *want) {
    uint8_t *img = malloc(PATCH_FLASH);
    uint32_t s;
    int bad = 0;

    if (!img) return 0;
    if (!read_all(img, TR("verify:", "照合:"))) {
        free(img);
        return 0;
    }
    for (s = 0; s < PATCH_FLASH; s += PATCH_SECT) {
        if (memcmp(img + s, want + s, PATCH_SECT) != 0) {
            printf(TR("verify: 0x%05X differs\n", "照合: 0x%05X が異なります\n"), s);
            bad++;
        }
    }
    free(img);
    printf(bad ? TR("verify: %d sectors differ\n", "照合: %d セクタが異なります\n") : TR("verify: 128 sectors match\n", "照合: 128 セクタすべて一致しました\n"), bad);
    return bad == 0;
}

// 遅れの分布を 1 行で表示する (段は <1, 1-2, 2-4, ..., 64-128, >=128 us)
static void hist_print(const char *name, const uint32_t *h) {
    int k;

    printf("%s:", name);
    for (k = 0; k < JL_HIST_N; k++) printf(" %u", h[k]);
    printf("\n");
}

// 台が期待と違って止まるときに、読んだ 512KB から台の BTIF とモニタの版を出す (2027/01/02、ユーザの指示)。
// ISP で読むのでモニタは動いていない。版は 0x60100 のモニタのヘッダを既知の表と比べて求める (pi/backup.c)
static void print_unit(const uint8_t *img) {
    char d[192];

    bk_unit_desc(img, 0, d, sizeof(d));
    printf("%s\n", d);
}

static void summary(uint64_t t0) {
    printf(TR("%u s, %u retries, %u disturbed symbols\n", "%u 秒、再試行 %u、乱れたシンボル %u\n"), (uint32_t)((hal_ns() - t0) / 1000000000u), g_retries, jl_sym_bad);
    // 記号の遅れの分布は開発用なので、--diag のときだけ出す (2027/01/02、公開の前に)
    if (!g_o.diag) return;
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
        printf(TR("the target already has the new firmware, nothing to write\n", "ターゲットはすでに新しいファームウェアです。書き込むものはありません\n"));
        ok = 1;
        session_end(1);
        summary(t0);
        goto out;
    }
    if (!patch_check_orig(p, img)) {
        print_unit(img);
        printf(TR("nothing written\n", "何も書き込んでいません\n"));
        session_end(1);
        goto out;
    }
    printf(TR("the target has the expected original firmware\n", "ターゲットは期待する購入時のファームウェアです\n"));
    if (!save_orig_backup(img)) {
        printf(TR("nothing written\n", "何も書き込んでいません\n"));
        session_end(1);
        goto out;
    }
    if (!patch_apply(p, img, nw)) {
        printf(TR("nothing written\n", "何も書き込んでいません\n"));
        session_end(1);
        goto out;
    }
    printf(TR("patch applied in memory: %d sectors, new SHA-256 matches\n", "メモリ上で差分を適用しました: %d セクタ、新しい SHA-256 が一致\n"), p->nsec);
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
            printf(TR("STOPPED at 0x%05X after %d sectors. Run restore with this unit's origin_<BTIF>.bin to undo\n", "STOPPED: 0x%05X で停止しました (%d セクタを書き込んだあと)。元に戻すには、このターゲットの origin_<BTIF>.bin で restore を実行してください\n"), a, wrote);
            session_end(0);
            summary(t0);
            goto out;
        }
        wrote += r;
    }
    if (g_o.dry) {
        printf(TR("dry run: %d sectors would be written\n", "ドライラン: %d セクタを書き込む予定\n"), wrote);
        ok = 1;
    } else {
        printf(TR("%d sectors written\n", "%d セクタを書き込みました\n"), wrote);
        ok = verify_all(nw);
    }
    session_end(ok);
    summary(t0);
out:
    // origin ファイルを作ったときは、成功でも失敗でも最後の行で知らせる (途中の行は流れて見落としやすいため)。
    // このファイルは書き込みのあとでは作り直せず、PC の vbpc の patch と、購入時の状態に戻す clone で使う
    if (g_orig_new[0]) {
        printf(TR("IMPORTANT: %s is the only backup of this unit's original firmware and cannot be made again after writing. "
                  "vbpc on the PC needs it later (patch, and clone to go back to the original), so copy it to the PC and keep it\n",
                  "重要: %s は、このターゲットの購入時のファームウェアの唯一のバックアップで、書き込みのあとでは作り直せません。"
                  "あとで PC の vbpc (patch と、購入時の状態に戻す clone) で使うので、PC にコピーして保存しておいてください\n"), g_orig_new);
    }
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
        printf(TR("%s is not an original image, nothing done\n", "%s は購入時のイメージではありません。何もしていません\n"), bpath);
        goto out;
    }
    if (!session_start(p)) goto out;
    t0 = hal_ns();
    if (!read_two(img) || !save_backup(img)) {
        session_end(0);
        goto out;
    }
    if (!patch_same_unit(p, img, bk)) {
        print_unit(img);
        printf(TR("the VM or BTIF differs from %s (another unit?)%s\n", "VM か BTIF が %s と一致しません (別のターゲット?)%s\n"), bpath,
               g_o.force ? TR(", --force: go on", "。--force が指定されているため続行します") : TR(", nothing done", "。何もしていません"));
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
            printf(TR("0x%05X: same as the backup\n", "0x%05X: バックアップと同じ内容です\n"), a);
            continue;
        }
        r = write_sector(a, bk + a, jl_crc16(0xFFFFu, img + a, PATCH_SECT), jl_crc16(0xFFFFu, bk + a, PATCH_SECT));
        if (r < 0) {
            printf(TR("STOPPED at 0x%05X after %d sectors\n", "STOPPED: 0x%05X で停止しました (%d セクタを書き込んだあと)\n"), a, wrote);
            session_end(0);
            summary(t0);
            goto out;
        }
        wrote += r;
    }
    if (g_o.dry) {
        printf(TR("dry run: %d sectors would be restored\n", "ドライラン: %d セクタを元に戻す予定\n"), wrote);
        ok = 1;
    } else {
        printf(TR("%d sectors restored\n", "%d セクタを元に戻しました\n"), wrote);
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

// id (2027/01/01): 台を見分ける目印の BTIF (0x7EF00 の 10 バイト) を表示する。512KB は読まない。
// 0x7EF00 の 1 ブロック (256 バイト) を 2 回読み、先頭の 10 バイトが一致したときだけ表示する。
// 表示の並びは backup_<BTIF>_<連番>.bin、origin_<BTIF>.bin と vbpc の dump\orig\<BTIF>.bin と同じ。
// <backup-dir>/origin_<BTIF>.bin (この台の購入時の控え) があるかも知らせる。最後に RESET でアプリを起こす
static int cmd_id(const patch_t *p) {
    uint8_t a[256];
    uint8_t b[256];
    char id[24];
    char path[512];
    uint8_t *bk;
    int ok = 0;
    int ff = 1;
    int i;

    if (!session_start(p)) return 0;
    if (x_read(0x7EF00, a, 256) != JL_ST_OK || x_read(0x7EF00, b, 256) != JL_ST_OK) {
        printf(TR("READ 0x7EF00 failed\n", "READ 0x7EF00 に失敗しました\n"));
        goto done;
    }
    if (memcmp(a, b, 10) != 0) {
        printf(TR("two reads of BTIF (0x7EF00) differ\n", "BTIF (0x7EF00) を 2 回読んだ値が一致しません\n"));
        goto done;
    }
    for (i = 0; i < 10; i++) {
        snprintf(id + 2 * i, 3, "%02x", a[i]);
        if (a[i] != 0xFF) ff = 0;
    }
    printf(TR("BTIF (0x7EF00, 10 bytes): %s\n", "BTIF (0x7EF00、10 バイト): %s\n"), id);
    if (ff) printf(TR("WARNING: BTIF is blank (all FF): this unit cannot be told from others\n", "WARNING: BTIF が空 (すべて FF) です。このターゲットをほかのターゲットと区別できません\n"));
    // 購入時の控えは BTIF の名前で探す (2027/01/02、前は backup.bin の BTIF と比べた)。読めるかも確かめる
    bk_origin_name(g_o.backup_dir, id, path, sizeof path);
    if (access(path, F_OK) != 0) {
        printf(TR("original firmware of this unit: not found (%s)\n", "このターゲットの購入時のファームウェア: 見つかりません (%s)\n"), path);
    } else if ((bk = read_image(path)) == 0) {
        printf(TR("%s: cannot be read\n", "%s: 読み込めません\n"), path);
    } else {
        printf(TR("original firmware of this unit: %s\n", "このターゲットの購入時のファームウェア: %s\n"), path);
        free(bk);
    }
    ok = 1;
done:
    session_end(1);
    return ok;
}

static int cmd_read(const patch_t *p, const char *out) {
    uint8_t *img = malloc(PATCH_FLASH);
    int ok = 0;

    if (!img) return 0;
    if (!session_start(p)) goto done;
    ok = read_two(img) && write_file(out, img, PATCH_FLASH);
    if (ok) printf(TR("saved to %s\n", "%s に保存しました\n"), out);
    session_end(1);
done:
    free(img);
    return ok;
}

// ---- 組み込みのローダ (2027/01/02) ----
// read (.jlp 無し) と clone は、.jlp の代わりに、ローダと表だけを入れた patch_t を作って session_start に渡す。
// session_start はローダの MAP の答えが p->map と同じかを確かめるので、全セクタ用 (16 バイトすべて 0xFF) と
// 読み出し専用 (すべて 0) のローダの取り違えも、そこで止まる
static uint8_t g_ldbuf[0x900];

static void builtin_loader(patch_t *p, int all) {
    const uint32_t *w = all ? g_loader_all : g_loader_ro;
    uint32_t n = all ? (uint32_t)(sizeof g_loader_all / sizeof g_loader_all[0])
                     : (uint32_t)(sizeof g_loader_ro / sizeof g_loader_ro[0]);
    uint32_t i;

    memset(p, 0, sizeof *p);
    // 配列の値は、小さい番地のバイトを下位に並べた 32 ビット (tools/bin2c.pl)。isp_load_start と同じ並びに戻す
    for (i = 0; i < n && i * 4u + 3u < sizeof g_ldbuf; i++) {
        g_ldbuf[i * 4u] = (uint8_t)w[i];
        g_ldbuf[i * 4u + 1u] = (uint8_t)(w[i] >> 8);
        g_ldbuf[i * 4u + 2u] = (uint8_t)(w[i] >> 16);
        g_ldbuf[i * 4u + 3u] = (uint8_t)(w[i] >> 24);
    }
    p->loader = g_ldbuf;
    p->loader_len = i * 4u;
    memset(p->map, all ? 0xFF : 0x00, sizeof p->map);
}

// ---- clone <512KB の像.bin>: ヘッダ、VM、BTIF、key_mac を含む全セクタを像のとおりに書く (2027/01/02) ----
//
// CLAUDE.md の「安全上の注意」の「全体の書き込み」による。vbpc の clone と同じ考え方で、違いは次のとおり:
//   - 全セクタ用のローダ (jlloader.c の WR_ALL=1) を使う。ISP は ROM が受けるので、Flash の中身が壊れても
//     もう一度 ISP に入って書き直せる見込み (ヘッダを消した台で ISP に入れるかは未確認)
//   - CLONE の確かめは、ISP に入る前にする (ローダを待たせないため)。書くセクタの一覧は --dry-run で先に見る
// 1. 像を読み、CLONE と打ってもらう (--dry-run では聞かない)
// 2. ISP に入り、512KB を 2 回読んで一致を確かめ、控え backup_<BTIF>_<連番>.bin を残す (同じ中身の控えがあれば作らない)
// 3. 書く中身 nw = 像。既定では台の BTIF (0x7EF00-0x7FEFF) を nw に差し込む (--copy-btif のときは像のまま)。key_mac は像のまま
// 4. いまの中身と違うセクタ (--all ならすべて) を、番地の大きい方から書く (ヘッダ 0x0000 を最後に)。
//    セクタごとに消去、書き込み、CRC の確認 (write_sector、SECT_TRIES 回までやり直す)
// 5. 512KB を読み直し、nw と全体を比べる
#define BTIF_LO 0x7EF00u
#define BTIF_HI 0x7FF00u

static void print_btif(const char *what, const uint8_t *img) {
    int i;

    printf(TR("BTIF of %s: ", "%sの BTIF: "), what);
    for (i = 0; i < 10; i++) printf("%02x", img[BTIF_LO + (uint32_t)i]);
    printf("\n");
}

static int cmd_clone(const patch_t *p, const char *path) {
    uint8_t *src = read_image(path);
    uint8_t *img = malloc(PATCH_FLASH);
    uint8_t *nw = malloc(PATCH_FLASH);
    char ans[32];
    uint64_t t0;
    uint32_t a;
    int n = 0;
    int wrote = 0;
    int ok = 0;
    int s;

    if (!src || !img || !nw) goto out;
    if (!g_o.dry) {
        printf(TR("clone writes %s to the whole flash, the header (0x00000), VM and key_mac included%s.\n"
                  "If writing stops in the middle, the unit may not start until it is written again with vbpi.\n",
                  "clone は %s を Flash の全体に書き込みます。ヘッダ (0x00000)、VM、key_mac も書き込みます%s。\n"
                  "途中で止まると、vbpi で書き直すまでターゲットが起動しないおそれがあります。\n"),
               path, g_o.copy_btif ? TR(", and BTIF too (--copy-btif)", "。BTIF も書き込みます (--copy-btif)")
                                   : TR(" (the unit keeps its BTIF)", " (ターゲットの BTIF は保持します)"));
        if (g_o.yes) {
            printf(TR("--yes: going on as if CLONE was typed\n", "--yes: CLONE が入力されたものとして続行します\n"));
        } else {
            printf(TR("Type CLONE and Enter to go on (anything else stops): ", "続行するには CLONE と入力して Enter を押してください (それ以外は中止): "));
        }
        fflush(stdout);
        if (!g_o.yes && (fgets(ans, sizeof ans, stdin) == NULL || strcmp(ans, "CLONE\n") != 0)) {
            printf(TR("stopped; nothing done\n", "中止しました。何もしていません\n"));
            goto out;
        }
    }
    if (!session_start(p)) goto out;
    t0 = hal_ns();
    if (!read_two(img) || !save_backup(img)) {
        session_end(0);
        goto out;
    }
    memcpy(nw, src, PATCH_FLASH);
    print_btif(TR("the target", "ターゲット"), img);
    print_btif(TR("the image", "イメージ"), src);
    if (g_o.copy_btif) {
        printf(TR("WARNING: --copy-btif: BTIF is written from the image; this unit will have the image's BTIF\n", "WARNING: --copy-btif: BTIF をイメージから書き込みます。このターゲットの BTIF はイメージのものになります\n"));
    } else {
        memcpy(nw + BTIF_LO, img + BTIF_LO, BTIF_HI - BTIF_LO);
        printf(TR("BTIF (0x%05X-0x%05X) keeps the target's value\n", "BTIF (0x%05X-0x%05X) はターゲットの値を保持します\n"), BTIF_LO, BTIF_HI - 1u);
    }
    for (s = (int)PATCH_NSECT - 1; s >= 0; s--) {
        a = (uint32_t)s * PATCH_SECT;
        if (g_o.all || memcmp(nw + a, img + a, PATCH_SECT) != 0) n++;
    }
    printf(TR("%d sectors to write%s, from high to low addresses\n", "書き込むセクタ %d%s。アドレスの大きい方から書き込みます\n"), n, g_o.all ? " (--all)" : "");
    for (s = (int)PATCH_NSECT - 1; s >= 0; s--) {
        int r;

        a = (uint32_t)s * PATCH_SECT;
        if (!g_o.all && memcmp(nw + a, img + a, PATCH_SECT) == 0) continue;
        r = write_sector(a, nw + a, jl_crc16(0xFFFFu, img + a, PATCH_SECT), jl_crc16(0xFFFFu, nw + a, PATCH_SECT));
        if (r < 0) {
            printf(TR("STOPPED at 0x%05X after %d sectors. Do not give up: run the same clone again\n"
                      "(the backup above has the contents before clone)\n",
                      "STOPPED: 0x%05X で停止しました (%d セクタを書き込んだあと)。同じ clone をもう一度実行してください\n"
                      "(上のバックアップに clone 前の内容があります)\n"), a, wrote);
            session_end(0);
            summary(t0);
            goto out;
        }
        wrote += r;
    }
    if (g_o.dry) {
        printf(TR("dry run: %d sectors would be written\n", "ドライラン: %d セクタを書き込む予定\n"), wrote);
        ok = 1;
    } else {
        printf(TR("%d sectors written\n", "%d セクタを書き込みました\n"), wrote);
        ok = verify_all(nw);
        if (ok) printf(TR("the whole flash matches the image%s\n", "Flash の全体がイメージ%sと一致しました\n"),
                       g_o.copy_btif ? "" : TR(" (with the target's BTIF)", " (ターゲットの BTIF を入れたもの)"));
    }
    session_end(ok);
    summary(t0);
out:
    free(src);
    free(img);
    free(nw);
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

    // 念のため vbpi でも確かめる: 差分のファイルの表 (session_start でローダの表と一致を確かめる) にセクタ 125 が無いこと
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
                    printf(TR("cannot resync with the loader\n", "ローダとの同期を回復できません\n"));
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
        printf(TR("%s already has the new firmware\n", "%s はすでに新しいファームウェアです\n"), in);
    } else if (img && nw && patch_check_orig(p, img) && patch_apply(p, img, nw)) {
        ok = write_file(out, nw, PATCH_FLASH);
        if (ok) printf(TR("%s: %d sectors patched, new SHA-256 matches\n", "%s: %d セクタに差分を適用しました。新しい SHA-256 が一致\n"), out, p->nsec);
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

// vbpi のバージョン (2027/01/02)。メジャー番号は組み込みのローダ (jlloader.c) のバージョンに合わせる。vbpi を変えたらマイナー番号を 1 つ上げる
#define VBPI_MAJOR 7
#define VBPI_MINOR 1

// root でないときは、本製品につなぐ命令に root 権限が要ることをヘルプの最後に知らせる (2027/01/02)。
// sudo を付け忘れてヘルプが出たとき、原因が分かるように
static void usage_root(void) {
    if (geteuid() != 0) {
        printf(TR("\nCommands that connect to the target (all but info and apply) need root: run them with sudo (sudo ./vbpi ...)\n",
                  "\n本製品につなぐコマンド (info と apply 以外) には root 権限が必要です。sudo を付けて実行してください (sudo ./vbpi ...)\n"));
    }
}

static void usage(void) {
    if (g_ja) {
        printf("vbpi %d.%d - Raspberry Pi の GPIO から ISP で VB6816D (BR25) の Flash に書き込みます\n\n"
           "使い方: sudo ./vbpi [オプション] check <差分.jlp>\n"
           "        sudo ./vbpi [オプション] write <差分.jlp>\n"
           "        sudo ./vbpi [オプション] restore <差分.jlp> <origin_BTIF.bin>\n"
           "        sudo ./vbpi [オプション] read <差分.jlp> <出力.bin>\n"
           "        sudo ./vbpi [オプション] read <出力.bin>   (組み込みの読み出し専用ローダを使用。差分ファイルは不要)\n"
           "        sudo ./vbpi [オプション] clone <イメージ.bin>   (使えるオプション: --dry-run、--copy-btif、--all、--yes)\n"
           "                          (512KB のイメージを全体に書き込みます。ヘッダ、VM、key_mac も書き込みます。組み込みの全セクタ用ローダを使用。\n"
           "                          --copy-btif を指定しなければターゲットの BTIF を保持します。CLONE と入力すると続行。--yes なら入力は不要)\n"
           "        sudo ./vbpi [オプション] id [差分.jlp]   (ターゲットの BTIF (0x7EF00 の 10 バイト) を表示します。512KB は読み出しません。差分ファイルは省略可)\n"
           "        sudo ./vbpi [オプション] bench [差分.jlp] [kb]   (kb KB (既定 64) を 25k-200kHz で読み出します。--clk を指定するとそのクロックだけ。差分ファイルは省略可)\n"
           "        sudo ./vbpi [オプション] cmdtest <差分.jlp> [n]   (テーブル外の 0x7D000 へ PROG のフレームを n 個 (既定 200) 送ります)\n"
           "        ./vbpi apply <差分.jlp> <入力.bin> <出力.bin>   (ターゲットは不要、試験用)\n"
           "        ./vbpi info <差分.jlp>\n"
           "オプション:\n"
           "  --dp <gpio>        D+ (ISP のクロック)、既定 17 (ヘッダピン 11 番)\n"
           "  --dm <gpio>        D- (ISP のデータ)、既定 27 (13 番)\n"
           "  --pu <gpio>        4.7k ohm のプルアップの電源、既定 22 (15 番)\n"
           "  --pwr <gpio>       ターゲットの電源スイッチ (HIGH = オン)。既定はなし (手動で操作)\n"
           "  --isp-clk <hz>     ISP のクロック、既定 50000\n"
           "  --clk <hz>         ローダの応答のクロック、既定 200000\n"
           "  --sym-tol <us>     シンボルの LOW の許容誤差、既定 2 (0 = 確認しない)\n"
           "  --ts <us>, --tl <us>  コマンドのシンボル 0 と 1 の LOW、既定 4 と 40 (tl >= 2 ts + 2)\n"
           "  --timeout <秒>     チップ ID の待ち時間、既定 60\n"
           "  --backup-dir <d>   512KB のバックアップの保存先、既定 backup (無ければ作成します)\n"
           "  --dry-run          ERASE と PROG を送信しません\n"
           "  --all              clone: 内容が同じセクタも書き込みます\n"
           "  --copy-btif        clone: イメージの BTIF (0x7EF00-0x7FEFF) も書き込みます\n"
           "  --yes              clone: CLONE の入力を省きます\n"
           "  --force            VM か BTIF がバックアップと一致しなくても restore します\n"
           "  --dp-push          ローダとの通信中、D+ の HIGH をプッシュプルで駆動します\n"
           "  --diag             READ の誤った応答を、読み直した正しい応答と比較して表示します\n", VBPI_MAJOR, VBPI_MINOR);
        usage_root();
        return;
    }
    printf("vbpi %d.%d - write the VB6816D (BR25) flash through ISP from Raspberry Pi GPIO\n\n"
           "usage: sudo ./vbpi [options] check <patch.jlp>\n"
           "       sudo ./vbpi [options] write <patch.jlp>\n"
           "       sudo ./vbpi [options] restore <patch.jlp> <origin_BTIF.bin>\n"
           "       sudo ./vbpi [options] read <patch.jlp> <out.bin>\n"
           "       sudo ./vbpi [options] read <out.bin>   (the built-in read-only loader; no patch file)\n"
           "       sudo ./vbpi [options] clone <image.bin>   (options here: --dry-run, --copy-btif, --all, --yes)\n"
           "                          (write a whole 512KB image, header, VM and key_mac included, with the built-in\n"
           "                          all-sector loader; the unit keeps its BTIF unless --copy-btif; type CLONE to go on, or --yes)\n"
           "       sudo ./vbpi [options] id [patch.jlp]   (show the unit's BTIF (0x7EF00, 10 bytes); reads no 512KB; the patch file is optional)\n"
           "       sudo ./vbpi [options] bench [patch.jlp] [kb]   (read kb KB (default 64) at 25k-200kHz, or at --clk only; the patch file is optional)\n"
           "       sudo ./vbpi [options] cmdtest <patch.jlp> [n]   (n PROG frames (default 200) to 0x7D000, outside the map)\n"
           "       ./vbpi apply <patch.jlp> <in.bin> <out.bin>   (no target, for tests)\n"
           "       ./vbpi info <patch.jlp>\n"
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
           "  --backup-dir <d>   where the 512KB backups go, default backup (made if missing)\n"
           "  --dry-run          send no ERASE or PROG\n"
           "  --all              clone: also write the sectors that are already the same\n"
           "  --copy-btif        clone: also write BTIF (0x7EF00-0x7FEFF) from the image\n"
           "  --yes              clone: do not ask for CLONE\n"
           "  --force            restore even if the VM or BTIF differs from the backup\n"
           "  --dp-push          drive D+ high (push-pull) while talking to the loader\n"
           "  --diag             compare each bad READ response with the good one read again\n", VBPI_MAJOR, VBPI_MINOR);
    usage_root();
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
    lang_init();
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
    g_o.backup_dir = BK_DEFAULT;
    for (i = 1; i < argc && strncmp(argv[i], "--", 2) == 0; i++) {
        const char *a = argv[i];
        int has = i + 1 < argc;

        if (strcmp(a, "--version") == 0) {
            printf("vbpi %d.%d\n", VBPI_MAJOR, VBPI_MINOR);
            return 0;
        } else         if (strcmp(a, "--dry-run") == 0) {
            g_o.dry = 1;
        } else if (strcmp(a, "--force") == 0) {
            g_o.force = 1;
        } else if (strcmp(a, "--dp-push") == 0) {
            g_o.dp_push = 1;
        } else if (strcmp(a, "--diag") == 0) {
            g_o.diag = 1;
        } else if (strcmp(a, "--all") == 0) {
            g_o.all = 1;
        } else if (strcmp(a, "--copy-btif") == 0) {
            g_o.copy_btif = 1;
        } else if (strcmp(a, "--yes") == 0) {
            g_o.yes = 1;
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
                printf(TR("unknown option %s\n", "不明なオプション %s です\n"), a);
                return 2;
            }
        } else {
            printf(TR("bad option %s\n", "オプション %s が正しくありません\n"), a);
            usage();
            return 2;
        }
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    cmd = argv[i++];
    // 本製品につなぐ命令は root で動かす (2027/01/02)。root でないと実時間の優先度 (SCHED_FIFO) と mlockall が取れず、
    // チップ ID が取れないことがある。つなぐ前にヘルプと root が要ることを出して止める
    if (geteuid() != 0 && strcmp(cmd, "info") != 0 && strcmp(cmd, "apply") != 0) {
        usage();
        return 2;
    }
    // 本製品につなぐ命令は、最初の行に vbpi のバージョンを出す (ログで使ったツールの版が分かるように)
    if (strcmp(cmd, "info") != 0 && strcmp(cmd, "apply") != 0) {
        printf("vbpi %d.%d\n", VBPI_MAJOR, VBPI_MINOR);
    }
    {
        int pins[4] = {g_o.pins.dp, g_o.pins.dm, g_o.pins.pu, g_o.pins.pwr};
        int a, b;

        for (a = 0; a < 4; a++) {
            if (a == 3 && pins[a] < 0) continue;
            if (pins[a] < 2 || pins[a] > 27) {
                printf(TR("GPIO %d: use 2-27\n", "GPIO %d: 2-27 を指定してください\n"), pins[a]);
                return 2;
            }
            for (b = 0; b < a; b++) {
                if (pins[a] == pins[b]) {
                    printf(TR("GPIO %d is used twice\n", "GPIO %d が重複しています\n"), pins[a]);
                    return 2;
                }
            }
        }
    }
    if (g_o.pins.isp_hz < 1000 || g_o.pins.isp_hz > 100000 || g_o.clk_hz < 1000 || g_o.clk_hz > 200000) {
        printf(TR("clock out of range (ISP 1000-100000 Hz, loader 1000-200000 Hz)\n", "クロックが範囲外です (ISP は 1000-100000 Hz、ローダは 1000-200000 Hz)\n"));
        return 2;
    }
    // ローダは物差しの「長」が「短」の 2 倍未満なら SYNC の誤りにする。余裕を見て 2 倍 + 2us 以上
    if (g_o.ts_us < 2 || g_o.tl_us < g_o.ts_us * 2u + 2u || g_o.tl_us > 200) {
        printf(TR("symbol length out of range (ts >= 2, tl >= 2 ts + 2, tl <= 200 us)\n", "シンボルの長さが範囲外です (ts >= 2、tl >= 2 ts + 2、tl <= 200 us)\n"));
        return 2;
    }
    // clone の --all、--copy-btif、--yes は clone だけ (ほかの命令で書く範囲を変えないため)
    if ((g_o.all || g_o.copy_btif || g_o.yes) && strcmp(cmd, "clone") != 0) {
        printf(TR("--all, --copy-btif and --yes are only for clone\n", "--all、--copy-btif、--yes は clone でのみ使えます\n"));
        return 2;
    }
    // 読むだけの命令の .jlp を省く (2027/01/02): id と bench は、.jlp を渡さなければ組み込みの読み出し専用のローダを使う。
    // session_start が .jlp から使うのはローダと表 (MAP) だけなので、id と bench の動きは .jlp のときと同じ。
    // bench の引数が 1 つで数なら kb とみなす (bench <kb>)。数でなければ今までどおり .jlp (bench <差分.jlp>)
    if ((strcmp(cmd, "id") == 0 && argc - i == 0) ||
        (strcmp(cmd, "bench") == 0 && (argc - i == 0 || (argc - i == 1 && num(argv[i], &kb))))) {
        if (strcmp(cmd, "bench") == 0 && argc - i == 1 && (kb < 1 || kb > 512)) {
            usage();
            return 2;
        }
        builtin_loader(p, 0);
        ok = strcmp(cmd, "id") == 0 ? cmd_id(p) : cmd_bench(p, argc - i == 1 ? kb : 64);
        free(p);
        return ok ? 0 : 1;
    }
    if (i >= argc) {
        usage();
        return 2;
    }
    // .jlp を使わない命令 (2027/01/02): read <out.bin> は読み出し専用の、clone <image.bin> は全セクタ用の組み込みのローダ
    if ((strcmp(cmd, "read") == 0 || strcmp(cmd, "clone") == 0) && argc - i == 1) {
        if (g_o.force) {
            printf(TR("--force is not for %s\n", "--force は %s には使えません\n"), cmd);
            return 2;
        }
        builtin_loader(p, strcmp(cmd, "clone") == 0);
        ok = strcmp(cmd, "clone") == 0 ? cmd_clone(p, argv[i]) : cmd_read(p, argv[i]);
        free(p);
        return ok ? 0 : 1;
    }
    if (strcmp(cmd, "clone") == 0) {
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
    else if (strcmp(cmd, "id") == 0 && argc - i == 1) ok = cmd_id(p);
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
