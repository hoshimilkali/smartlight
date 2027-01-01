// jlisp.h - VB6816D (BR25) の Flash のローダ (payload/jlloader.c) と話すドングル側の手順 (2026/12/25)
//
// 仕様は docs/loader-protocol.md。このファイルと jlisp.c はマイコンに依存しない。
// ドングルごとに、下の HAL (ピンと時間) の関数と変数を用意する。
#ifndef JLISP_H
#define JLISP_H

#include <stdint.h>

// ---- HAL (ドングルごとに作る) ----
void     jl_hal_dp_low(void);       // D+ を LOW に引く
void     jl_hal_dp_rel(void);       // D+ を放す (HIGH はプルアップ)
int      jl_hal_dm(void);           // D- を読む (0 か 1)
uint32_t jl_hal_now(void);          // 増え続ける時刻 (一周してよい)
extern uint32_t jl_hal_tpu;         // jl_hal_now の 1us あたりの数

// ---- 調整できる値 (jl_init の前に変えてよい) ----
typedef struct {
    uint32_t ts_us;                 // 命令の記号「短」(0) の LOW の長さ (既定 4us)
    uint32_t tl_us;                 // 「長」(1) の LOW の長さ (既定 12us)
    uint32_t th_us;                 // 記号の間の HIGH の長さ (既定 10us)
    uint32_t clk_hz;                // 応答を読むクロック (既定 100000Hz。200kHz では取りこぼすことがあった)
    uint32_t ready_delay_us;        // 準備完了 (D- = HIGH) を見てから最初のクロックまで (既定 100us)
    uint32_t sym_tol_us;            // 記号の LOW の長さの許容 (既定 0 = 見ない)。0 でなければ、LOW の始めが遅れたか
                                    // 終わりが延びたかを測り、この値を超えたら jl_sym_bad を 1 増やす (2026/12/29、
                                    // OS に止められることのある Raspberry Pi のため)
} jl_cfg_t;

extern jl_cfg_t jl_cfg;
// 段階ごとの時間の合計 (jl_hal_now の数、2026/12/30、Raspberry Pi で READ が見込みの 4 倍かかった原因を調べるため)。
// 0 = 準備完了の待ち、1 = フレームの送信、2 = 準備中から応答の準備完了まで、3 = 応答の受け取り。呼び出し側が 0 にしてよい
extern uint32_t jl_tm[4];
// 遅れの分布 (2026/12/30、Pi で命令が化ける原因を調べるため)。段 k は [2^(k-1), 2^k) us (段 0 は 1us 未満、段 8 は 128us 以上)。
// jl_lowx: 命令の記号の LOW が予定より延びた長さ。jl_late: wait_from の待ちが予定より遅れて終わった長さ (OS に止められた長さ)。
// jl_nsym: 送った記号の数。呼び出し側が 0 にしてよい
#define JL_HIST_N 9
extern uint32_t jl_lowx[JL_HIST_N];
extern uint32_t jl_late[JL_HIST_N];
extern uint32_t jl_nsym;
extern uint32_t jl_sym_bad;         // 許容を外れた記号の数 (sym_tol_us が 0 でないとき。呼び出し側が 0 にしてよい)

// 命令 (docs/loader-protocol.md の 5.1)
#define JL_CMD_INFO     0x00u
#define JL_CMD_READ     0x01u
#define JL_CMD_CRC      0x02u
#define JL_CMD_MAP      0x03u        // 書いてよいセクタの表 (16 バイト、ローダの版 4)
#define JL_CMD_ERASE    0x10u
#define JL_CMD_PROG     0x11u
#define JL_CMD_RESET    0x20u        // 応答のあとソフトウェアのリセット (ローダの版 2。版 3 で方法の 1 バイトを足した)

// RESET の方法 (ローダの版 3)
#define JL_RESET_P33    0u           // P33 の P3_PR_PWR。ISP に入り直せる。キーを送らないと app は認識しない
#define JL_RESET_PWR    1u           // PWR_CON の bit4。app は普段どおり起動する。ISP には入り直せない

// ローダが返す結果 (0 から 11。5.2)
#define JL_ST_OK        0
#define JL_ST_SYNC      1
#define JL_ST_MAGIC     2
#define JL_ST_LEN       3
#define JL_ST_CRC       4
#define JL_ST_CMD       5
#define JL_ST_GUARD     6
#define JL_ST_PROT      7
#define JL_ST_WEL       8
#define JL_ST_TIMEOUT   9
#define JL_ST_VERIFY    10
#define JL_ST_ARG       11

// ドングル側で起きた誤り (負の値)
#define JL_E_NOT_READY  (-1)        // 命令を送る前に D- が HIGH (準備完了) にならない
#define JL_E_NO_BUSY    (-2)        // 送り終えても D- が LOW にならない (詰め物を送っても)
#define JL_E_NO_RESP    (-3)        // 応答の準備完了 (D- = HIGH) が来ない
#define JL_E_RESP_MAGIC (-4)        // 応答の目印が違う
#define JL_E_RESP_CRC   (-5)        // 応答の CRC が違う
#define JL_E_RESP_LEN   (-6)        // 応答のデータが受け取る場所より長い
#define JL_E_RESP_END   (-7)        // 応答のあと D- が LOW にならない

// CRC-16/CCITT-FALSE (多項式 0x1021、初期値 0xFFFF)。crc に続けて計算する (最初は 0xFFFF を渡す)
uint16_t jl_crc16(uint16_t crc, const uint8_t *p, uint32_t n);

// 既定の値を jl_cfg に入れる
void jl_init(void);

// D- が HIGH (命令の準備完了) になるまで待つ。ms を過ぎたら 0
int jl_wait_ready(uint32_t ms);

// 応答で誤ったあと、遅い立ち下がりを足してローダを命令の準備完了に戻す。足した数を返す。戻らなければ -1
int jl_resync(uint32_t max_falls);

// 1 つの命令を送り、応答を受け取る。戻り値はローダの結果 (0 以上) か JL_E_xxx (負)。
// resp に応答のデータ (resp_max バイトまで)、*resp_len にその長さを入れる。
// busy_ms: 命令の実行を待つ上限 (消去や CRC は長い)
int jl_command(uint8_t cmd, uint32_t adr, const uint8_t *data, uint16_t len,
               uint8_t *resp, uint16_t resp_max, uint16_t *resp_len, uint32_t busy_ms);

// よく使う命令
int jl_info(uint8_t info[16]);
int jl_map(uint8_t map[16]);                                        // 版 4。バイト j のビット b がセクタ 8 x j + b
int jl_read(uint32_t adr, uint8_t *buf, uint16_t n);                // n は 1-256
int jl_flash_crc(uint32_t adr, uint32_t n, uint16_t *crc);          // ローダが Flash の CRC を求める
int jl_erase(uint32_t adr, uint16_t *polls);                        // 4KB のセクタ
int jl_prog(uint32_t adr, const uint8_t page[256], uint16_t *polls, uint16_t *mismatch);
// ローダにソフトウェアのリセットをさせる (版 3。kind は JL_RESET_P33 か JL_RESET_PWR)。OK のあと約 1.2ms でリセットされる。
// 続けて ISP に入り直すなら JL_RESET_P33 にし、戻ったらすぐに ISP のキーを送り始める
// (リセットの直後の短い間しか受け付けないらしい)。app を普段どおり起動させるなら JL_RESET_PWR
int jl_reset(uint8_t kind);

// 結果の名前 (ログ用)
const char *jl_status_name(int st);

#endif
