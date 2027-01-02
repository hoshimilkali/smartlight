// vbpc.c - VB6816D の常駐のモニタ (USB の仮想 COM ポート) で Flash を読み書きする道具 (2026/12/26)
//
// 使い方は usage() を見よ。命令の形は wlink に似せた (status、dump、flash、erase、reset)。read と verify は esptool から取った。
// flash は flashrom と同じく、ファイルの中身といまの中身をセクタ (4KB) ごとに比べ、違うセクタだけを消去して書く。
// 守るセクタ (起動してモニタに入るまでに使う範囲。CLAUDE.md の「安全上の注意」) は書かない。
// 書いてよいかはモニタの I の答え (wr のあとの範囲の組) で決め、下の名前の表は表示と照合だけに使う。
// clone (2027/01/02) と、flash と erase の --unlock (2027/01/02) だけは、モニタの版 7 の命令 U で全体を開けて、
// 守るセクタ、VM、BTIF も書く (write_plan と cmd_clone の前の説明)。
// decrypt (2027/01/02) は台につながず、512KB の像の暗号を解いたファイルを作る (jldec.c)。
// encrypt と --plain (2027/01/02) はその逆で、平文の像を暗号化する。--plain の無い flash、clone、verify は復号済みの像を断る。
//
// ビルド (Windows、Strawberry Perl の gcc):
//   cd tools\vbpc
//   C:\Strawberry\c\bin\gcc -O2 -Wall -o vbpc.exe vbpc.c mon.c serial.c fileio.c jldec.c ..\..\pi\patch.c ..\..\pi\sha256.c ..\..\pi\backup.c ..\..\pi\lang.c -lsetupapi
// (表示の言語を選ぶ pi/lang.c は 2027/01/02 に足した。日本語の環境なら日本語で表示する。VB_LANG=en で英語に固定)
// (jldec.c と、vbpi と共通の控えの処理 pi/backup.c は 2027/01/02 に足した)
// (patch と register のため、vbpi の差分の処理 pi/patch.c と sha256.c も入れる。2026/12/31)
// X: (ch32 の共有) の上で作ると FreeBSD の実行の許可が付かず、Windows から実行すると「アクセスが拒否された」になる。
// ch32 で chmod +x tools/vbpc/vbpc.exe を付けてから使う (2026/12/26)

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "serial.h"
#include "mon.h"
#include "fileio.h"
#include "../../pi/patch.h"
#include "jldec.h"
#include "../../pi/backup.h"
#include "../../pi/lang.h"

// 守るセクタの名前 (docs/progress.md の「モニタの書ける範囲を広げる」の表)
struct pname {
    unsigned int lo, hi;
    const char *name;
    const char *what;
    const char *what_ja;    // 日本語の説明 (2027/01/02)
};
static const struct pname g_pnames[] = {
    {0x00000, 0x01000, "header", "flash header and uboot", "Flash のヘッダと uboot"},
    {0x01000, 0x02000, "config", "isd_config.ini, file list, app entry", "isd_config.ini、ファイル一覧、アプリの入口"},
    {0x02000, 0x03000, "boot-cb", "functions given to ROM 0x117FC0", "ROM 0x117FC0 に渡す関数"},
    {0x04000, 0x05000, "main", "boot info copy, first call of main (hook)", "起動情報のコピー、main の最初の call (フック)"},
    {0x0F000, 0x10000, "boot-fn", "functions called before main", "main の前に呼ばれる関数"},
    {0x16000, 0x17000, "wdt", "watchdog off (called by the hook)", "ウォッチドッグの停止 (フックから呼ばれる)"},
    {0x46000, 0x47000, "hook", "bh_tramp, boot_entry", "bh_tramp、boot_entry"},
    {0x4B000, 0x4F000, "data", "initial values of .data", ".data の初期値"},
    {0x60000, 0x62000, "monitor", "resident monitor and brighthook", "常駐モニタと brighthook"},
    {0x7F000, 0x80000, "key_mac", "key_mac (reserved)", "key_mac (予約)"},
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
    const char *backup_dir; // --backup-dir (控えのディレクトリ、既定 backup。2027/01/02 に --backup <file> から変えた)
    enum ffmt fmt;          // --format
    int all;                // --all (同じセクタも書く)
    int force;              // --force (守るセクタが違っても進む)
    int reset;              // --reset (終わりに Q)
    const char *orig;       // --orig file (patch の購入時のファームウェア)
    int unlock;             // --unlock (flash と erase で守るセクタも書く。版 7 のモニタだけ、2027/01/02)
    int yes;                // --yes (CLONE、UNLOCK を打ったものとし、RETRY は自動でやり直し続ける。2027/01/02)
    int plain;              // --plain (flash、clone、verify: 平文の 512KB の像をエンクリプトしてから使う。2027/01/02)
    int other_unit;         // --other-unit (patch: --orig の他のターゲットの購入時のファームウェアを使う。BTIF の確かめを飛ばす。2027/01/02)
} g_opt = {"", NULL, 90, 0, 0, 0, 0, 0, BK_DEFAULT, F_AUTO, 0, 0, 0, NULL, 0, 0, 0, 0};

static struct mon_info g_mi;
static int g_patching;                  // patch の途中 (flash_cur の案内で --force を勧めないため。patch は --force を断る)
static uint8_t g_cur[FLASH_SIZE];       // いまの中身 (read で読んだもの)
static struct fimage g_im;              // flash と verify のファイル

// vbpc のバージョン (2027/01/02)。メジャー番号は常駐のモニタのバージョンに合わせる。vbpc を変えたらマイナー番号を 1 つ上げる
#define VBPC_MAJOR 7
#define VBPC_MINOR 0

static void usage(void) {
    if (g_ja) {
        printf(
        "vbpc %d.%d - 常駐モニタ (USB CDC) 経由で VB6816D の Flash を読み書きします\n"
        "\n"
        "使い方: vbpc [オプション] <コマンド> [引数]\n"
        "コマンド:\n"
        "  status                       モニタの情報、書き込み可能範囲、保護セクタを表示します\n"
        "  id                           ターゲットの BTIF (0x7EF00 の 10 バイト) と、購入時のファームウェアの登録の有無を表示します\n"
        "  dump <アドレス> <長さ>       16 進と ASCII で表示します\n"
        "  read <アドレス> <長さ> <ファイル>  .bin、.hex (Intel HEX)、.srec (S-record) に保存します\n"
        "  flash <ファイル>             内容が異なるセクタだけを書き込みます (.bin、.hex、.srec、mkwrimg.pl の .img)\n"
        "  erase                        セクタを消去します (--address と --length、4KB 単位)\n"
        "  verify <ファイル>            Flash とファイルを照合します (.bin、.hex、.srec、mkwrimg.pl の .img)\n"
        "  patch <差分.jlp>             vbpi の差分ファイルを、このターゲットの購入時のファームウェア (dump\\orig\\<BTIF>.bin、\n"
        "                               またはバックアップ用ディレクトリの origin_<BTIF>.bin) に適用し、\n"
        "                               内容が異なるセクタを書き込みます (VM と BTIF はターゲットの値を保持します)\n"
        "  clone <イメージ.bin>         512KB のイメージを全体に書き込みます。保護セクタ、VM、key_mac も書き込みます\n"
        "                               (モニタのバージョン 7 以上。--copy-btif を指定しなければターゲットの BTIF を保持します)\n"
        "  decrypt <イメージ.bin> <出力.bin>  512KB のイメージをデクリプトします (Flash のヘッダ、uboot のバンク、アプリ領域。ターゲットは不要)\n"
        "                               出力はそのままでは書き込めません。書き込むときは --plain か encrypt を使います\n"
        "  encrypt <平文.bin> <出力.bin>  デクリプトした (平文の) 512KB のイメージをエンクリプトします (ターゲットは不要。\n"
        "                               デクリプトして元の平文に戻ることを確認します)。出力は flash や clone で書き込めます\n"
        "  register <origin.bin> <差分.jlp>  origin_<BTIF>.bin (vbpi) がその差分の購入時のファームウェアであることを確認し、\n"
        "                               dump\\orig\\<BTIF>.bin にコピーします (ターゲットは不要)\n"
        "  reset                        ターゲットをリセットします (Q)。アプリが起動します\n"
        "  term                         モニタと対話します (Backspace で行を修正、Enter で送信、Ctrl+] で終了)\n"
        "オプション:\n"
        "  --port COMn       ポート名 (既定: VID 1209 PID 0002 を検索)\n"
        "  --wait <秒>       ポートが現れるまでの待ち時間 (既定 90)\n"
        "  --log <ファイル>  コマンドと応答を記録します\n"
        "  --address <a>     .bin を置くアドレス (flash、verify)、または erase の開始アドレス\n"
        "  --length <n>      erase の長さ\n"
        "  --format <f>      bin、hex、srec、img (既定: ファイル名から判断)\n"
        "  --backup-dir <d>  書き込み前の 512KB のバックアップの保存先 (既定 backup。無ければ作成します)\n"
        "                    名前は backup_<BTIF>_<連番>.bin。最新のバックアップか origin_<BTIF>.bin と同じ内容なら作成しません\n"
        "  --dry-run         書き込む内容を表示するだけで、書き込みはしません\n"
        "  --all             内容が同じセクタも書き込みます\n"
        "  --force           保護セクタがファイルと異なっても続行します (そのセクタは書き込みません)\n"
        "  --reset           終了時にターゲットをリセットします\n"
        "  --orig <ファイル> patch: dump\\orig\\<BTIF>.bin の代わりに、この購入時のファームウェアを使います\n"
        "  --other-unit      patch: --orig のファイルが他のターゲットの購入時のファームウェアでも使います (BTIF の確認を省きます。\n"
        "                    VM と BTIF はこのターゲットの値を残します。--orig と一緒に指定します)\n"
        "  --copy-btif       clone: イメージの BTIF (0x7EF00-0x7FEFF) も書き込みます (ターゲットの BTIF がイメージのものになります)\n"
        "  --unlock          flash、erase: 保護セクタも書き込みます (モニタのバージョン 7 以上。\n"
        "                    UNLOCK と入力すると続行します。保護セクタはほかのセクタのあとに書き込みます)\n"
        "  --yes             clone、--unlock: CLONE や UNLOCK の入力を省きます。保護セクタの失敗が続いたときも\n"
        "                    RETRY の入力を待たずに 1 秒ごとに再試行します (Ctrl+C で中止)\n"
        "  --plain           flash、clone、verify: 平文の 512KB の .bin をエンクリプトしてから使います。\n"
        "                    --plain が無いときにデクリプト済みのイメージを渡すと、書き込まずに止まります\n"
        "数値: 10 進または 0x... (16 進)\n"
        "モニタは電源投入後、約 3 秒だけ PC からの接続を待ちます。先に vbpc を起動してから、ターゲットの電源を入れてください。\n", VBPC_MAJOR, VBPC_MINOR);
        return;
    }
    printf(
        "vbpc %d.%d - read and write the VB6816D flash through the resident monitor (USB CDC)\n"
        "\n"
        "usage: vbpc [options] <command> [args]\n"
        "commands:\n"
        "  status                       show the monitor info, the write window and the protected sectors\n"
        "  id                           show the unit's BTIF (0x7EF00, 10 bytes) and whether its original is registered\n"
        "  dump <address> <length>      print hex and ASCII\n"
        "  read <address> <length> <file>   save to .bin, .hex (Intel HEX) or .srec (S-record)\n"
        "  flash <file>                 write only the sectors that differ (.bin, .hex, .srec, .img of mkwrimg.pl)\n"
        "  erase                        erase sectors (--address and --length, 4KB units)\n"
        "  verify <file>                compare the flash with the file (.bin, .hex, .srec, .img of mkwrimg.pl)\n"
        "  patch <patch.jlp>            apply a vbpi patch file to this unit's original firmware (dump\\orig\\<BTIF>.bin,\n"
        "                               or origin_<BTIF>.bin in the backup directory)\n"
        "                               and write the sectors that differ (VM and BTIF keep the target's values)\n"
        "  clone <image.bin>            write a whole 512KB image, protected sectors, VM and key_mac included\n"
        "                               (monitor version 7 or later; the unit keeps its BTIF unless --copy-btif)\n"
        "  decrypt <image.bin> <out.bin>  decrypt a 512KB image (flash header, uboot banks and the app area; no target)\n"
        "                               the output cannot be written as it is: use --plain or encrypt to write it\n"
        "  encrypt <plain.bin> <out.bin>  encrypt a decrypted (plain) 512KB image (no target; checks that decrypting\n"
        "                               it gives the plain image back). The output can be written with flash or clone\n"
        "  register <origin.bin> <patch.jlp>  check that origin_<BTIF>.bin (vbpi) is the original firmware of the patch\n"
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
        "  --backup-dir <d>  where the 512KB backup goes before writing (default backup, made if missing)\n"
        "                    as backup_<BTIF>_<number>.bin; no new file if the newest one or origin_<BTIF>.bin is the same\n"
        "  --dry-run         show what would be written, write nothing\n"
        "  --all             also write sectors that are already the same\n"
        "  --force           go on when a protected sector differs from the file (it is still not written)\n"
        "  --reset           reset the target at the end\n"
        "  --orig <file>     patch: use this original firmware instead of dump\\orig\\<BTIF>.bin\n"
        "  --other-unit      patch: also use the --orig file when it is the original firmware of another unit\n"
        "                    (skip the BTIF check; the VM and BTIF are kept from this unit; needs --orig)\n"
        "  --copy-btif       clone: also write BTIF (0x7EF00-0x7FEFF) from the image (the unit gets the image's BTIF)\n"
        "  --unlock          flash, erase: also write the protected sectors (monitor version 7 or later;\n"
        "                    type UNLOCK to go on; they are written after the others)\n"
        "  --yes             clone, --unlock: do not ask for CLONE or UNLOCK; when a protected sector keeps failing,\n"
        "                    try again every second without asking for RETRY (Ctrl+C stops)\n"
        "  --plain           flash, clone, verify: encrypt a plain 512KB .bin before use;\n"
        "                    without --plain, a decrypted image is refused and nothing is written\n"
        "numbers: decimal or 0x... (hex)\n"
        "The monitor waits about 3 s after power-on for the PC: start vbpc first, then power the target.\n", VBPC_MAJOR, VBPC_MINOR);
}

static int parse_num(const char *s, unsigned int *v) {
    char *e;
    unsigned long x = strtoul(s, &e, 0);

    if (s[0] == 0 || *e != 0 || x > 0xFFFFFFFFul) {
        fprintf(stderr, TR("[ERROR] bad number [%s]\n", "[ERROR] 数値が正しくありません [%s]\n"), s);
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

    return p ? p->name : TR("outside window", "範囲外");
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
                printf(TR("[WARN] sector 0x%05X: monitor says %s, vbpc's table says %s\n", "[WARN] セクタ 0x%05X: モニタでは%s、vbpc のテーブルでは%sです\n"), a,
                       prot_mon ? TR("protected", "保護セクタ") : TR("writable", "書き込み可能"), prot_tab ? TR("protected", "保護セクタ") : TR("writable", "書き込み可能"));
            }
        }
    }
    if (bad && !verbose) {
        printf(TR("[WARN] %u sectors: the monitor's write window differs from vbpc's table of protected sectors "
                  "(monitor version %u; the window decides)\n",
                  "[WARN] %u セクタ: モニタの書き込み可能範囲が vbpc の保護セクタのテーブルと一致しません (モニタのバージョン %u。モニタの範囲に従います)\n"),
               bad, g_mi.ver);
    }
    return bad;
}

static int jl_connect(void) {
    char used[64];

    if (!mon_connect(g_opt.port, g_opt.wait_s, used, sizeof(used))) {
        return 0;
    }
    if (!mon_get_info(&g_mi)) {
        fprintf(stderr, TR("[ERROR] unexpected INFO answer [%s]\n", "[ERROR] INFO の応答が正しくありません [%s]\n"), g_mi.line);
        mon_close();
        return 0;
    }
    printf(TR("[INFO] monitor version %u, JEDEC %06X, SR1 %02X, SR2 %02X, %u write windows\n", "[INFO] モニタのバージョン %u、JEDEC %06X、SR1 %02X、SR2 %02X、書き込み可能範囲 %u 個\n"), g_mi.ver, g_mi.jedec, g_mi.sr1,
           g_mi.sr2, g_mi.nwin);
    if ((g_mi.sr1 & 0xFCu) != 0) {
        // 保護のビット (BP0-4、SRP0) が立っていたら、書かずにユーザと相談する (CLAUDE.md の「安全上の注意」)
        printf(TR("[WARN] SR1 has protection bits set (%02X): the monitor will refuse to write\n", "[WARN] SR1 に保護ビットが設定されています (%02X)。モニタは書き込みを拒否します\n"), g_mi.sr1);
    }
    return 1;
}

// 終わりの処理: --reset なら Q を送る。送らなければ、ポートを閉じて 10 秒でモニタがリセットすることを知らせる
static void finish(void) {
    if (g_opt.reset) {
        if (mon_reset()) {
            printf(TR("[INFO] reset sent; the app starts\n", "[INFO] リセットを送信しました。アプリが起動します\n"));
        } else {
            printf(TR("[WARN] no answer to reset\n", "[WARN] リセットに応答がありません\n"));
        }
    } else {
        printf(TR("[INFO] the monitor resets the target 10 s after the port is closed (or run: vbpc reset)\n", "[INFO] ポートを閉じてから 10 秒後に、モニタがターゲットをリセットします (すぐにリセットするには vbpc reset)\n"));
    }
    mon_close();
}

// 512KB をいまの中身として読む
static int read_all_flash(void) {
    printf(TR("[INFO] reading 512KB\n", "[INFO] 512KB を読み出しています\n"));
    return mon_read(0, FLASH_SIZE, g_cur, 1);
}

// いまの中身 (g_cur) を控えとして残す (2027/01/02、vbpi と同じ pi/backup.c の決まり):
// <--backup-dir (既定 backup)>\backup_<BTIF>_<連番>.bin。同じ BTIF のいちばん新しい控えか origin_<BTIF>.bin と
// 同じ中身なら作らない。ディレクトリが作れない、書けないときは 0 を返す (呼び出し側は何も書かずに止まる)
static int save_backup(void) {
    char path[MAX_PATH];
    int r = bk_save(g_opt.backup_dir, g_cur, path, sizeof(path));

    if (r == BK_ERR) {
        printf(TR("[ERROR] %s; no backup, nothing written\n", "[ERROR] %s。バックアップを作成できないため、書き込みを中止しました\n"), bk_msg);
        return 0;
    }
    if (r == BK_SAME) {
        printf(TR("[INFO] backup: the same as %s (no new file)\n", "[INFO] バックアップ: %s と同じ内容のため、新しいファイルは作成しません\n"), path);
    } else {
        printf(TR("[INFO] backup of 512KB saved to %s\n", "[INFO] 512KB のバックアップを %s に保存しました\n"), path);
    }
    return 1;
}

static int cmd_status(void) {
    unsigned int i, s;

    printf("[INFO] %s\n", g_mi.line);
    for (i = 0; i < g_mi.nwin; i++) {
        printf(TR("[INFO] write window %u: 0x%05X-0x%05X (%u sectors)\n", "[INFO] 書き込み可能範囲 %u: 0x%05X-0x%05X (%u セクタ)\n"), i + 1, g_mi.lo[i], g_mi.hi[i] - 1,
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
        printf(TR("[INFO] protected 0x%05X-0x%05X %-8s %s\n", "[INFO] 保護セクタ 0x%05X-0x%05X %-8s %s\n"), a, (e + 1) * SECTOR - 1, p ? p->name : "-",
               p ? TR(p->what, p->what_ja) : TR("(outside the write window)", "(書き込み可能範囲の外)"));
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
        fprintf(stderr, TR("[ERROR] range 0x%X + 0x%X is outside the 512KB flash\n", "[ERROR] 範囲 0x%X + 0x%X が 512KB の Flash の外にあります\n"), adr, len);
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
    printf(TR("[INFO] 0x%05X-0x%05X saved to %s\n", "[INFO] 0x%05X-0x%05X を %s に保存しました\n"), adr, adr + len - 1, path);
    return 1;
}

// 1 セクタを消去して書き、読み直して比べる (flash と clone が使う)
static int write_sector(unsigned int a, const uint8_t *data) {
    static uint8_t rb[SECTOR];
    unsigned int p;

    if (!mon_erase(a)) {
        return 0;
    }
    for (p = 0; p < SECTOR; p += PAGE) {
        unsigned int k;
        // 消去したページはすべて 0xFF なので、すべて 0xFF のページは書かない (2027/01/02、erase --unlock のため)
        for (k = 0; k < PAGE && data[p + k] == 0xFF; k++) {
        }
        if (k == PAGE) {
            continue;
        }
        if (!mon_prog_page(a + p, data + p)) {
            return 0;
        }
    }
    if (!mon_read(a, SECTOR, rb, 0) || memcmp(rb, data, SECTOR) != 0) {
        printf(TR("[ERROR] 0x%05X: read back differs\n", "[ERROR] 0x%05X: 読み直した内容が一致しません\n"), a);
        return 0;
    }
    return 1;
}

// セクタの扱い (flash)
enum sact { A_NONE, A_SAME, A_WRITE, A_PROT_SAME, A_PROT_DIFF, A_IMG_BAD };

// 台が期待と違って止まるときに、台の BTIF とモニタの版を出す (2027/01/02、ユーザの指示)。g_cur に 512KB を読んだあとに呼ぶ
static void print_unit(void) {
    char d[192];

    bk_unit_desc(g_cur, g_mi.ver, d, sizeof(d));
    printf("[INFO] %s\n", d);
}

// いまの中身 g_cur (読んだもの) に g_im を重ねて、違うセクタを書く (flash と patch が使う)
static int unlock_ready(void);
static int write_plan(const uint8_t *nw, const int *want, const char *word, const char *what);

static int flash_cur(void) {
    static uint8_t nw[FLASH_SIZE];          // 書いたあとの中身 (いまの中身にファイルのバイトを重ねたもの)
    static int want[NSECT];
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
                printf(TR("[ERROR] 0x%05X: crc %04X is neither the image's old %04X nor new %04X\n", "[ERROR] 0x%05X: crc %04X がイメージの元の値 %04X とも新しい値 %04X とも一致しません\n"), a, now, g_im.img_old[s],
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
            if (!g_opt.unlock) {                // --unlock のときは write_plan が表示する
                printf(TR("[%s] 0x%05X %s: protected, differs from the file (not written)\n", "[%s] 0x%05X %s: 保護セクタの内容がファイルと異なります (書き込みません)\n"), g_opt.force ? "WARN" : "ERROR", a,
                       pname_str(a));
            }
        } else {
            act[s] = A_WRITE;
            nwrite++;
        }
    }
    printf(TR("[INFO] %u sectors to write, %u same, %u protected and same, %u protected and different\n", "[INFO] 書き込むセクタ %u、同じ内容 %u、保護セクタで同じ内容 %u、保護セクタで異なる内容 %u\n"), nwrite, nsame, nprot,
           npdiff);
    if (g_opt.unlock) {
        // --unlock: 守るセクタも、違えば (--all なら同じでも) 書く。書く順と確かめは clone と同じ (write_plan)
        if (nbad) {
            print_unit();
            printf(TR("[ERROR] nothing written\n", "[ERROR] 何も書き込んでいません\n"));
            return 0;
        }
        for (s = 0; s < NSECT; s++) {
            want[s] = act[s] == A_WRITE || act[s] == A_PROT_DIFF || (act[s] == A_PROT_SAME && g_opt.all);
        }
        return write_plan(nw, want, "UNLOCK", TR("the file", "ファイル"));
    }
    if (nbad || (npdiff && !g_opt.force)) {
        print_unit();
        printf(TR("[ERROR] nothing written%s\n", "[ERROR] 何も書き込んでいません%s\n"),
               !(npdiff && !g_opt.force) ? "" :
               g_patching ? TR(" (this patch changes protected sectors such as the monitor, so patch cannot write it; see the README)",
                               " (この差分はモニタなどの保護セクタを変えるため、patch では書き込めません。README の手順に従ってください)")
                          : TR(" (use --force to skip the protected sectors)", " (保護セクタを飛ばして続行するには --force を指定してください)"));
        return 0;
    }
    if (g_opt.dry) {
        for (s = 0; s < NSECT; s++) {
            if (act[s] == A_WRITE) {
                printf(TR("[INFO] dry run: would write 0x%05X (crc %04X -> %04X)\n", "[INFO] ドライラン: 0x%05X を書き込む予定 (crc %04X -> %04X)\n"), s * SECTOR, crc16(g_cur + s * SECTOR, SECTOR),
                       crc16(nw + s * SECTOR, SECTOR));
            }
        }
        return 1;
    }
    if (nwrite == 0) {
        printf(TR("[INFO] nothing to write\n", "[INFO] 書き込むものはありません\n"));
        return 1;
    }
    if (!save_backup()) {
        return 0;
    }
    t0 = GetTickCount64();
    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR;
        if (act[s] != A_WRITE) {
            continue;
        }
        if (!write_sector(a, nw + a)) {
            return 0;
        }
        done++;
        printf(TR("[INFO] 0x%05X written and verified, crc %04X (%u/%u)\n", "[INFO] 0x%05X を書き込み、確認しました。crc %04X (%u/%u)\n"), a, crc16(nw + a, SECTOR), done, nwrite);
    }
    printf(TR("[INFO] flash done: %u sectors in %u ms\n", "[INFO] flash 完了: %u セクタ、%u ms\n"), done, (unsigned int)(GetTickCount64() - t0));
    return 1;
}

static int cmd_flash(void) {
    if (g_opt.unlock && !unlock_ready()) {
        return 0;
    }
    if (!read_all_flash()) {
        return 0;
    }
    return flash_cur();
}

// ---- 差分のファイル (.jlp) を、その台の購入時のファームウェアの控えに当てて書く (2026/12/31) ----
//
// 差分のファイルは vbpi と同じもの (dump1.bin が元、tools/mkpatch.pl)。中のローダは使わない。
// 台にいま入っている中身ではなく、PC にあるその台の控え (dump\orig\<BTIF の 10 バイト>.bin) に当てるので、
// それまでに vbpc で何を書いた台でも、配った版の像になる。途中で止まっても、同じ命令をもう一度実行すればよい。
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
        fprintf(stderr, TR("[ERROR] %s: %s\n", "[ERROR] %s: %s\n"), path, err);
        return 0;
    }
    printf(TR("[INFO] patch %s: %d sectors\n", "[INFO] 差分ファイル %s: %d セクタ\n"), path, g_patch.nsec);
    return 1;
}

// 512KB ちょうどのファイルを読む
static int load_512k(const char *path, uint8_t *buf) {
    FILE *f = fopen(path, "rb");
    size_t n;

    if (f == NULL) {
        fprintf(stderr, TR("[ERROR] cannot open %s\n", "[ERROR] %s を開けません\n"), path);
        return 0;
    }
    n = fread(buf, 1, FLASH_SIZE, f);
    if (n != FLASH_SIZE || fgetc(f) != EOF) {
        fclose(f);
        fprintf(stderr, TR("[ERROR] %s: size must be 512KB\n", "[ERROR] %s: サイズが 512KB ではありません\n"), path);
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

// 控えの名前: <置き場所>\<BTIF (0x7EF00) の 10 バイトの 16 進>.bin (vbpi、vbpc の backup_<BTIF>_<連番>.bin と同じ並び)
static void orig_name(const uint8_t *img, char *path, size_t size) {
    char id[24];
    int i;

    for (i = 0; i < 10; i++) {
        snprintf(id + 2 * i, 3, "%02x", img[0x7EF00 + i]);
    }
    snprintf(path, size, "%s\\%s.bin", orig_dir(), id);
}

static int is_file(const char *path) {
    DWORD at = GetFileAttributesA(path);

    return at != INVALID_FILE_ATTRIBUTES && !(at & FILE_ATTRIBUTE_DIRECTORY);
}

// 台の購入時の控えを探す (2027/01/02)。1. register で登録した dump\orig\<BTIF>.bin (dump が無ければ orig\<BTIF>.bin)、
// 2. 控えのディレクトリの origin_<BTIF>.bin (vbpi の check と write が作るもの) の順。
// 見つかれば 1 を返し、path にその名前を入れる。無ければ 0 を返し、path には 1 の名前を入れる (表示のため)。
// フォルダは作らない (orig_dir は作るので使わない)
static int find_orig(const char *id, char *path, size_t size) {
    DWORD at = GetFileAttributesA("dump");
    char reg[MAX_PATH];

    snprintf(reg, sizeof(reg), "%s\\%s.bin",
             (at != INVALID_FILE_ATTRIBUTES && (at & FILE_ATTRIBUTE_DIRECTORY)) ? "dump\\orig" : "orig", id);
    if (is_file(reg)) {
        snprintf(path, size, "%s", reg);
        return 1;
    }
    bk_origin_name(g_opt.backup_dir, id, path, size);
    if (is_file(path)) {
        return 1;
    }
    snprintf(path, size, "%s", reg);
    return 0;
}

// id (2027/01/01): 台を見分ける目印の BTIF (0x7EF00 の 10 バイト) を表示する。
// 0x7EF00 から 1 ページ (0x100 バイト) を 2 回読み、先頭の 10 バイトが一致したときだけ表示する。
// 表示の並びは register と patch の控え (dump\orig\<BTIF>.bin) と vbpi、vbpc の backup_<BTIF>_<連番>.bin、origin_<BTIF>.bin と同じ。
// その台の購入時の控えがあるかも知らせる (find_orig。フォルダは作らない)
static int cmd_id(void) {
    static uint8_t a[PAGE];
    static uint8_t b[PAGE];
    char id[24];
    char path[MAX_PATH];
    char orig[MAX_PATH];
    int i;
    int ff = 1;

    if (!mon_read(0x7EF00, PAGE, a, 0) || !mon_read(0x7EF00, PAGE, b, 0)) {
        return 0;
    }
    if (memcmp(a, b, 10) != 0) {
        printf(TR("[ERROR] two reads of BTIF (0x7EF00) differ\n", "[ERROR] BTIF (0x7EF00) を 2 回読んだ値が一致しません\n"));
        return 0;
    }
    for (i = 0; i < 10; i++) {
        snprintf(id + 2 * i, 3, "%02x", a[i]);
        if (a[i] != 0xFF) {
            ff = 0;
        }
    }
    printf(TR("[INFO] BTIF (0x7EF00, 10 bytes): %s\n", "[INFO] BTIF (0x7EF00、10 バイト): %s\n"), id);
    if (ff) {
        printf(TR("[WARN] BTIF is blank (all FF): this unit cannot be told from others\n", "[WARN] BTIF が空 (すべて FF) です。このターゲットをほかのターゲットと区別できません\n"));
    }
    // 登録した控えか、控えのディレクトリの origin_<BTIF>.bin (find_orig)
    if (find_orig(id, path, sizeof(path))) {
        printf(TR("[INFO] original firmware of this unit: %s\n", "[INFO] このターゲットの購入時のファームウェア: %s\n"), path);
    } else {
        bk_origin_name(g_opt.backup_dir, id, orig, sizeof(orig));
        printf(TR("[INFO] original firmware not found (neither %s nor %s)\n", "[INFO] 購入時のファームウェアが見つかりません (%s も %s もありません)\n"), path, orig);
    }
    return 1;
}

// 512KB を続けて 2 回読んで一致するまで読む (4 回まで)。一致したものが g_cur に入る
static int read_two_flash(void) {
    static uint8_t prev[FLASH_SIZE];
    int i;

    for (i = 0; i < 4; i++) {
        printf(TR("[INFO] reading 512KB (%d)\n", "[INFO] 512KB を読み出しています (%d)\n"), i + 1);
        if (!mon_read(0, FLASH_SIZE, g_cur, 1)) {
            return 0;
        }
        if (i > 0 && memcmp(prev, g_cur, FLASH_SIZE) == 0) {
            printf(TR("[INFO] read %d and %d match\n", "[INFO] %d 回目と %d 回目の読み出しが一致しました\n"), i, i + 1);
            return 1;
        }
        if (i > 0) {
            printf(TR("[WARN] read %d and %d differ, read again\n", "[WARN] %d 回目と %d 回目の読み出しが一致しません。もう一度読み出します\n"), i, i + 1);
        }
        memcpy(prev, g_cur, FLASH_SIZE);
    }
    printf(TR("[ERROR] could not get two matching reads\n", "[ERROR] 2 回続けて一致する読み出しができませんでした\n"));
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
        printf(TR("[ERROR] %s is not the original firmware of the patch (SHA-256 differs); not registered\n", "[ERROR] %s はこの差分の購入時のファームウェアではありません (SHA-256 が一致しません)。登録しません\n"), src);
        return 0;
    }
    orig_name(g_orig, path, sizeof(path));
    h = CreateFileA(path, GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_READONLY, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (GetLastError() != ERROR_FILE_EXISTS || !load_512k(path, rb)) {
            printf(TR("[ERROR] cannot create %s\n", "[ERROR] %s を作成できません\n"), path);
            return 0;
        }
        if (memcmp(rb, g_orig, FLASH_SIZE) == 0) {
            printf(TR("[INFO] %s is already registered with the same content\n", "[INFO] %s は同じ内容で登録済みです\n"), path);
            return 1;
        }
        printf(TR("[ERROR] %s exists with other content; kept as is, not registered\n", "[ERROR] %s が異なる内容ですでに存在します。そのまま残し、登録しません\n"), path);
        return 0;
    }
    ok = WriteFile(h, g_orig, FLASH_SIZE, &wr, NULL) && wr == FLASH_SIZE;
    ok = FlushFileBuffers(h) && ok;
    ok = CloseHandle(h) && ok;
    ok = ok && load_512k(path, rb) && memcmp(rb, g_orig, FLASH_SIZE) == 0;
    if (!ok) {
        printf(TR("[ERROR] cannot write %s (or it reads back wrong); removed\n", "[ERROR] %s を書き込めないか、読み直した内容が一致しません。削除しました\n"), path);
        SetFileAttributesA(path, FILE_ATTRIBUTE_NORMAL);
        DeleteFileA(path);
        return 0;
    }
    printf(TR("[INFO] original firmware registered as %s\n", "[INFO] 購入時のファームウェアを %s として登録しました\n"), path);
    return 1;
}

// g_cur (台のいまの中身) の控えを探し、差分を当てた新しい像を g_im に作る。台には何も送らない
static int patch_build(const char *orig_path) {
    char path[MAX_PATH];
    int j;

    if (orig_path == NULL) {
        char id[24];

        bk_id(g_cur + 0x7EF00, id);
        find_orig(id, path, sizeof(path));      // 無ければ登録の名前が入り、次の load_512k で止まる
        orig_path = path;
    }
    // --other-unit のときは、別の台のファイルなので「このターゲットの」と書かない
    if (g_opt.other_unit) {
        printf(TR("[INFO] original firmware to use (of another unit): %s\n", "[INFO] 使う購入時のファームウェア (他のターゲット): %s\n"), orig_path);
    } else {
        printf(TR("[INFO] original firmware of this unit: %s\n", "[INFO] このターゲットの購入時のファームウェア: %s\n"), orig_path);
    }
    if (!load_512k(orig_path, g_orig)) {
        print_unit();
        printf(TR("[ERROR] no original firmware for this unit (register its vbpi origin_<BTIF>.bin, or copy it to the backup directory); nothing written\n", "[ERROR] このターゲットの購入時のファームウェアがありません (vbpi の origin_<BTIF>.bin を register するか、バックアップ用ディレクトリにコピーしてください)。何も書き込んでいません\n"));
        return 0;
    }
    // --other-unit (2027/01/02): 他のターゲットの購入時のファームウェアを使う。個体ごとに違うのは VM の 3 バイトと BTIF だけで、
    // どちらも差分ファイルの除外範囲にある。除外範囲の外は次の patch_check_orig で SHA-256 を確かめ、除外範囲は
    // 下でターゲットのいまの値にするので、書く中身はそのターゲット自身の購入時のファームウェアを使ったときと同じになる
    if (g_opt.other_unit && memcmp(g_orig + 0x7EF00, g_cur + 0x7EF00, 10) != 0) {
        char oid[24], cid[24];

        bk_id(g_orig + 0x7EF00, oid);
        bk_id(g_cur + 0x7EF00, cid);
        printf(TR("[WARN] --other-unit: using the original firmware of another unit (BTIF %s) for this unit (BTIF %s); "
                  "the VM and BTIF are kept from this unit\n",
                  "[WARN] --other-unit: 他のターゲット (BTIF %s) の購入時のファームウェアを、このターゲット (BTIF %s) に使います。"
                  "VM と BTIF はこのターゲットの値を残します\n"), oid, cid);
    } else if (memcmp(g_orig + 0x7EF00, g_cur + 0x7EF00, 10) != 0) {
        print_unit();
        printf(TR("[ERROR] %s is of another unit (BTIF differs); nothing written\n", "[ERROR] %s はほかのターゲットのものです (BTIF が一致しません)。何も書き込んでいません\n"), orig_path);
        if (g_opt.orig != NULL) {
            printf(TR("[INFO] to use the original firmware of another unit on purpose, add --other-unit\n", "[INFO] 他のターゲットの購入時のファームウェアを承知のうえで使うときは、--other-unit を付けてください\n"));
        }
        return 0;
    }
    if (!patch_check_orig(&g_patch, g_orig)) {
        print_unit();
        printf(TR("[ERROR] %s is not the original firmware of the patch; nothing written\n", "[ERROR] %s はこの差分の購入時のファームウェアではありません。何も書き込んでいません\n"), orig_path);
        return 0;
    }
    if (patch_is_new(&g_patch, g_cur)) {
        printf(TR("[INFO] the target already has the new firmware\n", "[INFO] ターゲットはすでに新しいファームウェアです\n"));
    }
    if (!patch_apply(&g_patch, g_orig, g_im.data)) {
        printf(TR("[ERROR] the patch does not apply; nothing written\n", "[ERROR] 差分を適用できません。何も書き込んでいません\n"));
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
    g_patching = 1;
    if (!read_two_flash() || !patch_build(orig_path) || !flash_cur()) {
        return 0;
    }
    if (g_opt.dry) {
        return 1;
    }
    // 512KB を読み直し、新しい像 (除く範囲を除く) と同じかを確かめる
    printf(TR("[INFO] reading 512KB to verify\n", "[INFO] 確認のため 512KB を読み出しています\n"));
    if (!mon_read(0, FLASH_SIZE, g_cur, 1)) {
        return 0;
    }
    if (!patch_is_new(&g_patch, g_cur)) {
        printf(TR("[ERROR] the flash is not the new firmware after writing (SHA-256 differs)\n", "[ERROR] 書き込み後の Flash が新しいファームウェアと一致しません (SHA-256 が異なります)\n"));
        return 0;
    }
    printf(TR("[INFO] the flash is the new firmware (SHA-256 matches)\n", "[INFO] Flash が新しいファームウェアになりました (SHA-256 が一致)\n"));
    return 1;
}

// ---- clone <512KB の像.bin>: 守るセクタ、VM、BTIF も含めて全体を書く (2027/01/02) ----
//
// CLAUDE.md の「安全上の注意」の「全体の書き込み」による。モニタの版 7 の命令 U で全体の書き込みを開けたときだけ、守るセクタも書く。
// 1. 512KB を 2 回読んで一致したものを、いまの中身 g_cur とする
// 2. 書く中身 nw = 像。既定では台の BTIF (0x7EF00-0x7FEFF) を nw に差し込む (--copy-btif のときは像のまま)。key_mac は像のまま
// 3. セクタごとに、違うものを「普段のセクタ」(モニタの普段の範囲の中) と「守るセクタ」に分ける
// 4. 守るセクタを書くときは、端末で CLONE と打ってもらう。そのあと控えを取り、普段のセクタを書き、U で開けて守るセクタを書き、U 0 で閉じる
// 5. 512KB を読み直し、nw と全体を比べる
// 守るセクタの順: 像にモニタの頭書き (0x60100 の "JMON") があれば番地の大きい方から (モニタ、boot_entry を先に、main の call の 0x4000 を後に)、
// 無ければ小さい方から (0x4000 を先に戻し、フックを呼ばなくする)。途中で止まったときに起動しなくなるおそれを減らすため。
// 起動のフックは、頭書きの目印、長さ、和が合わなければモニタを呼ばずに戻る (payload/boothook.c)

#define BTIF_LO   0x7EF00u
#define BTIF_HI   0x7FF00u
#define UNLOCK_CMD "U 554E4C4B"

static uint8_t g_img[FLASH_SIZE];       // clone の像
static int g_copy_btif;                 // --copy-btif

static void print_btif(const char *what, const uint8_t *img) {
    int i;

    printf(TR("[INFO] BTIF of %s: ", "[INFO] %sの BTIF: "), what);
    for (i = 0; i < 10; i++) {
        printf("%02x", img[BTIF_LO + i]);
    }
    printf("\n");
}

// U で開けるか閉じる。開けたときは I を読み直し、範囲が 0-0x80000 の 1 組になったことを確かめる
static int clone_unlock(int on) {
    char r[128];
    const char *cmd = on ? UNLOCK_CMD : "U 0";

    if (!mon_cmd(cmd, r, sizeof(r), 3000) || strcmp(r, on ? "U 1" : "U 0") != 0) {
        printf(TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, r);
        return 0;
    }
    if (!mon_get_info(&g_mi)) {
        printf(TR("[ERROR] unexpected INFO answer [%s]\n", "[ERROR] INFO の応答が正しくありません [%s]\n"), g_mi.line);
        return 0;
    }
    if (on && (g_mi.nwin != 1 || g_mi.lo[0] != 0 || g_mi.hi[0] != FLASH_SIZE || strstr(g_mi.line, " u 1") == NULL)) {
        printf(TR("[ERROR] the monitor did not open the whole flash: %s\n", "[ERROR] モニタが全体の書き込みを許可しませんでした: %s\n"), g_mi.line);
        return 0;
    }
    if (!on && strstr(g_mi.line, " u 0") == NULL) {
        printf(TR("[ERROR] the monitor did not close the whole flash: %s\n", "[ERROR] モニタが全体の書き込みを禁止に戻しませんでした: %s\n"), g_mi.line);
        return 0;
    }
    printf(on ? TR("[INFO] whole-flash writing opened\n", "[INFO] 全体の書き込みを許可しました\n")
              : TR("[INFO] whole-flash writing closed\n", "[INFO] 全体の書き込みを禁止に戻しました\n"));
    return 1;
}

// 全体の書き込みを開けてよいか (clone と --unlock の前)。版 7 以上で、いまは閉じていて、モニタの範囲が vbpc の表と同じこと
static int unlock_ready(void) {
    if (g_mi.ver < 7u || strstr(g_mi.line, " u ") == NULL) {
        printf(TR("[ERROR] this needs monitor version 7 or later with the U command (this is version %u)\n", "[ERROR] コマンド U のあるモニタのバージョン 7 以上が必要です (このターゲットはバージョン %u)\n"), g_mi.ver);
        return 0;
    }
    if (strstr(g_mi.line, " u 0") == NULL) {
        printf(TR("[ERROR] whole-flash writing is already open: %s\n", "[ERROR] 全体の書き込みはすでに許可されています: %s\n"), g_mi.line);
        return 0;
    }
    if (check_table(0) != 0) {
        printf(TR("[ERROR] the monitor's write window differs from vbpc's table; stopped\n", "[ERROR] モニタの書き込み可能範囲が vbpc のテーブルと一致しないため、中止しました\n"));
        return 0;
    }
    return 1;
}

// 書く計画を実行する (clone と、flash と erase の --unlock が使う。2027/01/02)。
// nw = 書いたあとの 512KB、want[s] = 1 ならセクタ s を書く。g_cur にいまの中身を読んでおくこと。
// 1. want のセクタを「普段のセクタ」(モニタの普段の範囲の中) と「守るセクタ」に分ける
// 2. 守るセクタの順を決める: nw にモニタの頭書き (0x60100 の "JMON") があれば番地の大きい方から (モニタ、boot_entry を先に、
//    main の call の 0x4000 を後に)、無ければ小さい方から (0x4000 を先に戻し、フックを呼ばなくする)。
//    途中で止まったときに起動しなくなるおそれを減らすため。起動のフックは、頭書きの目印、長さ、和が合わなければ
//    モニタを呼ばずに戻る (payload/boothook.c)
// 3. --dry-run なら一覧を出して終わる
// 4. 守るセクタがあれば、端末で word (CLONE か UNLOCK) と打ってもらう
// 5. 控えを取り、普段のセクタを書き、U で開けて守るセクタを書き (失敗したら 3 回までやり直し、そのあとは RETRY)、U 0 で閉じる
// 6. 512KB を読み直し、nw と全体を比べる。what は比べる相手の名前 (表示だけ)
static int write_plan(const uint8_t *nw, const int *want, const char *word, const char *what) {
    static unsigned int order[NSECT];
    int prot[NSECT];
    unsigned int s, i, nnorm = 0, nprot = 0, done = 0, nord = 0;
    int down;
    char ans[32], expect[16];
    ULONGLONG t0;

    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR;
        prot[s] = -1;                   // -1 = 書かない、0 = 普段のセクタ、1 = 守るセクタ
        if (!want[s]) {
            continue;
        }
        prot[s] = !sector_writable(a);
        if (prot[s]) {
            nprot++;
            printf(TR("[INFO] 0x%05X %s: protected, %s (written after the others)\n", "[INFO] 0x%05X %s: 保護セクタ、%s (ほかのセクタのあとに書き込みます)\n"), a, pname_str(a),
                   memcmp(nw + a, g_cur + a, SECTOR) == 0 ? TR("same (--all)", "同じ内容 (--all)") : TR("differs", "内容が異なる"));
        } else {
            nnorm++;
        }
    }
    down = memcmp(nw + 0x60100, "JMON", 4) == 0;
    for (i = 0; i < NSECT; i++) {
        s = down ? NSECT - 1u - i : i;
        if (prot[s] == 1) {
            order[nord++] = s;
        }
    }
    printf(TR("[INFO] %u sectors to write, %u of them protected (order: %s)\n", "[INFO] 書き込むセクタ %u、うち保護セクタ %u (順序: %s)\n"), nnorm + nprot, nprot,
           down ? TR("the result has the monitor, high to low", "書き込み後にモニタがあるため、アドレスの大きい方から")
                : TR("the result has no monitor, low to high", "書き込み後にモニタがないため、アドレスの小さい方から"));
    if (g_opt.dry) {
        for (s = 0; s < NSECT; s++) {
            if (prot[s] == 0) {
                printf(TR("[INFO] dry run: would write 0x%05X (crc %04X -> %04X)\n", "[INFO] ドライラン: 0x%05X を書き込む予定 (crc %04X -> %04X)\n"), s * SECTOR, crc16(g_cur + s * SECTOR, SECTOR),
                       crc16(nw + s * SECTOR, SECTOR));
            }
        }
        for (i = 0; i < nord; i++) {
            s = order[i];
            printf(TR("[INFO] dry run: would write protected 0x%05X %s (crc %04X -> %04X)\n", "[INFO] ドライラン: 保護セクタ 0x%05X %s を書き込む予定 (crc %04X -> %04X)\n"), s * SECTOR, pname_str(s * SECTOR),
                   crc16(g_cur + s * SECTOR, SECTOR), crc16(nw + s * SECTOR, SECTOR));
        }
        return 1;
    }
    if (nnorm + nprot == 0) {
        printf(TR("[INFO] nothing to write\n", "[INFO] 書き込むものはありません\n"));
        return 1;
    }
    if (nprot) {
        // 守るセクタは、途中で止まると起動しなくなるおそれがある。ISP の道具を用意してから打ってもらう
        snprintf(expect, sizeof(expect), "%s\n", word);
        printf(TR("[WARN] %u protected sectors will be written. If writing stops in the middle, the unit may not start,\n"
                  "       and only vbpi (Raspberry Pi) or the dongle's ISP_WRITE can fix it.\n",
                  "[WARN] 保護セクタを %u 個書き込みます。途中で止まるとターゲットが起動しなくなるおそれがあり、\n"
                  "       その場合は vbpi (Raspberry Pi) かドングルの ISP_WRITE でしか復旧できません。\n"), nprot);
        if (g_opt.yes) {
            printf(TR("[INFO] --yes: going on as if %s was typed\n", "[INFO] --yes: %s が入力されたものとして続行します\n"), word);
        } else {
            printf(TR("Type %s and Enter to go on (anything else stops): ", "続行するには %s と入力して Enter を押してください (それ以外は中止): "), word);
            fflush(stdout);
        }
        if (!g_opt.yes && (fgets(ans, sizeof(ans), stdin) == NULL || strcmp(ans, expect) != 0)) {
            printf(TR("[INFO] stopped; nothing written\n", "[INFO] 中止しました。何も書き込んでいません\n"));
            return 0;
        }
    }
    if (!save_backup()) {
        return 0;
    }
    t0 = GetTickCount64();
    for (s = 0; s < NSECT; s++) {
        unsigned int a = s * SECTOR;
        if (prot[s] != 0) {
            continue;
        }
        if (!write_sector(a, nw + a)) {
            return 0;
        }
        done++;
        printf(TR("[INFO] 0x%05X written and verified, crc %04X (%u/%u)\n", "[INFO] 0x%05X を書き込み、確認しました。crc %04X (%u/%u)\n"), a, crc16(nw + a, SECTOR), done, nnorm + nprot);
    }
    if (nprot) {
        if (!clone_unlock(1)) {
            return 0;
        }
        for (i = 0; i < nord; i++) {
            unsigned int a = order[i] * SECTOR, k;
            // vbpc が終わってポートが閉じると、モニタは 10 秒でリセットし、書きかけの中身で起動してしまう。
            // そのため、終わらずにその場で 3 回までやり直し、それでもだめなら打ってもらってやり直す
            for (k = 1; !write_sector(a, nw + a); k++) {
                if (k < 3u) {
                    printf(TR("[WARN] protected 0x%05X %s: failed, try again (%u)\n", "[WARN] 保護セクタ 0x%05X %s: 失敗しました。再試行します (%u)\n"), a, pname_str(a), k + 1);
                    continue;
                }
                if (g_opt.yes) {
                    // --yes: 打ってもらわずに、1 秒おいてやり直し続ける (やめると書きかけで起動するため。Ctrl+C で止められる)
                    printf(TR("[ERROR] protected 0x%05X %s failed %u times. Do not power off and do not close vbpc.\n"
                              "[INFO] --yes: try again in 1 s (Ctrl+C stops; then the unit may not start)\n",
                              "[ERROR] 保護セクタ 0x%05X %s の書き込みが %u 回失敗しました。電源を切らず、vbpc も終了しないでください。\n"
                              "[INFO] --yes: 1 秒後に再試行します (Ctrl+C で中止できますが、中止するとターゲットが起動しないおそれがあります)\n"),
                           a, pname_str(a), k);
                    fflush(stdout);
                    Sleep(1000);
                    k = 0;
                    continue;
                }
                printf(TR("[ERROR] protected 0x%05X %s failed %u times. Do not power off and do not close vbpc.\n"
                          "Type RETRY and Enter to try again (anything else quits; then the unit may not start,\n"
                          "and it must be written back with vbpi or the dongle's ISP_WRITE): ",
                          "[ERROR] 保護セクタ 0x%05X %s の書き込みが %u 回失敗しました。電源を切らず、vbpc も終了しないでください。\n"
                          "再試行するには RETRY と入力して Enter を押してください (それ以外は終了します。その場合はターゲットが起動しないおそれがあり、\n"
                          "vbpi かドングルの ISP_WRITE で書き戻す必要があります): "), a, pname_str(a), k);
                fflush(stdout);
                if (fgets(ans, sizeof(ans), stdin) == NULL || strcmp(ans, "RETRY\n") != 0) {
                    clone_unlock(0);
                    return 0;
                }
                k = 0;
            }
            done++;
            printf(TR("[INFO] 0x%05X %s written and verified, crc %04X (%u/%u)\n", "[INFO] 0x%05X %s を書き込み、確認しました。crc %04X (%u/%u)\n"), a, pname_str(a), crc16(nw + a, SECTOR), done,
                   nnorm + nprot);
        }
        if (!clone_unlock(0)) {
            return 0;
        }
    }
    printf(TR("[INFO] write done: %u sectors in %u ms\n", "[INFO] 書き込み完了: %u セクタ、%u ms\n"), done, (unsigned int)(GetTickCount64() - t0));
    printf(TR("[INFO] reading 512KB to verify\n", "[INFO] 確認のため 512KB を読み出しています\n"));
    if (!mon_read(0, FLASH_SIZE, g_cur, 1)) {
        return 0;
    }
    for (s = 0; s < NSECT; s++) {
        if (memcmp(g_cur + s * SECTOR, nw + s * SECTOR, SECTOR) != 0) {
            printf(TR("[ERROR] 0x%05X differs from %s after writing\n", "[ERROR] 書き込み後の 0x%05X が%sと一致しません\n"), s * SECTOR, what);
            return 0;
        }
    }
    printf(TR("[INFO] the whole flash matches %s\n", "[INFO] Flash の全体が%sと一致しました\n"), what);
    return 1;
}

static int cmd_clone(void) {
    static uint8_t nw[FLASH_SIZE];
    static int want[NSECT];
    unsigned int s;

    if (!unlock_ready() || !read_two_flash()) {
        return 0;
    }
    memcpy(nw, g_img, FLASH_SIZE);
    print_btif(TR("the target", "ターゲット"), g_cur);
    print_btif(TR("the image", "イメージ"), g_img);
    if (g_copy_btif) {
        printf(TR("[WARN] --copy-btif: BTIF is written from the image; this unit will have the image's BTIF\n", "[WARN] --copy-btif: BTIF をイメージから書き込みます。このターゲットの BTIF はイメージのものになります\n"));
    } else {
        memcpy(nw + BTIF_LO, g_cur + BTIF_LO, BTIF_HI - BTIF_LO);
        printf(TR("[INFO] BTIF (0x%05X-0x%05X) keeps the target's value\n", "[INFO] BTIF (0x%05X-0x%05X) はターゲットの値を保持します\n"), BTIF_LO, BTIF_HI - 1);
    }
    for (s = 0; s < NSECT; s++) {
        want[s] = g_opt.all || memcmp(nw + s * SECTOR, g_cur + s * SECTOR, SECTOR) != 0;
    }
    return write_plan(nw, want, "CLONE", g_copy_btif ? TR("the image", "イメージ") : TR("the image (with the target's BTIF)", "イメージ (ターゲットの BTIF を入れたもの)"));
}

static int cmd_erase(void) {
    static uint8_t ff[SECTOR], rb[SECTOR];
    unsigned int a, e;

    if (!g_opt.have_adr || !g_opt.have_len) {
        fprintf(stderr, TR("[ERROR] erase needs --address and --length\n", "[ERROR] erase には --address と --length が必要です\n"));
        return 0;
    }
    a = g_opt.adr;
    e = g_opt.adr + g_opt.len;
    if ((a % SECTOR) != 0 || (g_opt.len % SECTOR) != 0 || g_opt.len == 0 || e > FLASH_SIZE) {
        fprintf(stderr, TR("[ERROR] erase range must be in 4KB units inside 512KB\n", "[ERROR] erase の範囲は 512KB の中で 4KB 単位で指定してください\n"));
        return 0;
    }
    if (g_opt.unlock) {
        // --unlock (2027/01/02): 守るセクタも消す。書いたあとの中身 = いまの中身の範囲を 0xFF にしたもの、として
        // clone と同じ順と確かめで書く (write_sector はすべて 0xFF のページを書かないので、消去だけになる)
        static uint8_t nw[FLASH_SIZE];
        static int want[NSECT];
        unsigned int s;

        if (!unlock_ready() || !read_all_flash()) {
            return 0;
        }
        memcpy(nw, g_cur, FLASH_SIZE);
        memset(nw + g_opt.adr, 0xFF, g_opt.len);
        for (s = 0; s < NSECT; s++) {
            unsigned int x = s * SECTOR;
            want[s] = x >= g_opt.adr && x < e && (g_opt.all || memcmp(nw + x, g_cur + x, SECTOR) != 0);
        }
        return write_plan(nw, want, "UNLOCK", TR("the expected contents", "期待する内容"));
    }
    for (; a < e; a += SECTOR) {
        if (!sector_writable(a)) {
            printf(TR("[ERROR] 0x%05X %s: protected, nothing erased (--unlock erases it with monitor version 7)\n", "[ERROR] 0x%05X %s: 保護セクタのため、消去していません (モニタのバージョン 7 なら --unlock で消去できます)\n"), a,
                   pname_str(a));
            return 0;
        }
    }
    if (g_opt.dry) {
        printf(TR("[INFO] dry run: would erase 0x%05X-0x%05X\n", "[INFO] ドライラン: 0x%05X-0x%05X を消去する予定\n"), g_opt.adr, e - 1);
        return 1;
    }
    if (!read_all_flash() || !save_backup()) {
        return 0;
    }
    memset(ff, 0xFF, sizeof(ff));
    for (a = g_opt.adr; a < e; a += SECTOR) {
        if (memcmp(g_cur + a, ff, SECTOR) == 0 && !g_opt.all) {
            printf(TR("[INFO] 0x%05X already erased\n", "[INFO] 0x%05X はすでに消去されています\n"), a);
            continue;
        }
        if (!mon_erase(a) || !mon_read(a, SECTOR, rb, 0) || memcmp(rb, ff, SECTOR) != 0) {
            printf(TR("[ERROR] 0x%05X: erase failed\n", "[ERROR] 0x%05X: 消去に失敗しました\n"), a);
            return 0;
        }
        printf(TR("[INFO] 0x%05X erased\n", "[INFO] 0x%05X を消去しました\n"), a);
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
            printf(TR("[INFO] 0x%05X differs (%u bytes)%s%s\n", "[INFO] 0x%05X が異なります (%u バイト)%s%s\n"), a, diff,
                   sector_writable(a) ? "" : TR(", protected: ", "、保護セクタ: "),
                   sector_writable(a) ? "" : pname_str(a));
        }
    }
    printf(TR("[INFO] verify: %u sectors compared, %u differ\n", "[INFO] verify: %u セクタを照合し、%u セクタが異なります\n"), n, bad);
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
        fprintf(stderr, TR("[ERROR] term needs a console\n", "[ERROR] term はコンソールでのみ使えます\n"));
        return 0;
    }
    SetConsoleMode(hin, 0);     // 行の編集と Ctrl+C の処理を止め、1 キーずつ受ける
    printf(TR("[INFO] term: type commands (I, C, R, S, Q, ...), Enter sends, Ctrl+] quits\n", "[INFO] term: コマンド (I、C、R、S、Q など) を入力してください。Enter で送信、Ctrl+] で終了します\n"));
    for (;;) {
        char rx[4096];
        int r;
        // ポートから受けたものを出す
        r = ser_read(rx, sizeof(rx), 10);
        if (r < 0) {
            printf(TR("\n[INFO] the port is gone\n", "\n[INFO] ポートが切断されました\n"));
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

// decrypt <512KB の像.bin> <出力.bin> (2027/01/02): 台につながず、像の暗号を解いたファイルを作る (jldec.c)。
// 出力は読むためだけのもの (ブートローダは Flash を暗号化されたものとして読むので、そのまま書くと起動しない見込み)。
// 取り違えて元の像を消さないよう、出力のファイルがもうあれば作らない
static int cmd_decrypt(const char *in, const char *out) {
    static uint8_t b[FLASH_SIZE];
    struct jldec_info inf;
    char err[160];

    if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, TR("[ERROR] %s already exists; give a new file name\n", "[ERROR] %s はすでに存在します。別のファイル名を指定してください\n"), out);
        return 0;
    }
    if (!load_512k(in, b)) {
        return 0;
    }
    if (!jl_decrypt(b, &inf, err, sizeof(err))) {
        fprintf(stderr, TR("[ERROR] %s: %s\n", "[ERROR] %s: %s\n"), in, err);
        return 0;
    }
    printf(TR("[INFO] %d top entries, %d uboot banks, app area at 0x%05X (%d entries), chipkey %04X\n", "[INFO] 上位の項目 %d、uboot のバンク %d、アプリ領域 0x%05X (項目 %d)、chipkey %04X\n"), inf.ntop, inf.nbank,
           inf.appbase, inf.napp, inf.chipkey);
    if (!file_save(out, F_BIN, 0, FLASH_SIZE, b)) {
        return 0;
    }
    printf(TR("[INFO] decrypted image saved to %s (it cannot be written as it is; use --plain or encrypt to write it)\n", "[INFO] デクリプトしたイメージを %s に保存しました (そのままでは書き込めません。書き込むときは --plain か encrypt を使ってください)\n"), out);
    return 1;
}

// encrypt <平文.bin> <出力.bin> (2027/01/02、ユーザの指示): 台につながず、復号した像を暗号化したファイルを作る (jldec.c)。
// 暗号化したあとに解き直し、元の平文に戻ることを確かめる。出力のファイルがもうあれば作らない
static int cmd_encrypt(const char *in, const char *out) {
    static uint8_t b[FLASH_SIZE];
    struct jldec_info inf;
    char err[160];
    int k;

    if (GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES) {
        fprintf(stderr, TR("[ERROR] %s already exists; give a new file name\n", "[ERROR] %s はすでに存在します。別のファイル名を指定してください\n"), out);
        return 0;
    }
    if (!load_512k(in, b)) {
        return 0;
    }
    k = jl_kind(b);
    if (k != JL_PLAIN) {
        fprintf(stderr, k == JL_ENCRYPTED ? TR("[ERROR] %s is already encrypted\n", "[ERROR] %s はすでにエンクリプトされています\n")
                                          : TR("[ERROR] %s is not a decrypted BR25 image\n", "[ERROR] %s はデクリプト済みの BR25 のイメージではありません\n"), in);
        return 0;
    }
    if (!jl_encrypt(b, &inf, err, sizeof(err))) {
        fprintf(stderr, TR("[ERROR] %s: %s\n", "[ERROR] %s: %s\n"), in, err);
        return 0;
    }
    printf(TR("[INFO] %d top entries, %d uboot banks, app area at 0x%05X (%d entries), chipkey %04X\n", "[INFO] 上位の項目 %d、uboot のバンク %d、アプリ領域 0x%05X (項目 %d)、chipkey %04X\n"), inf.ntop, inf.nbank,
           inf.appbase, inf.napp, inf.chipkey);
    if (!file_save(out, F_BIN, 0, FLASH_SIZE, b)) {
        return 0;
    }
    printf(TR("[INFO] encrypted image saved to %s (decrypting it gives the plain image back)\n", "[INFO] エンクリプトしたイメージを %s に保存しました (デクリプトして元の平文に戻ることを確認済み)\n"), out);
    return 1;
}

// flash、clone、verify のファイル b を確かめる (2027/01/02、ユーザの指示)。mask が NULL なら 512KB のすべてがある。
// --plain なら、512KB がそろった平文の像だけを受け付けてその場で暗号化する。
// --plain が無いときは、先頭の一覧 (0x20-0x3F) が入っていて復号済みの像なら止める (decrypt の出力を誤って書かないため)
static int plain_check(uint8_t *b, const uint8_t *mask, const char *name) {
    struct jldec_info inf;
    char err[160];
    int whole = 1, head = 1, k;
    uint32_t a;

    if (mask != NULL) {
        for (a = 0; a < FLASH_SIZE; a++) {
            if (!mask[a]) {
                whole = 0;
                if (a >= 0x20u && a < 0x40u) head = 0;
            }
        }
    }
    k = head ? jl_kind(b) : JL_UNKNOWN;
    if (!g_opt.plain) {
        if (k == JL_PLAIN) {
            fprintf(stderr, TR("[ERROR] %s is a decrypted image; to write it, add --plain or encrypt it with vbpc encrypt. Nothing written\n",
                               "[ERROR] %s はデクリプト済みのイメージです。書き込むには --plain を付けるか、vbpc encrypt でエンクリプトしてください。何も書き込んでいません\n"), name);
            return 0;
        }
        return 1;
    }
    if (!whole) {
        fprintf(stderr, TR("[ERROR] --plain needs a whole 512KB .bin\n", "[ERROR] --plain には 512KB 全体の .bin が必要です\n"));
        return 0;
    }
    if (k != JL_PLAIN) {
        fprintf(stderr, k == JL_ENCRYPTED ? TR("[ERROR] %s is already encrypted (leave out --plain)\n", "[ERROR] %s はすでにエンクリプトされています (--plain を外してください)\n")
                                          : TR("[ERROR] %s is not a decrypted BR25 image\n", "[ERROR] %s はデクリプト済みの BR25 のイメージではありません\n"), name);
        return 0;
    }
    if (!jl_encrypt(b, &inf, err, sizeof(err))) {
        fprintf(stderr, TR("[ERROR] %s: %s\n", "[ERROR] %s: %s\n"), name, err);
        return 0;
    }
    printf(TR("[INFO] %s encrypted in memory (decrypting it gives the plain image back)\n", "[INFO] %s をメモリ上でエンクリプトしました (デクリプトして元の平文に戻ることを確認済み)\n"), name);
    return 1;
}

int main(int argc, char **argv) {
    const char *pos[8];
    int npos = 0, i, ok = 0;
    const char *cmd;

    setvbuf(stdout, NULL, _IONBF, 0);
    lang_init();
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
        } else if (strcmp(a, "--backup-dir") == 0 && more) {
            g_opt.backup_dir = argv[++i];
        } else if (strcmp(a, "--format") == 0 && more) {
            g_opt.fmt = ffmt_from_word(argv[++i]);
            if (g_opt.fmt == F_AUTO) {
                fprintf(stderr, TR("[ERROR] unknown format [%s]\n", "[ERROR] 不明な形式です [%s]\n"), argv[i]);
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
        } else if (strcmp(a, "--copy-btif") == 0) {
            g_copy_btif = 1;
        } else if (strcmp(a, "--unlock") == 0) {
            g_opt.unlock = 1;
        } else if (strcmp(a, "--yes") == 0) {
            g_opt.yes = 1;
        } else if (strcmp(a, "--plain") == 0) {
            g_opt.plain = 1;
        } else if (strcmp(a, "--other-unit") == 0) {
            g_opt.other_unit = 1;
        } else if (strcmp(a, "--orig") == 0 && more) {
            g_opt.orig = argv[++i];
        } else if (strcmp(a, "--version") == 0) {
            printf("vbpc %d.%d\n", VBPC_MAJOR, VBPC_MINOR);
            return 0;
        } else if (strcmp(a, "--help") == 0 || strcmp(a, "-h") == 0) {
            usage();
            return 0;
        } else if (a[0] == '-' && a[1] == '-') {
            fprintf(stderr, TR("[ERROR] unknown option %s (or its value is missing)\n", "[ERROR] 不明なオプション %s です (または値が指定されていません)\n"), a);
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
    // 本製品につなぐコマンドは、最初の行に vbpc のバージョンを出す (ログで使ったツールの版が分かるように)
    if (strcmp(cmd, "decrypt") != 0 && strcmp(cmd, "encrypt") != 0 && strcmp(cmd, "register") != 0) {
        printf("[INFO] vbpc %d.%d\n", VBPC_MAJOR, VBPC_MINOR);
    }
    if (g_opt.unlock && strcmp(cmd, "flash") != 0 && strcmp(cmd, "erase") != 0) {
        fprintf(stderr, TR("[ERROR] --unlock is only for flash and erase (clone unlocks by itself)\n", "[ERROR] --unlock は flash と erase でのみ使えます (clone は自動で許可します)\n"));
        return 1;
    }
    if (g_opt.unlock && g_opt.force) {
        fprintf(stderr, TR("[ERROR] --unlock and --force cannot be used together\n", "[ERROR] --unlock と --force は同時に使えません\n"));
        return 1;
    }
    // --other-unit は patch で --orig と一緒のときだけ (BTIF の確かめを飛ばすのは、ファイルを明示したときに限る)
    if (g_opt.other_unit && (strcmp(cmd, "patch") != 0 || g_opt.orig == NULL)) {
        fprintf(stderr, TR("[ERROR] --other-unit is only for patch, together with --orig <file>\n", "[ERROR] --other-unit は patch で --orig <ファイル> と一緒にだけ使えます\n"));
        return 1;
    }
    if (g_copy_btif && strcmp(cmd, "clone") != 0) {
        fprintf(stderr, TR("[ERROR] --copy-btif is only for clone\n", "[ERROR] --copy-btif は clone でのみ使えます\n"));
        return 1;
    }
    // --yes は守るセクタを書く命令だけ (ほかの命令で指定しても意味が無いので、書き間違いとして止める)
    if (g_opt.yes && strcmp(cmd, "clone") != 0 && !g_opt.unlock) {
        fprintf(stderr, TR("[ERROR] --yes is only for clone and --unlock\n", "[ERROR] --yes は clone と --unlock でのみ使えます\n"));
        return 1;
    }
    if (g_opt.plain && strcmp(cmd, "flash") != 0 && strcmp(cmd, "clone") != 0 && strcmp(cmd, "verify") != 0) {
        fprintf(stderr, TR("[ERROR] --plain is only for flash, clone and verify\n", "[ERROR] --plain は flash、clone、verify でのみ使えます\n"));
        return 1;
    }
    // decrypt と encrypt は台につながない (2027/01/02)
    if (strcmp(cmd, "decrypt") == 0 || strcmp(cmd, "encrypt") == 0) {
        if (npos != 3) {
            usage();
            return 1;
        }
        if (strcmp(cmd, "encrypt") == 0) {
            return cmd_encrypt(pos[1], pos[2]) ? 0 : 1;
        }
        return cmd_decrypt(pos[1], pos[2]) ? 0 : 1;
    }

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
            fprintf(stderr, TR("[ERROR] --address is only for .bin (the other formats carry their own addresses)\n", "[ERROR] --address は .bin でのみ使えます (ほかの形式はアドレスを含んでいます)\n"));
            return 1;
        }
        if (!fimage_load(&g_im, pos[1], f, g_opt.adr) || !plain_check(g_im.data, g_im.mask, pos[1])) {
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
            fprintf(stderr, TR("[ERROR] --force is not for patch (protected sectors must already be the new ones)\n", "[ERROR] --force は patch には使えません (保護セクタはすでに新しい内容である必要があります)\n"));
            return 1;
        }
        if (strcmp(cmd, "register") == 0) {
            return cmd_register(pos[1]) ? 0 : 1;
        }
    } else if (strcmp(cmd, "clone") == 0) {
        if (npos != 2) {
            usage();
            return 1;
        }
        if (g_opt.force) {
            fprintf(stderr, TR("[ERROR] --force is not for clone (clone writes the protected sectors itself)\n", "[ERROR] --force は clone には使えません (clone は保護セクタも書き込みます)\n"));
            return 1;
        }
        if (!load_512k(pos[1], g_img) || !plain_check(g_img, NULL, pos[1])) {
            return 1;
        }
    } else if (strcmp(cmd, "status") != 0 && strcmp(cmd, "id") != 0 && strcmp(cmd, "erase") != 0 &&
               strcmp(cmd, "reset") != 0 &&
               strcmp(cmd, "term") != 0) {
        fprintf(stderr, TR("[ERROR] unknown command [%s]\n", "[ERROR] 不明なコマンドです [%s]\n"), cmd);
        usage();
        return 1;
    }
    if (g_opt.log != NULL) {
        time_t t = time(NULL);
        struct tm *tm = localtime(&t);
        g_log = fopen(g_opt.log, "w");
        if (g_log == NULL) {
            fprintf(stderr, TR("[ERROR] cannot create %s\n", "[ERROR] %s を作成できません\n"), g_opt.log);
            return 1;
        }
        fprintf(g_log, "--- %04d/%02d/%02d %02d:%02d:%02d vbpc %d.%d %s", tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday,
                tm->tm_hour, tm->tm_min, tm->tm_sec, VBPC_MAJOR, VBPC_MINOR, cmd);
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
    } else if (strcmp(cmd, "id") == 0) {
        ok = cmd_id();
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
    } else if (strcmp(cmd, "clone") == 0) {
        ok = cmd_clone();
    } else if (strcmp(cmd, "erase") == 0) {
        check_table(0);
        ok = cmd_erase();
    } else if (strcmp(cmd, "verify") == 0) {
        ok = cmd_verify();
    } else if (strcmp(cmd, "reset") == 0) {
        ok = mon_reset();
        printf(ok ? TR("[INFO] reset sent; the app starts\n", "[INFO] リセットを送信しました。アプリが起動します\n") : TR("[ERROR] no answer to reset\n", "[ERROR] リセットに応答がありません\n"));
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
