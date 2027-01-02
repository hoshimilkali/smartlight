// serial.c - Windows の COM ポートの読み書き (vbpc、2026/12/26)
//
// 受けたバイトはこのファイルの中の緩衝 (g_rx) に溜め、ser_readline で行に切り分ける。
// ReadFile の待ちは COMMTIMEOUTS で決める: ReadIntervalTimeout = MAXDWORD、ReadTotalTimeoutMultiplier = MAXDWORD、
// ReadTotalTimeoutConstant = t にすると、「1 バイトでも届いていればすぐ戻る、何も無ければ t ms 待つ」になる (Win32 の文書の規則)。

#include <windows.h>
#include <setupapi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "serial.h"

static HANDLE g_h = INVALID_HANDLE_VALUE;
static unsigned int g_tmo = 0xFFFFFFFFu;    // いま設定してある ReadTotalTimeoutConstant (同じなら設定し直さない)
static char g_rx[65536];                    // 受けたが行として返していないもの
static size_t g_rn = 0;

// 調べるための記録 (2027/01/02、読み出しで 64 バイトが抜ける件)。環境変数で有効にする。
//   VBPC_RAW=<file>     ReadFile が 1 バイト以上返すたびに、"<開いてからの us> <バイト数>\n" と受けたバイトそのものを追記する
//   VBPC_SLOW_US=<n>    ReadFile が返すたびに n us 待つ (PC の受け取りを遅くして、抜ける位置が時刻によるか量によるかを見る)
//   VBPC_RDMAX=<n>      1 回の ReadFile で受ける最大のバイト数 (既定は緩衝の空きのすべて)
static FILE *g_raw = NULL;
static unsigned int g_slow_us = 0;
static DWORD g_rdmax = 0;
static LARGE_INTEGER g_qpf, g_qp0;

// 環境変数を読んで記録を始める (ser_open から呼ぶ)
static void dbg_init(void) {
    const char *s;

    if (g_raw == NULL && (s = getenv("VBPC_RAW")) != NULL && *s) {
        g_raw = fopen(s, "ab");
    }
    s = getenv("VBPC_SLOW_US");
    g_slow_us = (s != NULL) ? (unsigned int)strtoul(s, NULL, 0) : 0;
    s = getenv("VBPC_RDMAX");
    g_rdmax = (s != NULL) ? (DWORD)strtoul(s, NULL, 0) : 0;
    QueryPerformanceFrequency(&g_qpf);
    QueryPerformanceCounter(&g_qp0);
}

// ReadFile が返した直後に呼ぶ。記録と待ち
static void dbg_got(const void *buf, DWORD got) {
    LARGE_INTEGER t;

    if (got == 0) {
        return;
    }
    if (g_raw != NULL) {
        QueryPerformanceCounter(&t);
        fprintf(g_raw, "%llu %lu\n", (unsigned long long)((t.QuadPart - g_qp0.QuadPart) * 1000000 / g_qpf.QuadPart),
                (unsigned long)got);
        fwrite(buf, 1, got, g_raw);
        fflush(g_raw);
    }
    if (g_slow_us) {
        LARGE_INTEGER e;
        QueryPerformanceCounter(&t);
        do {
            QueryPerformanceCounter(&e);    // 短い待ちなので Sleep (1 ms 以上になる) ではなく回して待つ
        } while ((unsigned long long)((e.QuadPart - t.QuadPart) * 1000000 / g_qpf.QuadPart) < g_slow_us);
    }
}

// 1 回の ReadFile で受ける大きさ (VBPC_RDMAX で絞る)
static DWORD dbg_cap(DWORD n) {
    return (g_rdmax != 0 && n > g_rdmax) ? g_rdmax : n;
}

// 「ポート (COM と LPT)」のクラス {4D36E978-E325-11CE-BFC1-08002BE10318}
static const GUID g_ports = {0x4D36E978, 0xE325, 0x11CE, {0xBF, 0xC1, 0x08, 0x00, 0x2B, 0xE1, 0x03, 0x18}};

int ser_find(const char *vidpid, char *name, size_t size) {
    HDEVINFO di;
    SP_DEVINFO_DATA dd;
    DWORD i;
    int found = 0;

    di = SetupDiGetClassDevsA(&g_ports, NULL, NULL, DIGCF_PRESENT);
    if (di == INVALID_HANDLE_VALUE) {
        return 0;
    }
    for (i = 0; !found; i++) {
        char hw[1024];
        DWORD type, len;
        HKEY k;

        dd.cbSize = sizeof(dd);
        if (!SetupDiEnumDeviceInfo(di, i, &dd)) {
            break;
        }
        // ハードウェア ID (例 "USB\VID_1209&PID_0002&REV_0100") に vidpid ("VID_1209&PID_0002") が含まれるか
        memset(hw, 0, sizeof(hw));
        if (!SetupDiGetDeviceRegistryPropertyA(di, &dd, SPDRP_HARDWAREID, &type, (BYTE *)hw, sizeof(hw) - 2, NULL)) {
            continue;
        }
        if (strstr(hw, vidpid) == NULL) {
            continue;
        }
        // 機器のレジストリの "PortName" が COM ポートの名前
        k = SetupDiOpenDevRegKey(di, &dd, DICS_FLAG_GLOBAL, 0, DIREG_DEV, KEY_READ);
        if (k == INVALID_HANDLE_VALUE) {
            continue;
        }
        len = (DWORD)size;
        if (RegQueryValueExA(k, "PortName", NULL, &type, (BYTE *)name, &len) == ERROR_SUCCESS && type == REG_SZ) {
            name[size - 1] = 0;
            found = 1;
        }
        RegCloseKey(k);
    }
    SetupDiDestroyDeviceInfoList(di);
    return found;
}

int ser_exists(const char *name) {
    char t[512];

    return QueryDosDeviceA(name, t, sizeof(t)) != 0;
}

int ser_open(const char *name) {
    char path[64];
    DCB dcb;

    snprintf(path, sizeof(path), "\\\\.\\%s", name);    // COM10 以上も開けるように \\.\ を付ける
    g_h = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (g_h == INVALID_HANDLE_VALUE) {
        return 0;
    }
    SetupComm(g_h, 1u << 20, 1u << 16);     // 受けの緩衝の大きさの希望 (ドライバが従うとは限らない)
    memset(&dcb, 0, sizeof(dcb));
    dcb.DCBlength = sizeof(dcb);
    GetCommState(g_h, &dcb);
    dcb.BaudRate = 115200;
    dcb.ByteSize = 8;
    dcb.Parity = NOPARITY;
    dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE;
    dcb.fDtrControl = DTR_CONTROL_ENABLE;   // モニタは DTR が落ちるとポートが閉じられたとみなす
    dcb.fRtsControl = RTS_CONTROL_ENABLE;
    dcb.fOutxCtsFlow = FALSE;
    dcb.fOutxDsrFlow = FALSE;
    dcb.fOutX = FALSE;
    dcb.fInX = FALSE;
    if (!SetCommState(g_h, &dcb)) {
        CloseHandle(g_h);
        g_h = INVALID_HANDLE_VALUE;
        return 0;
    }
    g_tmo = 0xFFFFFFFFu;
    g_rn = 0;
    dbg_init();
    PurgeComm(g_h, PURGE_RXCLEAR | PURGE_TXCLEAR);
    return 1;
}

void ser_close(void) {
    if (g_h != INVALID_HANDLE_VALUE) {
        CloseHandle(g_h);
        g_h = INVALID_HANDLE_VALUE;
    }
    g_rn = 0;
}

int ser_write(const void *buf, size_t n) {
    DWORD w;

    if (!WriteFile(g_h, buf, (DWORD)n, &w, NULL)) {
        return 0;
    }
    return w == n;
}

int ser_read(void *buf, size_t n, unsigned int timeout_ms) {
    DWORD got;

    // 緩衝に残りがあれば先にそれを返す (ser_readline と混ぜて使う場合のため)
    if (g_rn) {
        size_t m = g_rn < n ? g_rn : n;
        memcpy(buf, g_rx, m);
        memmove(g_rx, g_rx + m, g_rn - m);
        g_rn -= m;
        return (int)m;
    }
    if (timeout_ms != g_tmo) {
        COMMTIMEOUTS to;
        memset(&to, 0, sizeof(to));
        to.ReadIntervalTimeout = MAXDWORD;
        to.ReadTotalTimeoutMultiplier = MAXDWORD;
        to.ReadTotalTimeoutConstant = timeout_ms ? timeout_ms : 1;
        to.WriteTotalTimeoutConstant = 3000;
        if (!SetCommTimeouts(g_h, &to)) {
            return -1;
        }
        g_tmo = timeout_ms;
    }
    if (!ReadFile(g_h, buf, dbg_cap((DWORD)n), &got, NULL)) {
        return -1;
    }
    dbg_got(buf, got);
    return (int)got;
}

int ser_readline(char *line, size_t size, unsigned int timeout_ms) {
    ULONGLONG t0 = GetTickCount64();

    for (;;) {
        char *lf = memchr(g_rx, '\n', g_rn);
        ULONGLONG el;
        DWORD got;

        if (lf != NULL) {
            size_t n = (size_t)(lf - g_rx);    // LF の手前までが 1 行
            size_t m = n;
            if (m > 0 && g_rx[m - 1] == '\r') {
                m--;
            }
            if (m > size - 1) {
                m = size - 1;
            }
            memcpy(line, g_rx, m);
            line[m] = 0;
            memmove(g_rx, lf + 1, g_rn - n - 1);
            g_rn -= n + 1;
            return 1;
        }
        if (g_rn == sizeof(g_rx)) {
            g_rn = 0;                           // LF の無い 64KB は捨てる (モニタは出さない)
        }
        el = GetTickCount64() - t0;
        if (el >= timeout_ms) {
            return 0;
        }
        if ((unsigned int)(timeout_ms - el) != g_tmo) {
            COMMTIMEOUTS to;
            memset(&to, 0, sizeof(to));
            to.ReadIntervalTimeout = MAXDWORD;
            to.ReadTotalTimeoutMultiplier = MAXDWORD;
            to.ReadTotalTimeoutConstant = (DWORD)(timeout_ms - el);
            to.WriteTotalTimeoutConstant = 3000;
            if (!SetCommTimeouts(g_h, &to)) {
                return -1;
            }
            g_tmo = (unsigned int)(timeout_ms - el);
        }
        if (!ReadFile(g_h, g_rx + g_rn, dbg_cap((DWORD)(sizeof(g_rx) - g_rn)), &got, NULL)) {
            return -1;
        }
        dbg_got(g_rx + g_rn, got);
        g_rn += got;
    }
}

void ser_flush_input(void) {
    char t[4096];

    g_rn = 0;
    while (ser_read(t, sizeof(t), 1) > 0) {
    }
    g_rn = 0;
}
