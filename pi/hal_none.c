// hal_none.c - GPIO の無い環境 (PC) のための空の HAL (2026/12/29)
//
// vbisp の apply と info (差分の処理だけで、ターゲットにつながない命令) を PC で試すときに使う。
// ターゲットにつなぐ命令は hal_open で失敗する。
#include "hal.h"

#include <stdio.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <time.h>
#endif

int hal_open(void) {
    fprintf(stderr, "this build has no GPIO (hal_none.c); only apply and info work\n");
    return 0;
}

void hal_close(void) {
}

void hal_line_low(int pin) {
    (void)pin;
}

void hal_line_rel(int pin) {
    (void)pin;
}

int hal_line(int pin) {
    (void)pin;
    return 1;
}

void hal_out(int pin, int level) {
    (void)pin;
    (void)level;
}

uint64_t hal_ns(void) {
    return 0;
}

void hal_sleep_ms(uint32_t ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    struct timespec ts;

    ts.tv_sec = ms / 1000u;
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    nanosleep(&ts, 0);
#endif
}

void hal_realtime(void) {
}
