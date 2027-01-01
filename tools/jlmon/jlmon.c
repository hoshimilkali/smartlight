// jlmon.c - VB6816D の常駐のモニタ (USB の仮想 COM ポート) で Flash を読み書きする道具 (2026/12/26)
//
// 使い方は usage() を見よ。命令の形は wlink に似せた (status、dump、flash、erase、reset)。read と verify は esptool から取った。
// flash は flashrom と同じく、ファイルの中身といまの中身をセクタ (4KB) ごとに比べ、違うセクタだけを消去して書く。
// 守るセクタ (起動してモニタに入るまでに使う範囲。CLAUDE.md の「安全上の注意」) は書かない。
// 書いてよいかはモニタの I の答え (wr のあとの範囲の組) で決め、下の名前の表は表示と照合だけに使う。
//
// ビルド (Windows、Strawberry Perl の gcc):
//   cd tools\jlmon
//   C:\Strawberry\c\bin\gcc -O2 -Wall -o jlmon.exe jlmon.c mon.c serial.c fileio.c ..\..\pi\patch.c ..\..\pi\sha256.c -lsetupapi
// (patch と register のため、vbisp の差分の処理 pi/patch.c と sha256.c も入れる。2026/12/31)
// X: (ch32 の共有) の上で作ると FreeBSD の実行の許可が付かず、Windows から実行すると「アクセスが拒否された」になる。
// ch32 で chmod +x tools/jlmon/jlmon.exe を付けてから使う (2026/12/26)

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "serial.h"
#include "mon.h"
#include "fileio.h"
#include "../../pi/patch.h"

// 守るセクタの名前 (docs/progress.md の「モニタの書ける範囲を広げる」の表)
struct pname {
    unsigned int lo, hi;
    const char *name;
    const char *what;
};
static const struct pname g_pnames[] = {
    {0x00000, 0x01000, "header", "flash header and uboot"},
    {0x01000, 0x02000, "config", "isd_config.ini, file list, app entry"},
    {0x02000, 0x03000, "boot-cb", "functions given to ROM 0x117FC0"},
    {0x04000, 0x05000, "main", "boot info copy, first call of main (hook)"},
    {0x0F000, 0x10000, "boot-fn", "functions called before main"},
    {0x16000, 0x17000, "wdt", "watchdog off (called by the hook)"},
    {0x46000, 0x47000, "hook", "bh_tramp, boot_entry"},
    {0x4B000, 0x4F000, "data", "initial values of .data"},
    {0x60000, 0x62000, "monitor", "resident monitor and brighthook"},
    {0x7F000, 0x80000, "key_mac", "key_mac (reserved)"},
};
#define NPNAME (sizeof(g_pnames) / sizeof(g_pnames[0]))

// 設定 (コマンドラインのオプション)
static struct {
    const char *port;       // --port COMn (無ければ VID と PID で探す)
    const char *log;        // --log file
    unsigned int wait_s;    // --wait 秒 (ポートが現れるのを待つ時間)
    int dry;                // --dry-run
    int have_adr;
    unsigned int adr;       // --address
    int have_len;
    unsigned int len;       // --length
    const char *backup;     // --backup file
    enum ffmt fmt;          // --format
    int all;                // --all (同じセクタも書く)
    int force;              // --force (守るセクタが違っても進む)
    int reset;              // --reset (終わりに Q)
    const char *orig;       // --orig file (patch の購入時のファームウェア)
} g_opt = {"", NULL, 90, 0, 0, 0, 0, 0, NULL, F_AUTO, 0, 0, 0, NULL};

static struct mon_info g_mi;
static uint8_t g_cur[FLASH_SIZE];       // いまの中身 (read で読んだもの)
static struct fimage g_im;              // flash と verify のファイル

static void usage(void) {
    printf(
        "jlmon - read and write the VB6816D flash through the resident monitor (USB CDC)\n"
        "\n"
        "usage: jlmon [options] <command> [args]\n"
        "commands:\n"
        "  status                       show the monitor info, the write window and the protected sectors\n"
        "  dump <address> <length>      print hex and ASCII\n"
        "  read <address> <length> <file>   save to .bin, .hex (Intel HEX) or .srec (S-record)\n"
        "  flash <file>                 write only the sectors that differ (.bin, .hex, .srec, .img of mkwrimg.pl)\n"
        "  erase                        erase sectors (--address and --length, 4KB units)\n"
        "  verify <file>                compare the flash with the file\n"
        "  patch <patch.jlp>            apply a vbisp patch file to this unit's original firmware (dump\\orig\\<BTIF>.bin)\n"
        "                               and write the sectors that differ (VM and BTIF keep the target's values)\n"
        "  register <backup.bin> <patch.jlp>  check that backup.bin (vbisp) is the original firmware of the patch\n"
        "                               and copy it to dump\\orig\\<BTIF>.bin (no target needed)\n"
        "  reset                        reset the target (Q); the app starts\n"
        "  term                         talk to the monitor (Backspace edits the line, Enter sends it, Ctrl+] quits)\n"
        "options:\n"
        "  --port COMn       port name (default: find VID 1209 PID 0002)\n"
        "  --wait <s>        seconds to wait for the port to appear (default 90)\n"
        "  --log <file>      log the commands and answers\n"
        "  --address <a>     where a .bin goes (flash, verify) or the erase start\n"
        "  --length <n>      erase length\n"
        "  --format <f>      bin, hex, srec or img (default: from the file name)\n"
        "  --backup <file>   where to save the 512KB backup before writing (default dump\\jlmon_<time>.bin)\n"
        "  --dry-run         show what would be written, write nothing\n"
        "  --all             also write sectors that are already the same\n"
        "  --force           go on when a protected sector differs from the file (it is still not written)\n"
        "  --reset           reset the target at the end\n"
        "  --orig <file>     patch: use this original firmware instead of dump\\orig\\<BTIF>.bin\n"
        "numbers: decimal or 0x... (hex)\n"
        "The monitor waits about 3 s after power-on for the PC: start jlmon first, then power the target.\n");
}

static int parse_num(const char *s, unsigned int *v) {
    char *e;
    unsigned long x = strtoul(s, &e, 0);

    if (s[0] == 0 || *e != 0 || x > 0xFFFFFFFFul) {
        fprintf(stderr, "[ERROR] bad number [%s]\n", s);
        return 0;
    }
    *v = (unsigned int)x;
    return 1;
}

// セクタの番地の守るセクタの名前 (表に無ければ NULL)
static const struct pname *pname_of(unsigned int adr) {
    unsigned int i;

    for (i = 0; i < NPNAME; i++) {
        if (adr >= g_pnames[i].lo && adr < g_pnames[i].hi) {
            return &g_pnames[i];
        }
    }
    return NULL;
}

static const char *pname_str(unsigned int adr) {
    const struct pname *p = pname_of(adr);

    return p ? p->name : "outside window";
}

static int sector_writable(unsigned int adr) {
    return mon_in_window(&g_mi, adr, SECTOR);
}

// 名前の表とモニタの範囲が合っているかを確かめ、違うセクタの数を返す (警告だけ)
static unsigned int check_table(int verbose) {
    unsigned int s, bad = 0;

    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR;
        int prot_mon = !sector_writable(a);
        int prot_tab = pname_of(a) != NULL;
        if (prot_mon != prot_tab) {
            bad++;
            if (verbose) {
                printf("[WARN] sector 0x%05X: monitor says %s, jlmon's table says %s\n", a,
                       prot_mon ? "protected" : "writable", prot_tab ? "protected" : "writable");
            }
        }
    }
    if (bad && !verbose) {
        printf("[WARN] %u sectors: the monitor's write window differs from jlmon's table of protected sectors "
               "(monitor version %u; the window decides)\n", bad, g_mi.ver);
    }
    return bad;
}

static int jl_connect(void) {
    char used[64];

    if (!mon_connect(g_opt.port, g_opt.wait_s, used, sizeof(used))) {
        return 0;
    }
    if (!mon_get_info(&g_mi)) {
        fprintf(stderr, "[ERROR] unexpected INFO answer [%s]\n", g_mi.line);
        mon_close();
        return 0;
    }
    printf("[INFO] monitor version %u, JEDEC %06X, SR1 %02X, SR2 %02X, %u write windows\n", g_mi.ver, g_mi.jedec, g_mi.sr1,
           g_mi.sr2, g_mi.nwin);
    if ((g_mi.sr1 & 0xFCu) != 0) {
        // 保護のビット (BP0-4、SRP0) が立っていたら、書かずにユーザと相談する (CLAUDE.md の「安全上の注意」)
        printf("[WARN] SR1 has protection bits set (%02X): the monitor will refuse to write\n", g_mi.sr1);
    }
    return 1;
}

// 終わりの処理: --reset なら Q を送る。送らなければ、ポートを閉じて 10 秒でモニタがリセットすることを知らせる
static void finish(void) {
    if (g_opt.reset) {
        if (mon_reset()) {
            printf("[INFO] reset sent; the app starts\n");
        } else {
            printf("[WARN] no answer to reset\n");
        }
    } else {
        printf("[INFO] the monitor resets the target 10 s after the port is closed (or run: jlmon reset)\n");
    }
    mon_close();
}

// 512KB をいまの中身として読む
static int read_all_flash(void) {
    printf("[INFO] reading 512KB\n");
    return mon_read(0, FLASH_SIZE, g_cur, 1);
}

// いまの中身を控えとして保存する (--backup か dump\jlmon_<時刻>.bin)
static int save_backup(void) {
    char name[MAX_PATH];
    const char *path = g_opt.backup;

    if (path == NULL) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        DWORD at = GetFileAttributesA("dump");
        int d = at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY);
        snprintf(name, sizeof(name), "%sjlmon_%04d%02d%02d_%02d%02d%02d.bin", d ? "dump\\" : "", tm->tm_year + 1900,
                 tm->tm_mon + 1, tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec);
        path = name;
    }
    if (!file_save(path, F_BIN, 0, FLASH_SIZE, g_cur)) {
        return 0;
    }
    printf("[INFO] backup of 512KB saved to %s\n", path);
    return 1;
}

static int cmd_status(void) {
    unsigned int i, s;

    printf("[INFO] %s\n", g_mi.line);
    for (i = 0; i < g_mi.nwin; i++) {
        printf("[INFO] write window %u: 0x%05X-0x%05X (%u sectors)\n", i + 1, g_mi.lo[i], g_mi.hi[i] - 1,
               (g_mi.hi[i] - g_mi.lo[i]) / SECTOR);
    }
    // 守るセクタ (範囲の外) を、続いているものをまとめて名前と一緒に出す
    for (s = 0; s < NSECT;) {
        unsigned int a = s * SECTOR, e = s;
        const struct pname *p;
        if (sector_writable(a)) {
            s++;
            continue;
        }
        p = pname_of(a);
        while (e + 1 < NSECT && !sector_writable((e + 1) * SECTOR) && pname_of((e + 1) * SECTOR) == p) {
            e++;
        }
        printf("[INFO] protected 0x%05X-0x%05X %-8s %s\n", a, (e + 1) * SECTOR - 1, p ? p->name : "-",
               p ? p->what : "(outside the write window)");
        s = e + 1;
    }
    check_table(1);
    return 1;
}

// 番地と長さを 0x100 の区切りに広げて読む。*a0 に読んだ先頭を返す。buf は g_cur を使う
static int read_aligned(unsigned int adr, unsigned int len, unsigned int *a0) {
    unsigned int s = adr & ~(PAGE - 1u);
    unsigned int e = (adr + len + PAGE - 1u) & ~(PAGE - 1u);

    if (len == 0 || adr >= FLASH_SIZE || len > FLASH_SIZE - adr) {
        fprintf(stderr, "[ERROR] range 0x%X + 0x%X is outside the 512KB flash\n", adr, len);
        return 0;
    }
    *a0 = s;
    return mon_read(s, e - s, g_cur, e - s >= 0x10000u);
}

static int cmd_dump(unsigned int adr, unsigned int len) {
    unsigned int a0, a;

    if (!read_aligned(adr, len, &a0)) {
        return 0;
    }
    for (a = adr & ~15u; a < adr + len; a += 16) {
        unsigned int k;
        printf("%05X: ", a);
        for (k = 0; k < 16; k++) {
            if (a + k >= adr && a + k < adr + len) {
                printf("%02X ", g_cur[a + k - a0]);
            } else {
                printf("   ");
            }
        }
        printf(" ");
        for (k = 0; k < 16; k++) {
            unsigned char c = (a + k >= adr && a + k < adr + len) ? g_cur[a + k - a0] : ' ';
            putchar(c >= 0x20 && c < 0x7F ? c : '.');
        }
        printf("\n");
    }
    return 1;
}

static int cmd_read(unsigned int adr, unsigned int len, const char *path) {
    unsigned int a0;

    if (!read_aligned(adr, len, &a0)) {
        return 0;
    }
    if (!file_save(path, g_opt.fmt, adr, len, g_cur + (adr - a0))) {
        return 0;
    }
    printf("[INFO] 0x%05X-0x%05X saved to %s\n", adr, adr + len - 1, path);
    return 1;
}

// セクタの扱い (flash)
enum sact { A_NONE, A_SAME, A_WRITE, A_PROT_SAME, A_PROT_DIFF, A_IMG_BAD };

// いまの中身 g_cur (読んだもの) に g_im を重ねて、違うセクタを書く (flash と patch が使う)
static int flash_cur(void) {
    static uint8_t nw[FLASH_SIZE];          // 書いたあとの中身 (いまの中身にファイルのバイトを重ねたもの)
    enum sact act[NSECT];
    unsigned int s, nwrite = 0, nsame = 0, nprot = 0, npdiff = 0, nbad = 0, done = 0;
    ULONGLONG t0;

    memcpy(nw, g_cur, FLASH_SIZE);
    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR, k, touched = 0;
        for (k = 0; k < SECTOR; k++) {
            if (g_im.mask[a + k]) {
                nw[a + k] = g_im.data[a + k];
                touched = 1;
            }
        }
        act[s] = A_NONE;
        if (!touched) {
            continue;
        }
        if (g_im.is_img) {
            // 像は、いまの CRC が元の CRC か新しい CRC のときだけ書く (cdc_write.ps1、ドングルの ISP_WRITE と同じ)
            unsigned int now = crc16(g_cur + a, SECTOR);
            if (now != g_im.img_old[s] && now != g_im.img_new[s]) {
                printf("[ERROR] 0x%05X: crc %04X is neither the image's old %04X nor new %04X\n", a, now, g_im.img_old[s],
                       g_im.img_new[s]);
                act[s] = A_IMG_BAD;
                nbad++;
                continue;
            }
        }
        if (memcmp(nw + a, g_cur + a, SECTOR) == 0) {
            if (!sector_writable(a)) {
                act[s] = A_PROT_SAME;
                nprot++;
            } else if (g_opt.all) {
                act[s] = A_WRITE;
                nwrite++;
            } else {
                act[s] = A_SAME;
                nsame++;
            }
        } else if (!sector_writable(a)) {
            act[s] = A_PROT_DIFF;
            npdiff++;
            printf("[%s] 0x%05X %s: protected, differs from the file (not written)\n", g_opt.force ? "WARN" : "ERROR", a,
                   pname_str(a));
        } else {
            act[s] = A_WRITE;
            nwrite++;
        }
    }
    printf("[INFO] %u sectors to write, %u same, %u protected and same, %u protected and different\n", nwrite, nsame, nprot,
           npdiff);
    if (nbad || (npdiff && !g_opt.force)) {
        printf("[ERROR] nothing written%s\n", npdiff && !g_opt.force ? " (use --force to skip the protected sectors)" : "");
        return 0;
    }
    if (g_opt.dry) {
        for (s = 0; s < NSECT; s++) {
            if (act[s] == A_WRITE) {
                printf("[INFO] dry run: would write 0x%05X (crc %04X -> %04X)\n", s * SECTOR, crc16(g_cur + s * SECTOR, SECTOR),
                       crc16(nw + s * SECTOR, SECTOR));
            }
        }
        return 1;
    }
    if (nwrite == 0) {
        printf("[INFO] nothing to write\n");
        return 1;
    }
    if (!save_backup()) {
        return 0;
    }
    t0 = GetTickCount64();
    for (s = 0; s < NSECT; s++) {
        static uint8_t rb[SECTOR];
        unsigned int a = s * SECTOR, p;
        if (act[s] != A_WRITE) {
            continue;
        }
        if (!mon_erase(a)) {
            return 0;
        }
        for (p = 0; p < SECTOR; p += PAGE) {
            if (!mon_prog_page(a + p, nw + a + p)) {
                return 0;
            }
        }
        // 書いたセクタを読み直して比べる
        if (!mon_read(a, SECTOR, rb, 0) || memcmp(rb, nw + a, SECTOR) != 0) {
            printf("[ERROR] 0x%05X: read back differs\n", a);
            return 0;
        }
        done++;
        printf("[INFO] 0x%05X written and verified, crc %04X (%u/%u)\n", a, crc16(nw + a, SECTOR), done, nwrite);
    }
    printf("[INFO] flash done: %u sectors in %u ms\n", done, (unsigned int)(GetTickCount64() - t0));
    return 1;
}

static int cmd_flash(void) {
    if (!read_all_flash()) {
        return 0;
    }
    return flash_cur();
}

// ---- 差分のファイル (.jlp) を、その台の購入時のファームウェアの控えに当てて書く (2026/12/31) ----
//
// 差分のファイルは vbisp と同じもの (dump1.bin が元、tools/mkpatch.pl)。中のローダは使わない。
// 台にいま入っている中身ではなく、PC にあるその台の控え (dump\orig\<BTIF の 10 バイト>.bin) に当てるので、
// それまでに jlmon で何を書いた台でも、配った版の像になる。途中で止まっても、同じ命令をもう一度実行すればよい。
// VM のバンクと BTIF (差分のファイルの除く範囲) は、台のいまの値を残す。

static patch_t g_patch;                 // 差分のファイル
static uint8_t g_orig[FLASH_SIZE];      // 購入時のファームウェアの控え

// pi/patch.c が使う CRC-16/CCITT-FALSE (User/jlisp.c の jl_crc16 と同じ。jlisp.c は HAL が要るので持ってこない)
uint16_t jl_crc16(uint16_t crc, const uint8_t *p, uint32_t n) {
    uint32_t c = crc;
    uint32_t i;

    while (n-- > 0) {
        c ^= (uint32_t)*p++ << 8;
        for (i = 0; i < 8; i++) {
            c = (c & 0x8000u) ? ((c << 1) ^ 0x1021u) : (c << 1);
        }
        c &= 0xFFFFu;
    }
    return (uint16_t)c;
}

static int load_patch(const char *path) {
    char err[256];

    if (!patch_load(path, &g_patch, err, sizeof(err))) {
        fprintf(stderr, "[ERROR] %s: %s\n", path, err);
        return 0;
    }
    printf("[INFO] patch %s: %d sectors\n", path, g_patch.nsec);
    return 1;
}

// 512KB ちょうどのファイルを読む
static int load_512k(const char *path, uint8_t *buf) {
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL) {
        fprintf(stderr, "[ERROR] cannot open %s\n", path);
        return 0;
    }
    n = fread(buf, 1, FLASH_SIZE, f);
    if (n != FLASH_SIZE || fgetc(f) != EOF) {
        fclose(f);
        fprintf(stderr, "[ERROR] %s: size must be 512KB\n", path);
        return 0;
    }
    fclose(f);
    return 1;
}

// 控えの置き場所 (dump があれば dump\orig、無ければ orig)。無ければ作る
static const char *orig_dir(void) {
    DWORD at = GetFileAttributesA("dump");
    const char *d = (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) ? "dump\\orig" : "orig";

    CreateDirectoryA(d, NULL);
    return d;
}

// 控えの名前: <置き場所>\<BTIF (0x7EF00) の 10 バイトの 16 進>.bin (vbisp の backup_<...>.bin と同じ並び)
static void orig_name(const uint8_t *img, char *path, size_t size) {
    char id[24];
    int i;

    for (i = 0; i < 10; i++) {
        snprintf(id + 2 * i, 3, "%02x", img[0x7EF00 + i]);
    }
    snprintf(path, size, "%s\\%s.bin", orig_dir(), id);
}

// 512KB を続けて 2 回読んで一致するまで読む (4 回まで)。一致したものが g_cur に入る
static int read_two_flash(void) {
    static uint8_t prev[FLASH_SIZE];
    int i;

    for (i = 0; i < 4; i++) {
        printf("[INFO] reading 512KB (%d)\n", i + 1);
        if (!mon_read(0, FLASH_SIZE, g_cur, 1)) {
            return 0;
        }
        if (i > 0 && memcmp(prev, g_cur, FLASH_SIZE) == 0) {
            printf("[INFO] read %d and %d match\n", i, i + 1);
            return 1;
        }
        if (i > 0) {
            printf("[WARN] read %d and %d differ, read again\n", i, i + 1);
        }
        memcpy(prev, g_cur, FLASH_SIZE);
    }
    printf("[ERROR] could not get two matching reads\n");
    return 0;
}

// register <控え.bin> <差分.jlp>: 購入時のファームウェアの控えを確かめて dump\orig\<BTIF>.bin に写す (台にはつながない)
static int cmd_register(const char *src) {
    static uint8_t rb[FLASH_SIZE];
    char path[MAX_PATH];
    HANDLE h;
    DWORD wr = 0;
    int ok;

    if (!load_512k(src, g_orig)) {
        return 0;
    }
    if (!patch_check_orig(&g_patch, g_orig)) {
        printf("[ERROR] %s is not the original firmware of the patch (SHA-256 differs); not registered\n", src);
        return 0;
    }
    orig_name(g_orig, path, sizeof(path));
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_READONLY, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_EXISTS || !load_512k(path, rb)) {
            printf("[ERROR] cannot create %s\n", path);
            return 0;
        }
        if (memcmp(rb, g_orig, FLASH_SIZE) == 0) {
            printf("[INFO] %s is already registered with the same content\n", path);
            return 1;
        }
        printf("[ERROR] %s exists with other content; kept as is, not registered\n", path);
        return 0;
    }
    ok = WriteFile(h, g_orig, FLASH_SIZE, &wr, NULL) && wr == FLASH_SIZE;
    ok = FlushFileBuffers(h) && ok;
    ok = CloseHandle(h) && ok;
    ok = ok && load_512k(path, rb) && memcmp(rb, g_orig, FLASH_SIZE) == 0;
    if (!ok) {
        printf("[ERROR] cannot write %s (or it reads back wrong); removed\n", path);
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(path);
        return 0;
    }
    printf("[INFO] original firmware registered as %s\n", path);
    return 1;
}

// g_cur (台のいまの中身) の控えを探し、差分を当てた新しい像を g_im に作る。台には何も送らない
static int patch_build(const char *orig_path) {
    char path[MAX_PATH];
    int j;

    if (orig_path == NULL) {
        orig_name(g_cur, path, sizeof(path));
        orig_path = path;
    }
    printf("[INFO] original firmware of this unit: %s\n", orig_path);
    if (!load_512k(orig_path, g_orig)) {
        printf("[ERROR] no original firmware for this unit (register its vbisp backup.bin first); nothing written\n");
        return 0;
    }
    if (memcmp(g_orig + 0x7EF00, g_cur + 0x7EF00, 10) != 0) {
        printf("[ERROR] %s is of another unit (BTIF differs); nothing written\n", orig_path);
        return 0;
    }
    if (!patch_check_orig(&g_patch, g_orig)) {
        printf("[ERROR] %s is not the original firmware of the patch; nothing written\n", orig_path);
        return 0;
    }
    if (patch_is_new(&g_patch, g_cur)) {
        printf("[INFO] the target already has the new firmware\n");
    }
    if (!patch_apply(&g_patch, g_orig, g_im.data)) {
        printf("[ERROR] the patch does not apply; nothing written\n");
        return 0;
    }
    // 除く範囲 (VM のバンク、BTIF) は台のいまの値にする
    for (j = 0; j < g_patch.nmask; j++) {
        memcpy(g_im.data + g_patch.mask[j].lo, g_cur + g_patch.mask[j].lo, g_patch.mask[j].hi - g_patch.mask[j].lo);
    }
    memset(g_im.mask, 1, FLASH_SIZE);
    g_im.is_img = 0;
    return 1;
}

// patch <差分.jlp>: 台の控えに差分を当てた像を書く
static int cmd_patch(const char *orig_path) {
    if (!read_two_flash() || !patch_build(orig_path) || !flash_cur()) {
        return 0;
    }
    if (g_opt.dry) {
        return 1;
    }
    // 512KB を読み直し、新しい像 (除く範囲を除く) と同じかを確かめる
    printf("[INFO] reading 512KB to verify\n");
    if (!mon_read(0, FLASH_SIZE, g_cur, 1)) {
        return 0;
    }
    if (!patch_is_new(&g_patch, g_cur)) {
        printf("[ERROR] the flash is not the new firmware after writing (SHA-256 differs)\n");
        return 0;
    }
    printf("[INFO] the flash is the new firmware (SHA-256 matches)\n");
    return 1;
}

static int cmd_erase(void) {
    static uint8_t ff[SECTOR], rb[SECTOR];
    unsigned int a, e;

    if (!g_opt.have_adr || !g_opt.have_len) {
        fprintf(stderr, "[ERROR] erase needs --address and --length\n");
        return 0;
    }
    a = g_opt.adr;
    e = g_opt.adr + g_opt.len;
    if ((a % SECTOR) != 0 || (g_opt.len % SECTOR) != 0 || g_opt.len == 0 || e > FLASH_SIZE) {
        fprintf(stderr, "[ERROR] erase range must be in 4KB units inside 512KB\n");
        return 0;
    }
    for (; a < e; a += SECTOR) {
        if (!sector_writable(a)) {
            printf("[ERROR] 0x%05X %s: protected, nothing erased\n", a, pname_str(a));
            return 0;
        }
    }
    if (g_opt.dry) {
        printf("[INFO] dry run: would erase 0x%05X-0x%05X\n", g_opt.adr, e - 1);
        return 1;
    }
    if (!read_all_flash() || !save_backup()) {
        return 0;
    }
    memset(ff, 0xFF, sizeof(ff));
    for (a = g_opt.adr; a < e; a += SECTOR) {
        if (memcmp(g_cur + a, ff, SECTOR) == 0 && !g_opt.all) {
            printf("[INFO] 0x%05X already erased\n", a);
            continue;
        }
        if (!mon_erase(a) || !mon_read(a, SECTOR, rb, 0) || memcmp(rb, ff, SECTOR) != 0) {
            printf("[ERROR] 0x%05X: erase failed\n", a);
            return 0;
        }
        printf("[INFO] 0x%05X erased\n", a);
    }
    return 1;
}

static int cmd_verify(void) {
    unsigned int s, bad = 0, n = 0;

    if (!read_all_flash()) {
        return 0;
    }
    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR, k, touched = 0, diff = 0;
        for (k = 0; k < SECTOR; k++) {
            if (g_im.mask[a + k]) {
                touched = 1;
                if (g_im.data[a + k] != g_cur[a + k]) {
                    diff++;
                }
            }
        }
        if (!touched) {
            continue;
        }
        n++;
        if (diff) {
            bad++;
            printf("[INFO] 0x%05X differs (%u bytes)%s%s\n", a, diff, sector_writable(a) ? "" : ", protected: ",
                   sector_writable(a) ? "" : pname_str(a));
        }
    }
    printf("[INFO] verify: %u sectors compared, %u differ\n", n, bad);
    return bad == 0;
}

// 対話: 打った文字を表示し、Backspace で消し、Enter で 1 行を送る。受けた文字はそのまま出す。Ctrl+] か Ctrl+C で終わる
static int cmd_term(void) {
    HANDLE hin = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode0;
    char line[128];
    size_t ln = 0;
    int ok = 1;

    if (!GetConsoleMode(hin, &mode0)) {
        fprintf(stderr, "[ERROR] term needs a console\n");
        return 0;
    }
    SetConsoleMode(hin, 0);     // 行の編集と Ctrl+C の処理を止め、1 キーずつ受ける
    printf("[INFO] term: type commands (I, C, R, S, Q, ...), Enter sends, Ctrl+] quits\n");
    for (;;) {
        char rx[4096];
        int r;
        // ポートから受けたものを出す
        r = ser_read(rx, sizeof(rx), 10);
        if (r < 0) {
            printf("\n[INFO] the port is gone\n");
            ok = 0;
            break;
        }
        if (r > 0) {
            fwrite(rx, 1, (size_t)r, stdout);
            fflush(stdout);
            if (g_log != NULL) {
                fwrite(rx, 1, (size_t)r, g_log);
                fflush(g_log);
            }
        }
        // キーを受ける
        while (WaitForSingleObject(hin, 0) == WAIT_OBJECT_0) {
            INPUT_RECORD ir;
            DWORD got;
            char c;
            if (!ReadConsoleInputA(hin, &ir, 1, &got) || got == 0) {
                break;
            }
            if (ir.EventType != KEY_EVENT || !ir.Event.KeyEvent.bKeyDown) {
                continue;
            }
            c = ir.Event.KeyEvent.uChar.AsciiChar;
            if (c == 0x1D || c == 0x03) {       // Ctrl+]、Ctrl+C
                SetConsoleMode(hin, mode0);
                printf("\n");
                return ok;
            }
            if (c == '\r') {
                printf("\n");
                line[ln] = 0;
                if (g_log != NULL) {
                    fprintf(g_log, "> %s\n", line);
                }
                line[ln++] = '\r';
                ser_write(line, ln);
                ln = 0;
            } else if (c == '\b') {
                if (ln > 0) {
                    ln--;
                    printf("\b \b");
                }
            } else if (c >= 0x20 && c < 0x7F && ln < sizeof(line) - 2) {
                line[ln++] = c;
                putchar(c);
            }
            fflush(stdout);
        }
    }
    SetConsoleMode(hin, mode0);
    return ok;
}

int main(int argc, char **argv) {
    const char *pos[8];
    int npos = 0, i, ok = 0;
    const char *cmd;

    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        int more = i + 1 < argc;
        if (strcmp(a, "--port") == 0 && more) {
            g_opt.port = argv[++i];
        } else if (strcmp(a, "--log") == 0 && more) {
            g_opt.log = argv[++i];
        } else if (strcmp(a, "--wait") == 0 && more) {
            if (!parse_num(argv[++i], &g_opt.wait_s)) {
                return 1;
            }
        } else if (strcmp(a, "--address") == 0 && more) {
            if (!parse_num(argv[++i], &g_opt.adr)) {
                return 1;
            }
            g_opt.have_adr = 1;
        } else if (strcmp(a, "--length") == 0 && more) {
            if (!parse_num(argv[++i], &g_opt.len)) {
                return 1;
            }
            g_opt.have_len = 1;
        } else if (strcmp(a, "--backup") == 0 && more) {
            g_opt.backup = argv[++i];
        } else if (strcmp(a, "--format") == 0 && more) {
            g_opt.fmt = ffmt_from_word(argv[++i]);
            if (g_opt.fmt == F_AUTO) {
                fprintf(stderr, "[ERROR] unknown format [%s]\n", argv[i]);
                return 1;
            }
        } else if (strcmp(a, "--dry-run") == 0) {
            g_opt.dry = 1;
        } else if (strcmp(a, "--all") == 0) {
            g_opt.all = 1;
        } else if (strcmp(a, "--force") == 0) {
            g_opt.force = 1;
        } else if (strcmp(a, "--reset") == 0) {
            g_opt.reset = 1;
        } else if (strcmp(a, "--orig") == 0 && more) {
            g_opt.orig = argv[++i];
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage();
            return 0;
        } else if (a[0] == '-' && a[1] == '-') {
            fprintf(stderr, "[ERROR] unknown option %s (or its value is missing)\n", a);
            return 1;
        } else if (npos < 8) {
            pos[npos++] = a;
        }
    }
    if (npos == 0) {
        usage();
        return 1;
    }
    cmd = pos[0];

    // 引数を先に確かめ、ファイルも先に読む (つないでからでは合図の時間を使ってしまうため)
    if (strcmp(cmd, "dump") == 0 || strcmp(cmd, "read") == 0) {
        if (npos != (strcmp(cmd, "dump") == 0 ? 3 : 4) || !parse_num(pos[1], &g_opt.adr) || !parse_num(pos[2], &g_opt.len)) {
            usage();
            return 1;
        }
    } else if (strcmp(cmd, "flash") == 0 || strcmp(cmd, "verify") == 0) {
        enum ffmt f = g_opt.fmt == F_AUTO ? ffmt_from_name(npos == 2 ? pos[1] : "") : g_opt.fmt;
        if (npos != 2) {
            usage();
            return 1;
        }
        if (g_opt.have_adr && f != F_BIN) {
            fprintf(stderr, "[ERROR] --address is only for .bin (the other formats carry their own addresses)\n");
            return 1;
        }
        if (!fimage_load(&g_im, pos[1], f, g_opt.adr)) {
            return 1;
        }
    } else if (strcmp(cmd, "patch") == 0 || strcmp(cmd, "register") == 0) {
        if (npos != (strcmp(cmd, "patch") == 0 ? 2 : 3) || !load_patch(pos[npos - 1])) {
            if (npos != (strcmp(cmd, "patch") == 0 ? 2 : 3)) {
                usage();
            }
            return 1;
        }
        if (g_opt.force) {
            fprintf(stderr, "[ERROR] --force is not for patch (protected sectors must already be the new ones)\n");
            return 1;
        }
        if (strcmp(cmd, "register") == 0) {
            return cmd_register(pos[1]) ? 0 : 1;
        }
    } else if (strcmp(cmd, "status") != 0 && strcmp(cmd, "erase") != 0 && strcmp(cmd, "reset") != 0 &&
               strcmp(cmd, "term") != 0) {
        fprintf(stderr, "[ERROR] unknown command [%s]\n", cmd);
        usage();
        return 1;
    }
    if (g_opt.log != NULL) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        g_log = fopen(g_opt.log, "w");
        if (g_log == NULL) {
            fprintf(stderr, "[ERROR] cannot create %s\n", g_opt.log);
            return 1;
        }
        fprintf(g_log, "--- %04d/%02d/%02d %02d:%02d:%02d jlmon %s", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                tm->tm_hour, tm->tm_min, tm->tm_sec, cmd);
        for (i = 1; i < npos; i++) {
            fprintf(g_log, " %s", pos[i]);
        }
        fprintf(g_log, "\n");
    }
    if (!jl_connect()) {
        return 1;
    }
    if (strcmp(cmd, "status") == 0) {
        ok = cmd_status();
    } else if (strcmp(cmd, "dump") == 0) {
        ok = cmd_dump(g_opt.adr, g_opt.len);
    } else if (strcmp(cmd, "read") == 0) {
        ok = cmd_read(g_opt.adr, g_opt.len, pos[3]);
    } else if (strcmp(cmd, "flash") == 0) {
        check_table(0);
        ok = cmd_flash();
    } else if (strcmp(cmd, "patch") == 0) {
        check_table(0);
        ok = cmd_patch(g_opt.orig);
    } else if (strcmp(cmd, "erase") == 0) {
        check_table(0);
        ok = cmd_erase();
    } else if (strcmp(cmd, "verify") == 0) {
        ok = cmd_verify();
    } else if (strcmp(cmd, "reset") == 0) {
        ok = mon_reset();
        printf(ok ? "[INFO] reset sent; the app starts\n" : "[ERROR] no answer to reset\n");
        mon_close();
        return ok ? 0 : 1;
    } else if (strcmp(cmd, "term") == 0) {
        ok = cmd_term();
        mon_close();
        return ok ? 0 : 1;
    }
    finish();
    if (g_log != NULL) {
        fclose(g_log);
    }
    return ok ? 0 : 1;
}
