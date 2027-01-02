// mon.c - VB6816D の常駐のモニタとの通信 (vbpc、2026/12/26)
//
// 命令と答えの形は payload/usbcdc.c の先頭の説明のとおり (行末は送るとき CR、答えは CR LF)。
//   I            -> "I ver 4 jedec 856013 sr1 00 sr2 00 wr 003000 004000 ... t ... m ... x 0"
//   R <番地> <長さ> -> 256 バイトごとに "D <番地 6 桁> <64 桁>" を 8 行と "B <番地> OK"、最後に "read done: <数> blocks"
//   C <番地> <長さ> -> "C <番地 6 桁> <長さ 6 桁> <CRC 4 桁>"
//   L <位置> <データ> -> "L <位置 2 桁> <数 2 桁>"
//   P <番地> <CRC> -> "P <番地> <結果> ..."、S <番地> -> "S <番地> <結果> ..." (結果は ok、guard、prot、wel、timeout、verify、crc)
//   Q            -> "Q reset"
//   誤り          -> "E arg"、"E long"、"E mon" (合図の前)
// 常駐のモニタ (MON_BOOT=2) は、起動のあとバスのリセットから約 3 秒のうちに合図の行 "MON" を受けないとアプリへ戻る。
// 合図のあとは、ポートが閉じられて (DTR = 0) から 10 秒でリセットする。セッションの途中の "MON" にも "MON ok" と答える。

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "serial.h"
#include "mon.h"
#include "../../pi/lang.h"

FILE *g_log = NULL;

#define VIDPID "VID_1209&PID_0002"

static void log_line(const char *pre, const char *s) {
    if (g_log != NULL) {
        fprintf(g_log, "%s%s\n", pre, s);
        fflush(g_log);
    }
}

unsigned int crc16(const uint8_t *p, size_t n) {
    unsigned int c = 0xFFFFu;
    size_t i;
    int k;

    for (i = 0; i < n; i++) {
        c ^= (unsigned int)p[i] << 8;
        for (k = 0; k < 8; k++) {
            c = (c & 0x8000u) ? ((c << 1) ^ 0x1021u) : (c << 1);
            c &= 0xFFFFu;
        }
    }
    return c;
}

// 16 進の 1 文字の値 (16 進でなければ -1)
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

// s から n 桁の 16 進を読む。読めなければ 0
static int hexn(const char *s, int n, unsigned int *v) {
    unsigned int x = 0;
    int i;

    for (i = 0; i < n; i++) {
        int d = hexv((unsigned char)s[i]);
        if (d < 0) {
            return 0;
        }
        x = (x << 4) | (unsigned int)d;
    }
    *v = x;
    return 1;
}

int mon_connect(const char *port, unsigned int wait_s, char *used, size_t size) {
    ULONGLONG t0 = GetTickCount64();
    ULONGLONG tf;
    char line[256];
    int ok = 0;

    // 1. ポートが現れるのを待つ。名前の指定があれば QueryDosDevice を 20ms ごと (合図の 3 秒に間に合わせるため)、
    //    無ければ SetupAPI で VID と PID を 300ms ごとに探す
    for (;;) {
        if (port[0] != 0) {
            if (ser_exists(port)) {
                snprintf(used, size, "%s", port);
                break;
            }
            Sleep(20);
        } else {
            if (ser_find(VIDPID, used, size)) {
                break;
            }
            Sleep(300);
        }
        if (GetTickCount64() - t0 > (ULONGLONG)wait_s * 1000u) {
            fprintf(stderr, TR("[ERROR] no COM port appeared in %u s\n", "[ERROR] %u 秒以内に COM ポートが見つかりませんでした\n"), wait_s);
            return 0;
        }
    }
    tf = GetTickCount64();
    // 2. 開く。現れた直後は開けないことがあるので、10 秒まで 20ms ごとに開き直す
    while (!ser_open(used)) {
        if (GetTickCount64() - tf > 10000u) {
            fprintf(stderr, TR("[ERROR] cannot open %s\n", "[ERROR] %s を開けません\n"), used);
            return 0;
        }
        Sleep(20);
    }
    // 3. 合図の行 "MON" を、"MON ok" が返るまで 300ms ごとに送る (10 秒まで)
    while (!ok && GetTickCount64() - tf < 10000u) {
        ULONGLONG ts = GetTickCount64();
        if (!ser_write("MON\r", 4)) {
            break;
        }
        while (GetTickCount64() - ts < 300u) {
            int r = ser_readline(line, sizeof(line), 300u - (unsigned int)(GetTickCount64() - ts));
            if (r <= 0) {
                break;
            }
            log_line("", line);
            if (strcmp(line, "MON ok") == 0) {
                ok = 1;
                break;
            }
        }
    }
    if (!ok) {
        fprintf(stderr, TR("[ERROR] the monitor did not answer MON on %s (it waits only about 3 s after power-on)\n", "[ERROR] %s のモニタが MON に応答しませんでした (モニタが待つのは電源投入後の約 3 秒だけです)\n"), used);
        ser_close();
        return 0;
    }
    printf(TR("[INFO] connected to %s, MON ok %u ms after the port appeared\n", "[INFO] %s に接続しました。ポートが確認できてから %u ms で MON ok\n"), used, (unsigned int)(GetTickCount64() - tf));
    // 重ねて送った "MON" への答えが遅れて届くことがあるので、200ms の間に来た行は捨てる
    {
        ULONGLONG ts = GetTickCount64();
        while (GetTickCount64() - ts < 200u) {
            if (ser_readline(line, sizeof(line), 50) > 0) {
                log_line("", line);
            }
        }
    }
    return 1;
}

void mon_close(void) {
    ser_close();
}

int mon_cmd(const char *cmd, char *resp, size_t size, unsigned int timeout_ms) {
    char out[256];
    ULONGLONG t0;
    int c0 = cmd[0] & ~0x20;    // 命令の文字 (大文字)

    snprintf(out, sizeof(out), "%s\r", cmd);
    log_line("> ", cmd);
    if (!ser_write(out, strlen(out))) {
        fprintf(stderr, TR("[ERROR] write to the port failed\n", "[ERROR] ポートへの書き込みに失敗しました\n"));
        return 0;
    }
    t0 = GetTickCount64();
    for (;;) {
        ULONGLONG el = GetTickCount64() - t0;
        int r;
        if (el >= timeout_ms) {
            break;
        }
        r = ser_readline(resp, size, timeout_ms - (unsigned int)el);
        if (r < 0) {
            break;
        }
        if (r == 0) {
            continue;
        }
        log_line("", resp);
        if (resp[0] == c0 && resp[1] == ' ') {
            return 1;
        }
        if (resp[0] == 'E' && resp[1] == ' ') {
            return 0;
        }
        // ほかの行 ("MON ok" の残りなど) は読み捨てる
    }
    snprintf(resp, size, "%s", TR("(no answer)", "(応答なし)"));
    log_line("# ", "no answer");
    return 0;
}

int mon_get_info(struct mon_info *mi) {
    const char *p;
    unsigned int v;

    memset(mi, 0, sizeof(*mi));
    if (!mon_cmd("I", mi->line, sizeof(mi->line), 3000)) {
        return 0;
    }
    if (sscanf(mi->line, "I ver %x jedec %x sr1 %x sr2 %x", &mi->ver, &mi->jedec, &mi->sr1, &mi->sr2) != 4) {
        return 0;
    }
    // " wr" のあとの " <6 桁> <6 桁>" の組 (版 3 までは 1 組、版 4 の WR_SET=1 では 7 組)
    p = strstr(mi->line, " wr ");
    if (p == NULL) {
        return 0;
    }
    p += 3;
    while (mi->nwin < WIN_MAX && p[0] == ' ' && hexn(p + 1, 6, &v) && p[7] == ' ' && hexn(p + 8, 6, &mi->hi[mi->nwin])) {
        mi->lo[mi->nwin] = v;
        mi->nwin++;
        p += 14;
    }
    return mi->nwin > 0;
}

int mon_in_window(const struct mon_info *mi, unsigned int adr, unsigned int len) {
    unsigned int i;

    for (i = 0; i < mi->nwin; i++) {
        if (adr >= mi->lo[i] && adr + len <= mi->hi[i]) {
            return 1;
        }
    }
    return 0;
}

int mon_crc(unsigned int adr, unsigned int len, unsigned int *crc) {
    char cmd[64], r[256];
    unsigned int a, n;

    snprintf(cmd, sizeof(cmd), "C %X %X", adr, len);
    if (!mon_cmd(cmd, r, sizeof(r), 5000)) {
        fprintf(stderr, TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, r);
        return 0;
    }
    if (sscanf(r, "C %x %x %x", &a, &n, crc) != 3 || a != adr || n != len) {
        fprintf(stderr, TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, r);
        return 0;
    }
    return 1;
}

// 1 回の R で読む大きさ (2027/01/02)。Windows の usbser.sys は、アプリが受け取らない間に 16KB までしか溜めず、
// それを超えて届いたパケットを捨てる (SetupComm で大きくしても増えない。VBPC_SLOW_US=40000 の試験で 16384 バイトで抜けた)。
// 256 バイトの読み出しは文字にすると 613 文字 (D の行 75 文字 x 8 と B の行 13 文字) なので、4KB は約 9.8KB になり、
// PC が途中で何十 ms 止まっても 16KB を超えない。モニタは命令を受けるまで送らないので、R と R の間は溜まらない
#define RD_CHUNK  0x1000u
#define RD_RETRY  3u        // 1 つの R の誤りでやり直す回数

// R を 1 回送って len バイト (RD_CHUNK 以下) を受ける。1 = 読めた、0 = 行の誤りか時間切れ (やり直せる)、
// -1 = やり直しても無駄な誤り (モニタの "E" の答え、書けない、メモリ不足)
static int mon_read_chunk(unsigned int adr, unsigned int len, uint8_t *buf) {
    char cmd[64], line[256];
    unsigned int nch = len / 32u, got = 0, blocks = 0;
    unsigned char seen[RD_CHUNK / 32u];

    memset(seen, 0, sizeof(seen));
    snprintf(cmd, sizeof(cmd), "R %X %X", adr, len);
    log_line("> ", cmd);
    snprintf(line, sizeof(line), "%s\r", cmd);
    if (!ser_write(line, strlen(line))) {
        return -1;
    }
    for (;;) {
        int r = ser_readline(line, sizeof(line), 3000);
        unsigned int a, v;
        if (r <= 0) {
            fprintf(stderr, TR("[WARN] read timed out at 0x%05X\n", "[WARN] 0x%05X で読み出しがタイムアウトしました\n"), adr + got * 32u);
            return 0;
        }
        if (line[0] == 'D' && line[1] == ' ') {
            int i;
            // "D <6 桁> <64 桁>" (D の行はログに書かない。512KB で 16384 行になるため)
            if (strlen(line) != 73 || !hexn(line + 2, 6, &a) || a < adr || a >= adr + len || ((a - adr) % 32u) != 0) {
                fprintf(stderr, TR("[WARN] bad data line [%s]\n", "[WARN] データ行が正しくありません [%s]\n"), line);
                return 0;
            }
            for (i = 0; i < 32; i++) {
                if (!hexn(line + 9 + 2 * i, 2, &v)) {
                    fprintf(stderr, TR("[WARN] bad data line [%s]\n", "[WARN] データ行が正しくありません [%s]\n"), line);
                    return 0;
                }
                buf[a - adr + (unsigned int)i] = (uint8_t)v;
            }
            if (!seen[(a - adr) / 32u]) {
                seen[(a - adr) / 32u] = 1;
                got++;
            }
        } else if (line[0] == 'B' && line[1] == ' ') {
            if (strstr(line, " OK") == NULL) {
                log_line("", line);
                fprintf(stderr, TR("[ERROR] %s\n", "[ERROR] %s\n"), line);
                return -1;
            }
            blocks++;
        } else if (strncmp(line, "read done", 9) == 0) {
            log_line("", line);
            break;
        } else {
            log_line("", line);
            if (line[0] == 'E' && line[1] == ' ') {
                fprintf(stderr, TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, line);
                return -1;
            }
        }
    }
    if (got != nch || blocks != len / PAGE) {
        fprintf(stderr, TR("[WARN] read incomplete at 0x%05X: %u of %u lines, %u blocks\n", "[WARN] 0x%05X の読み出しが不完全です: %u / %u 行、%u ブロック\n"), adr, got, nch, blocks);
        return 0;
    }
    return 1;
}

// 誤りのあと、モニタがまだ送っている残り (R の途中の行) を捨てる。100 ms 何も来なければ終わり (4KB の残りは約 20 ms で届く)
static void drain_input(void) {
    char t[4096];
    ULONGLONG t0 = GetTickCount64();

    while (ser_read(t, sizeof(t), 100) > 0 && GetTickCount64() - t0 < 5000) {
    }
    ser_flush_input();
}

// adr から len バイトを読む。RD_CHUNK ずつ R を送り、誤った R はそこだけ RD_RETRY 回までやり直す
int mon_read(unsigned int adr, unsigned int len, uint8_t *buf, int progress) {
    unsigned int k, retries = 0;
    ULONGLONG t0 = GetTickCount64();

    if ((adr % PAGE) != 0 || (len % PAGE) != 0 || len == 0 || adr + len > FLASH_SIZE) {
        fprintf(stderr, TR("[ERROR] read range must be in 0x100 units inside 512KB\n", "[ERROR] 読み出しの範囲は 512KB の中で 0x100 単位で指定してください\n"));
        return 0;
    }
    for (k = 0; k < len; ) {
        unsigned int m = len - k > RD_CHUNK ? RD_CHUNK : len - k;
        int r = mon_read_chunk(adr + k, m, buf + k);
        if (r < 0) {
            return 0;
        }
        if (r == 0) {
            drain_input();
            if (++retries > RD_RETRY) {
                fprintf(stderr, TR("[ERROR] read failed at 0x%05X after %u retries\n", "[ERROR] 0x%05X の読み出しが %u 回の再試行でも失敗しました\n"), adr + k, RD_RETRY);
                return 0;
            }
            fprintf(stderr, TR("[INFO] retry the read at 0x%05X (%u)\n", "[INFO] 0x%05X を再度読み出します (%u)\n"), adr + k, retries);
            continue;
        }
        retries = 0;
        k += m;
        // 進み具合は R と R の間に出す (モニタは送っていないので、表示で止まっても取りこぼさない)
        if (progress && (k % 0x10000u) == 0) {
            printf(TR("[INFO] read 0x%05X / 0x%05X\r", "[INFO] 読み出し中 0x%05X / 0x%05X\r"), k, len);
            fflush(stdout);
        }
    }
    if (progress) {
        printf(TR("\n[INFO] read 0x%05X bytes in %u ms\n", "\n[INFO] 0x%05X バイトを %u ms で読み出しました\n"), len, (unsigned int)(GetTickCount64() - t0));
    }
    return 1;
}

int mon_erase(unsigned int adr) {
    char cmd[64], r[256], res[32];
    unsigned int a;

    snprintf(cmd, sizeof(cmd), "S %X", adr);
    if (!mon_cmd(cmd, r, sizeof(r), 5000) || sscanf(r, "S %x %31s", &a, res) != 2 || a != adr || strcmp(res, "ok") != 0) {
        fprintf(stderr, TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, r);
        return 0;
    }
    return 1;
}

int mon_prog_page(unsigned int adr, const uint8_t *data) {
    char cmd[128], r[256], res[32], exp[16];
    unsigned int a, q;
    int i, blank = 1;

    for (i = 0; i < (int)PAGE; i++) {
        if (data[i] != 0xFF) {
            blank = 0;
            break;
        }
    }
    if (blank) {
        return 1;   // 消去したままでよい
    }
    // ページの緩衝の位置 0x00、0x20、... 0xE0 に 32 バイトずつ置く
    for (q = 0; q < 8; q++) {
        int n = snprintf(cmd, sizeof(cmd), "L %02X ", q * 32u);
        for (i = 0; i < 32; i++) {
            n += snprintf(cmd + n, sizeof(cmd) - (size_t)n, "%02X", data[q * 32u + (unsigned int)i]);
        }
        snprintf(exp, sizeof(exp), "L %02X 20", q * 32u);
        if (!mon_cmd(cmd, r, sizeof(r), 3000) || strcmp(r, exp) != 0) {
            fprintf(stderr, TR("[ERROR] load at 0x%05X+%02X -> %s\n", "[ERROR] 0x%05X+%02X の転送 -> %s\n"), adr, q * 32u, r);
            return 0;
        }
    }
    // 緩衝の CRC を付けて書かせる (モニタは CRC を確かめ、書いたあと読み返して比べる)
    snprintf(cmd, sizeof(cmd), "P %X %04X", adr, crc16(data, PAGE));
    if (!mon_cmd(cmd, r, sizeof(r), 3000) || sscanf(r, "P %x %31s", &a, res) != 2 || a != adr || strcmp(res, "ok") != 0) {
        fprintf(stderr, TR("[ERROR] %s -> %s\n", "[ERROR] %s -> %s\n"), cmd, r);
        return 0;
    }
    return 1;
}

int mon_reset(void) {
    char r[256];

    if (!mon_cmd("Q", r, sizeof(r), 3000)) {
        return 0;
    }
    return strncmp(r, "Q reset", 7) == 0;
}
