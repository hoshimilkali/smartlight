// jldec.h - Jieli BR25 (AC696N) の 512KB の Flash の像の暗号を解く (vbpc decrypt) と暗号化する (vbpc encrypt、2027/01/02)
//
// 手順は tools/jl_unpack.py (kagaimiq/jl-misctools、MIT の書き直し) と同じで、結果は jl_unpack.py の decrypted.bin と同じになる。
#ifndef JLDEC_H
#define JLDEC_H

#include <stddef.h>
#include <stdint.h>

#define JLDEC_SIZE 0x80000u

struct jldec_info {
    unsigned int chipkey;   // isd_config.ini から求めた鍵
    unsigned int appbase;   // アプリの領域の始め (app_dir_head のデータ)
    int ntop;               // 上位の一覧の項目の数
    int nbank;              // uboot のバンクの数
    int napp;               // アプリの領域の項目の数
};

// b (512KB) の暗号をその場で解く。失敗したら理由を err に入れて 0 (b は途中まで解いたものになる)
int jl_decrypt(uint8_t *b, struct jldec_info *inf, char *err, size_t errlen);
// 平文の b (512KB) をその場で暗号化する (vbpc encrypt、--plain)。解き直して元に戻ることも確かめる。失敗したら 0 (b は平文のまま)
int jl_encrypt(uint8_t *b, struct jldec_info *inf, char *err, size_t errlen);
// 像の種類 (上位の一覧の最初の項目の CRC で見分ける)
#define JL_UNKNOWN   0
#define JL_ENCRYPTED 1
#define JL_PLAIN     2
int jl_kind(const uint8_t *b);

#endif
