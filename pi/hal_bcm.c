// hal_bcm.c - Raspberry Pi 4 以前 (BCM2835、2836、2837、2711) の GPIO (2026/12/29)
//
// /dev/gpiomem を mmap して GPIO のレジスタを直接読み書きする。4 機種とも GPIO の先頭からの並びは同じ:
//   GPFSELn (0x00 + 4n): ピン 10 本ずつ、3 ビットで機能 (000 = 入力、001 = 出力)
//   GPSET0 (0x1C)、GPCLR0 (0x28): 1 を書いたピンを HIGH、LOW に
//   GPLEV0 (0x34): ピンの値
// /dev/gpiomem は gpio のグループなら root でなくても開けるが、実時間の優先度のために sudo で動かす。
// オープンドレインは「出力 LOW」と「入力」の切り替えで作る (出力の値は先に LOW にしておく)。
// Pi の内蔵のプルアップとプルダウンは触らない (GPPUD は 2711 で並びが違うため)。外付けの 4.7k ohm を使う。
#define _GNU_SOURCE
#include "hal.h"

#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#ifndef CLOCK_MONOTONIC_RAW
#define CLOCK_MONOTONIC_RAW CLOCK_MONOTONIC     // Linux 以外で文法だけを確かめるとき
#endif

#define GPFSEL0 0
#define GPSET0  (0x1C / 4)
#define GPCLR0  (0x28 / 4)
#define GPLEV0  (0x34 / 4)

static volatile uint32_t *g_gpio;
static uint32_t g_used;             // 使ったピン (hal_close で入力に戻す)

static void fsel(int pin, uint32_t mode) {
    volatile uint32_t *r = g_gpio + GPFSEL0 + pin / 10;
    int sh = (pin % 10) * 3;

    *r = (*r & ~(7u << sh)) | (mode << sh);
    g_used |= 1u << pin;
}

// Pi 5 では /dev/gpiomem の先が RP1 ではないので使えない。機種の名前で見分けて止める
static int is_pi5(void) {
    char buf[128];
    size_t n;
    FILE *f = fopen("/proc/device-tree/model", "r");

    if (!f) return 0;
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return strstr(buf, "Raspberry Pi 5") != 0 || strstr(buf, "Compute Module 5") != 0;
}

int hal_open(void) {
    int fd;
    void *p;

    if (is_pi5()) {
        fprintf(stderr, "this build supports Raspberry Pi 4 and earlier only (Pi 5 is not supported yet)\n");
        return 0;
    }
    fd = open("/dev/gpiomem", O_RDWR | O_SYNC);
    if (fd < 0) {
        fprintf(stderr, "cannot open /dev/gpiomem: %s\n", strerror(errno));
        return 0;
    }
    p = mmap(0, 4096, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (p == MAP_FAILED) {
        fprintf(stderr, "cannot mmap /dev/gpiomem: %s\n", strerror(errno));
        return 0;
    }
    g_gpio = (volatile uint32_t *)p;
    return 1;
}

void hal_close(void) {
    int pin;

    if (!g_gpio) return;
    for (pin = 0; pin < 28; pin++) {
        if (g_used & (1u << pin)) fsel(pin, 0);
    }
    g_used = 0;
}

void hal_line_low(int pin) {
    g_gpio[GPCLR0] = 1u << pin;
    fsel(pin, 1);
}

void hal_line_rel(int pin) {
    fsel(pin, 0);
}

int hal_line(int pin) {
    return (g_gpio[GPLEV0] >> pin) & 1u;
}

void hal_out(int pin, int level) {
    if (level) g_gpio[GPSET0] = 1u << pin; else g_gpio[GPCLR0] = 1u << pin;
    fsel(pin, 1);
}

uint64_t hal_ns(void) {
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return (uint64_t)ts.tv_sec * 1000000000u + (uint64_t)ts.tv_nsec;
}

void hal_sleep_ms(uint32_t ms) {
    struct timespec ts;

    ts.tv_sec = ms / 1000u;
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

// SCHED_FIFO で動けば、ほかのプロセスには止められない。ただし Linux は実時間のプロセスを 1 秒に 50ms ほど
// 止める (sched_rt_runtime_us の既定) ので、ローダの命令の記号が化けることはある (jl_sym_bad で見つける)。
// コアが 2 つ以上なら最後のコアに固定する (割り込みは主に CPU 0 に来る)
void hal_realtime(void) {
    struct sched_param sp;
    long n = sysconf(_SC_NPROCESSORS_ONLN);

    if (mlockall(MCL_CURRENT | MCL_FUTURE) != 0) {
        fprintf(stderr, "warning: mlockall: %s\n", strerror(errno));
    }
    memset(&sp, 0, sizeof sp);
    sp.sched_priority = 50;
    if (sched_setscheduler(0, SCHED_FIFO, &sp) != 0) {
        fprintf(stderr, "warning: SCHED_FIFO: %s (run with sudo)\n", strerror(errno));
    }
    if (n > 1) {
        cpu_set_t set;

        CPU_ZERO(&set);
        CPU_SET((int)(n - 1), &set);
        if (sched_setaffinity(0, sizeof set, &set) != 0) {
            fprintf(stderr, "warning: sched_setaffinity: %s\n", strerror(errno));
        }
    }
}
