// lang.c - 表示の言語を選ぶ (vbpi と vbpc で共通、2027/01/02)。決まりは lang.h

#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#ifdef _WIN32
#include <windows.h>
#endif
#include "lang.h"

int g_ja = 0;

#ifdef _WIN32
static UINT g_cp0 = 0;          // 起動のときのコンソールの出力の文字コード (0 = 変えていない)

// 終わるときにコンソールの文字コードを元に戻す (変えたままだと、同じ窓のほかのプログラムの表示が変わるため)
static void restore_cp(void) {
    if (g_cp0 != 0) {
        SetConsoleOutputCP(g_cp0);
    }
}

// Ctrl+C などで止められたときも戻す (atexit は呼ばれないため)。FALSE を返して、既定の処理 (終わる) に任せる
static BOOL WINAPI on_ctrl(DWORD type) {
    (void)type;
    restore_cp();
    return FALSE;
}
#endif

#ifndef _WIN32
// s の中に、大文字と小文字を区別せずに w があるか
static int has_ci(const char *s, const char *w) {
    size_t n = strlen(w), i;

    for (; *s; s++) {
        for (i = 0; i < n; i++) {
            if (s[i] == 0 || tolower((unsigned char)s[i]) != tolower((unsigned char)w[i])) {
                break;
            }
        }
        if (i == n) {
            return 1;
        }
    }
    return 0;
}
#endif

void lang_init(void) {
    const char *v = getenv("VB_LANG");

    if (v != NULL && (strncmp(v, "ja", 2) == 0 || strncmp(v, "en", 2) == 0)) {
        g_ja = v[0] == 'j';
    } else {
#ifdef _WIN32
        g_ja = PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_JAPANESE;
#else
        const char *names[3] = {"LC_ALL", "LC_MESSAGES", "LANG"};
        int i;
        v = NULL;
        for (i = 0; i < 3; i++) {
            const char *e = getenv(names[i]);
            if (e != NULL && *e) {
                v = e;
                break;
            }
        }
        g_ja = v != NULL && strncmp(v, "ja", 2) == 0 && (has_ci(v, "utf-8") || has_ci(v, "utf8"));
#endif
    }
#ifdef _WIN32
    if (g_ja) {
        UINT cp = GetConsoleOutputCP();
        // コンソールにつながっていないとき (ファイルへの出力) は 0 が返る。そのときは変えない (出すバイトは UTF-8 のまま)
        if (cp != 0 && cp != CP_UTF8 && SetConsoleOutputCP(CP_UTF8)) {
            g_cp0 = cp;
            atexit(restore_cp);
            SetConsoleCtrlHandler(on_ctrl, TRUE);
        }
    }
#endif
}
