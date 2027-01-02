// backup.h - vbpi と vbpc が書く前に残す 512KB の控え (2027/01/02)。決まりは backup.c の先頭の説明
#ifndef BACKUP_H
#define BACKUP_H

#include <stddef.h>
#include <stdint.h>

#define BK_SIZE     0x80000u    // 控えの大きさ (Flash 全体、512KB)
#define BK_BTIF     0x7EF00u    // 台の目印 BTIF の番地 (先頭の 10 バイトを名前に使う)
#define BK_DEFAULT  "backup"    // 控えのディレクトリの既定 (カレントディレクトリの下)

// bk_save、bk_origin の戻り値
#define BK_ERR  0               // 誤り (理由は bk_msg)。控えは残っていない
#define BK_NEW  1               // 新しいファイルを作った
#define BK_SAME 2               // 同じ中身のファイルがもうある (path はそのファイル)。新しいファイルは作らない
#define BK_DIFF 3               // bk_origin: origin のファイルがもうあり、中身が違う。上書きしない

extern char bk_msg[512];        // 誤りの理由 (英語、改行なし)

// BTIF の 10 バイトを 16 進の小文字 20 文字にする (id は 21 バイト以上)
void bk_id(const uint8_t *btif10, char *id);
// <dir>/origin_<id>.bin の名前を作る (ファイルがあるかは見ない)
void bk_origin_name(const char *dir, const char *id, char *path, size_t n);
// 控えのディレクトリが無ければ作る (1 段だけ)。作れなければ 0
int bk_dir(const char *dir);
// 512KB の img を backup_<BTIF>_<連番>.bin として残す。同じ BTIF のいちばん新しい控えか origin と同じ中身なら作らない
int bk_save(const char *dir, const uint8_t *img, char *path, size_t n);
// 512KB の img を origin_<BTIF>.bin として残す。もうあれば作らない (BK_SAME か BK_DIFF)
int bk_origin(const char *dir, const uint8_t *img, char *path, size_t n);

// 台の BTIF と常駐モニタの版を 1 行 (改行なし) にする。live_ver はモニタが答えた版 (0 なら img のヘッダから求める)
void bk_unit_desc(const uint8_t *img, unsigned int live_ver, char *out, size_t n);
#endif
