// backup.c - vbpi と vbpc が書く前に残す 512KB の控え (2027/01/02、ユーザの指示)
//
// vbpi (pi/main.c) と vbpc (tools/vbpc/vbpc.c) が同じものを使う。決まり:
//   置き場所: 控えのディレクトリ。既定はカレントディレクトリの backup で、どちらも --backup-dir で変えられる。
//     個体ごとには分けない。無ければ作る (1 段だけ。親のディレクトリが無ければ作れない)。
//     作れなければ控えを残さず BK_ERR を返す。呼び出し側は何も書かずに止まる
//   名前: backup_<BTIF の 10 バイトの 16 進の小文字>_<連番>.bin。連番は 10 進で 4 けた以上 (0001 から)。
//     同じ BTIF の控えのうちいちばん大きい番号 + 1。消して空いた番号は使わないので、番号の大きい方が新しい。
//     時刻は入れない (Raspberry Pi には時計が無く、ネットワークが無いと時刻がずれるため)
//   同じ中身なら作らない: 読んだ 512KB が、同じ BTIF のいちばん新しい控えか origin_<BTIF>.bin と同じなら
//     新しいファイルを作らず BK_SAME を返す (check や --dry-run を繰り返しても控えが増えないため)
//   origin_<BTIF>.bin: 購入時のファームウェアの控え。vbpi の check と write が、読んだ 512KB が元の像の SHA-256 と
//     一致したときだけ作る (呼び出し側で確かめる)。もうあれば作らない (上書きしない)。読み取り専用で作る
//   どのファイルも O_EXCL で作り (すでにあるファイルを上書きしない)、fsync で書き出し、読み戻して照合する。
//     照合が合わなければ壊れたファイルを消し、BK_ERR を返す
// Linux (vbpi) と Windows の MinGW (vbpc、hal_none の vbpi) の両方でビルドする
#include "backup.h"
#include "lang.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <dirent.h>
#ifdef _WIN32
#include <io.h>
#include <direct.h>
#define fsync _commit
#define BK_SEP "\\"
#define BK_MKDIR(d) _mkdir(d)
#else
#include <unistd.h>
#define BK_SEP "/"
#define BK_MKDIR(d) mkdir((d), 0755)
#endif
#ifndef O_BINARY
#define O_BINARY 0
#endif

#define BK_TRIES 100            // 番号が重なったとき (ほかの実行が同時に作った)、次の番号で作り直す回数

char bk_msg[512];

void bk_id(const uint8_t *btif10, char *id) {
    int i;

    for (i = 0; i < 10; i++) snprintf(id + 2 * i, 3, "%02x", btif10[i]);
}

void bk_origin_name(const char *dir, const char *id, char *path, size_t n) {
    snprintf(path, n, "%s" BK_SEP "origin_%s.bin", dir, id);
}

static int is_dir(const char *d) {
    struct stat st;

    return stat(d, &st) == 0 && S_ISDIR(st.st_mode);
}

int bk_dir(const char *dir) {
    int e;

    if (is_dir(dir)) return 1;
    if (BK_MKDIR(dir) == 0) return 1;
    e = errno;
    if (is_dir(dir)) return 1;          // 同時に作られた
    if (e == EEXIST) {
        snprintf(bk_msg, sizeof bk_msg, TR("cannot create the backup directory %s: a file of that name exists", "バックアップ用ディレクトリ %s を作成できません: 同じ名前のファイルがあります"), dir);
        return 0;
    }
    snprintf(bk_msg, sizeof bk_msg, TR("cannot create the backup directory %s: %s", "バックアップ用ディレクトリ %s を作成できません: %s"), dir, strerror(e));
    return 0;
}

// path の中身が 512KB で img と同じか (読めない、大きさが違うときも 0)
static int same_file(const char *path, const uint8_t *img) {
    FILE *f = fopen(path, "rb");
    uint8_t *d;
    int ok;

    if (!f) return 0;
    d = malloc(BK_SIZE + 1u);
    ok = d && fread(d, 1, BK_SIZE + 1u, f) == BK_SIZE && memcmp(d, img, BK_SIZE) == 0;
    free(d);
    fclose(f);
    return ok;
}

// path を新しく作って img を書く (ro = 1 なら読み取り専用)。戻り値: 1 = 作った、0 = 誤り (bk_msg)、-1 = もうある
static int write_new(const char *path, const uint8_t *img, int ro) {
    int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_BINARY, ro ? 0444 : 0644);
    size_t done = 0;
    int ok;

    if (fd < 0) {
        if (errno == EEXIST) return -1;
        snprintf(bk_msg, sizeof bk_msg, TR("cannot create %s: %s", "%s を作成できません: %s"), path, strerror(errno));
        return 0;
    }
    while (done < BK_SIZE) {
        long w = (long)write(fd, img + done, (unsigned)(BK_SIZE - done));

        if (w <= 0) break;
        done += (size_t)w;
    }
    ok = done == BK_SIZE;
    ok = (fsync(fd) == 0) && ok;
    ok = (close(fd) == 0) && ok;
    ok = ok && same_file(path, img);
    if (!ok) {
        chmod(path, 0644);              // 読み取り専用のままでは Windows で消せない
        remove(path);
        snprintf(bk_msg, sizeof bk_msg, TR("cannot write %s (or it reads back wrong); removed", "%s を書き込めないか、読み直した内容が一致しません。削除しました"), path);
        return 0;
    }
    return 1;
}

// 同じ BTIF の控え backup_<id>_<番号>.bin のいちばん大きい番号 (無ければ 0)。ディレクトリが読めなければ -1
static long last_no(const char *dir, const char *id) {
    DIR *d = opendir(dir);
    struct dirent *e;
    char pre[40];
    size_t pl;
    long max = 0;

    if (!d) return -1;
    snprintf(pre, sizeof pre, "backup_%s_", id);
    pl = strlen(pre);
    while ((e = readdir(d)) != NULL) {
        const char *s = e->d_name;
        char *end;
        unsigned long v;

        if (strncmp(s, pre, pl) != 0) continue;
        s += pl;
        if (*s < '0' || *s > '9') continue;
        v = strtoul(s, &end, 10);
        if (strcmp(end, ".bin") != 0 || v > 99999999ul) continue;
        if ((long)v > max) max = (long)v;
    }
    closedir(d);
    return max;
}

int bk_save(const char *dir, const uint8_t *img, char *path, size_t n) {
    char id[24];
    long no;
    int i;

    bk_msg[0] = 0;
    if (!bk_dir(dir)) return BK_ERR;
    bk_id(img + BK_BTIF, id);
    no = last_no(dir, id);
    if (no < 0) {
        snprintf(bk_msg, sizeof bk_msg, TR("cannot read the backup directory %s: %s", "バックアップ用ディレクトリ %s を読み込めません: %s"), dir, strerror(errno));
        return BK_ERR;
    }
    if (no > 0) {
        snprintf(path, n, "%s" BK_SEP "backup_%s_%04ld.bin", dir, id, no);
        if (same_file(path, img)) return BK_SAME;
    }
    bk_origin_name(dir, id, path, n);
    if (same_file(path, img)) return BK_SAME;
    for (i = 1; i <= BK_TRIES; i++) {
        int r;

        snprintf(path, n, "%s" BK_SEP "backup_%s_%04ld.bin", dir, id, no + i);
        r = write_new(path, img, 0);
        if (r == 1) return BK_NEW;
        if (r == 0) return BK_ERR;
    }
    snprintf(bk_msg, sizeof bk_msg, TR("no free number for backup_%s_*.bin in %s", "backup_%s_*.bin の空き番号が %s にありません"), id, dir);
    return BK_ERR;
}

int bk_origin(const char *dir, const uint8_t *img, char *path, size_t n) {
    char id[24];
    int r;

    bk_msg[0] = 0;
    if (!bk_dir(dir)) return BK_ERR;
    bk_id(img + BK_BTIF, id);
    bk_origin_name(dir, id, path, n);
    r = write_new(path, img, 1);
    if (r == 1) return BK_NEW;
    if (r == 0) return BK_ERR;
    return same_file(path, img) ? BK_SAME : BK_DIFF;
}

// 既知の常駐モニタ (2027/01/02)。Flash 0x60100 のヘッダ (目印 "JMON"、本体の長さ、本体の 32 ビットの語の和、0) で見分ける。
// 値は dump の fw1.jlp-fw5.bin の像から調べた。fw1 (b1_fw4) と fw2 (b1_fw4a) のモニタは同じ
static const struct {
    uint32_t len, sum;
    unsigned int ver;
    const char *fw;
} mon_known[] = {
    {6308u, 0x455DB72Au, 4u, "b1_fw4, b1_fw4a"},
    {6572u, 0x522F8F4Bu, 5u, "b1_fw5"},
    {6620u, 0x7ABC39AFu, 6u, "b1_fw6"},
    {6896u, 0x86D12B5Cu, 7u, "b1_fw7"},
};

#define MON_HDR_ADR 0x60100u
#define MON_MAGIC   0x4E4F4D4Au     // "JMON" (小さい方から 'J' 'M' 'O' 'N')

static uint32_t le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

// 512KB の img から、台の BTIF と常駐モニタの版を 1 行 (改行なし) にする。止まるときに台を見分けるため。
// live_ver はモニタが答えた版 (vbpc)。0 なら img のヘッダを表と比べて求める (vbpi)
void bk_unit_desc(const uint8_t *img, unsigned int live_ver, char *out, size_t n) {
    char id[24], mon[96];
    uint32_t len, sum;
    size_t i;

    bk_id(img + BK_BTIF, id);
    len = le32(img + MON_HDR_ADR + 4);
    sum = le32(img + MON_HDR_ADR + 8);
    if (le32(img + MON_HDR_ADR) != MON_MAGIC) {
        // ヘッダが無い。モニタが答えたなら (RAM に送った試験版など) その版だけを書く
        if (live_ver) snprintf(mon, sizeof mon, TR("monitor version %u", "モニタのバージョン %u"), live_ver);
        else snprintf(mon, sizeof mon, "%s", TR("no monitor", "モニタなし"));
    } else {
        const char *fw = NULL;
        unsigned int ver = 0;

        for (i = 0; i < sizeof mon_known / sizeof mon_known[0]; i++) {
            if (mon_known[i].len == len && mon_known[i].sum == sum) {
                ver = mon_known[i].ver;
                fw = mon_known[i].fw;
            }
        }
        if (live_ver && fw && ver == live_ver) {
            snprintf(mon, sizeof mon, TR("monitor version %u (%s)", "モニタのバージョン %u (%s)"), live_ver, fw);
        } else if (live_ver) {
            snprintf(mon, sizeof mon, TR("monitor version %u", "モニタのバージョン %u"), live_ver);
        } else if (fw) {
            snprintf(mon, sizeof mon, TR("monitor version %u (%s)", "モニタのバージョン %u (%s)"), ver, fw);
        } else {
            snprintf(mon, sizeof mon, TR("unknown monitor (length %u, sum %08X)", "不明なモニタ (長さ %u、和 %08X)"),
                     (unsigned int)len, (unsigned int)sum);
        }
    }
    snprintf(out, n, TR("target: BTIF %s, %s", "ターゲット: BTIF %s、%s"), id, mon);
}
