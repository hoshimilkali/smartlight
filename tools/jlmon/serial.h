// serial.h - Windows の COM ポート (USB の CDC、usbser.sys) を開いて読み書きする (jlmon、2026/12/26)
#ifndef SERIAL_H
#define SERIAL_H

#include <stddef.h>

// VID と PID が一致する機器の COM ポートの名前 ("COM6" など) を name に入れる。見つかれば 1、無ければ 0。
// SetupAPI で「ポート (COM と LPT)」の機器の一覧をたどる。1 回に数十 ms から 1 秒ほどかかることがある
int ser_find(const char *vidpid, char *name, size_t size);

// その名前の COM ポートが、いま存在するか (QueryDosDevice で調べる。速い)
int ser_exists(const char *name);

// 開く。115200bps 8N1 (CDC では意味を持たない)、DTR と RTS を立てる。成功で 1
int ser_open(const char *name);
void ser_close(void);

// n バイトを送る。成功で 1
int ser_write(const void *buf, size_t n);

// 最大 n バイトを受ける。何か届くか timeout_ms たつと戻る。受けたバイト数を返す (0 = 時間切れ、-1 = 誤り)
int ser_read(void *buf, size_t n, unsigned int timeout_ms);

// 1 行を受ける (LF で区切り、CR と LF は取り除く)。timeout_ms のうちに 1 行がそろえば 1、時間切れで 0、誤りで -1。
// 長すぎる行は size - 1 文字で切る (残りは捨てる)
int ser_readline(char *line, size_t size, unsigned int timeout_ms);

// 受けたが、まだ行として返していないものを捨てる
void ser_flush_input(void);

#endif
