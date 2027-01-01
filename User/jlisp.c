// jlisp.c - VB6816D (BR25) の Flash のローダと話すドングル側の手順 (2026/12/25)
//
// 仕様は docs/loader-protocol.md。マイコンに依存する部分は jlisp.h の HAL だけ。
// 時間は jl_hal_now() の値で数える (一周してよい。差を符号なしで計算する)。
#include "jlisp.h"

jl_cfg_t jl_cfg;
uint32_t jl_sym_bad;
uint32_t jl_tm[4];
uint32_t jl_lowx[JL_HIST_N];
uint32_t jl_late[JL_HIST_N];
uint32_t jl_nsym;

// 遅れ d (jl_hal_now の数) を分布の段に数える
static void hist_add(uint32_t *h, uint32_t d) {
    uint32_t us = d / jl_hal_tpu;
    int k = 0;

    while (us != 0 && k < JL_HIST_N - 1) {
        us >>= 1;
        k++;
    }
    h[k]++;
}

#define H2T_MAGIC 0x5AA5u
#define T2H_MAGIC 0xA55Au
#define PAD_MAX   2400u             // 送り終えても準備中にならないとき、詰め物の「短」を送る上限 (最長のフレームより多い)

void jl_init(void) {
    jl_cfg.ts_us = 4;
    jl_cfg.tl_us = 12;
    jl_cfg.th_us = 10;
    jl_cfg.clk_hz = 100000;
    jl_cfg.ready_delay_us = 100;
    jl_cfg.sym_tol_us = 0;
}

uint16_t jl_crc16(uint16_t crc, const uint8_t *p, uint32_t n) {
    uint32_t c = crc;
    uint32_t i;

    while (n-- > 0) {
        c ^= (uint32_t)*p++ << 8;
        for (i = 0; i < 8; i++) c = (c & 0x8000u) ? ((c << 1) ^ 0x1021u) : (c << 1);
        c &= 0xFFFFu;
    }
    return (uint16_t)c;
}

// t から us だけ待つ (予定時刻を返す。ずれを積み上げない)。
// 予定より 1us を超えて遅れていたら (OS に止められたなど)、いまの時刻を返して、そこから数え直す。
// 遅れを取り戻そうとすると短いパルスが続けて出て、ローダが立ち下がりを取りこぼす (2026/12/29、Raspberry Pi で
// 応答の CRC が合わなかった)。ドングルでは遅れが 1us を超えることはほぼ無いので、動作は変わらない
static uint32_t wait_from(uint32_t t, uint32_t us) {
    uint32_t n;

    t += us * jl_hal_tpu;
    while ((int32_t)((n = jl_hal_now()) - t) < 0) {
    }
    hist_add(jl_late, n - t);
    if (n - t > jl_hal_tpu) t = n;
    return t;
}

// D+ を変えた直後に呼ぶ。変えたのが予定の時刻 t より 1us を超えて遅れていたら (待ちが終わってからピンを変えるまでの間に
// OS に止められた)、いまの時刻を返し、次の待ちをそこから数える。予定から数えると次の HIGH や LOW が短くなり、
// ローダが立ち下がりを取りこぼす (2026/12/30、Raspberry Pi で LOW 15.7us のあとの HIGH 0.33us をオシロで見た)。
// ドングルでは遅れが 1us を超えることはほぼ無いので、動作は変わらない
static uint32_t edge_from(uint32_t t) {
    uint32_t n = jl_hal_now();

    if ((int32_t)(n - t) > (int32_t)jl_hal_tpu) return n;
    return t;
}

static int wait_dm(int level, uint32_t ms) {
    uint32_t t0 = jl_hal_now();
    uint32_t lim = ms * 1000u * jl_hal_tpu;

    while (jl_hal_dm() != level) {
        if (jl_hal_now() - t0 >= lim) return 0;
    }
    return 1;
}

int jl_wait_ready(uint32_t ms) {
    return wait_dm(1, ms);
}

// 応答の受け取りで誤ったあと (ローダが立ち下がりを取りこぼすと、応答の途中で次の立ち下がりを待ち続ける)、
// 命令の準備完了まで戻す。ローダは D+ が動かない間に自分で D- を変える場面が 2 つしかない:
//   (a) 応答の終わり: LOW を約 200us 保ってから HIGH (命令の準備完了)
//   (b) 命令を受けたあと: LOW を 2ms 以上保ってから HIGH (応答の準備完了)
// そこで遅い立ち下がり (LOW 20us、HIGH 20us) を 1 つずつ足し、足すたびに D- を見る。
// LOW のあと立ち下がり無しで 1ms 以内に HIGH になれば (a) とみなして終わる。1ms を過ぎたら (データの 0 か (b))
// 次の立ち下がりを足す ((b) のあとは応答のビットとして読まれ、やがて (a) になる)。
// 戻り値: 足した立ち下がりの数。max_falls を足しても戻らなければ -1
int jl_resync(uint32_t max_falls) {
    uint32_t k;
    uint32_t t;

    jl_hal_dp_rel();
    for (k = 0; k <= max_falls; k++) {
        if (!jl_hal_dm()) {
            if (wait_dm(1, 1)) return (int)k;   // (a) 命令の準備完了
        }
        if (k == max_falls) break;
        t = jl_hal_now();
        jl_hal_dp_low();
        t = edge_from(t);
        t = wait_from(t, 20);
        jl_hal_dp_rel();
        t = edge_from(t);
        (void)wait_from(t, 20);
    }
    return -1;
}

// ---- 命令のフレーム ----

// 記号を 1 つ送る (LOW の長さ low_us、続けて HIGH を th_us)。
// 送る前に D- を見て、LOW (ローダが受けるのをやめた) なら送らずに 0 を返す。
// 下げるのが遅れたら、下げた時刻から LOW を数える (edge_from。LOW が短くならない。前の HIGH が延びるだけで害は無い)。
// sym_tol_us が 0 でなければ、LOW の終わりの遅れ (下げた時刻 + low_us から放した直後まで) を測り、許容を超えたら
// ローダが記号を取り違えたおそれがあるので jl_sym_bad を増やす (LOW の間に OS に止められると「短」が「長」に延びる)
static int send_sym(uint32_t low_us) {
    uint32_t t;
    uint32_t t0;
    uint32_t te;
    uint32_t tol = jl_cfg.sym_tol_us * jl_hal_tpu;

    if (!jl_hal_dm()) return 0;
    t0 = jl_hal_now();
    jl_hal_dp_low();
    t0 = edge_from(t0);
    t = wait_from(t0, low_us);
    jl_hal_dp_rel();
    te = jl_hal_now();
    jl_nsym++;
    hist_add(jl_lowx, te - (t0 + low_us * jl_hal_tpu));
    // 終わりの遅れは、本来の終わりの時刻 (t0 + low_us) から数える (wait_from が数え直した t ではなく)
    if (tol && te - (t0 + low_us * jl_hal_tpu) > tol) jl_sym_bad++;
    if ((int32_t)(te - t) > (int32_t)jl_hal_tpu) t = te;    // 放すのが遅れたら、放した時刻から HIGH を数える
    (void)wait_from(t, jl_cfg.th_us);
    return 1;
}

// n ビット (32 以下) を MSB から送る。途中でローダがやめたら 0
static int send_bits(uint32_t v, int n) {
    while (n-- > 0) {
        if (!send_sym((v >> n) & 1u ? jl_cfg.tl_us : jl_cfg.ts_us)) return 0;
    }
    return 1;
}

// フレームを送る。最後まで送れたら 1、途中でローダがやめたら 0
static int send_frame(uint8_t cmd, uint32_t adr, const uint8_t *data, uint16_t len) {
    uint8_t h[6];
    uint16_t crc;
    uint16_t i;

    h[0] = cmd;
    h[1] = (uint8_t)(adr >> 16);
    h[2] = (uint8_t)(adr >> 8);
    h[3] = (uint8_t)adr;
    h[4] = (uint8_t)(len >> 8);
    h[5] = (uint8_t)len;
    crc = jl_crc16(0xFFFFu, h, 6);
    crc = jl_crc16(crc, data, len);

    if (!send_sym(jl_cfg.ts_us) || !send_sym(jl_cfg.tl_us)) return 0;   // 物差し
    if (!send_bits(H2T_MAGIC, 16)) return 0;
    for (i = 0; i < 6; i++) {
        if (!send_bits(h[i], 8)) return 0;
    }
    for (i = 0; i < len; i++) {
        if (!send_bits(data[i], 8)) return 0;
    }
    return send_bits(crc, 16);
}

// ---- 応答 ----

// n ビット (32 以下) を MSB から受け取る。D+ は HIGH から始まり、HIGH で終わる
static uint32_t recv_bits(uint32_t *t, uint32_t half_us, int n) {
    uint32_t v = 0;

    while (n-- > 0) {
        jl_hal_dp_low();            // 立ち下がり: ローダが次のビットを出す
        *t = edge_from(*t);
        *t = wait_from(*t, half_us);
        jl_hal_dp_rel();
        *t = edge_from(*t);
        *t = wait_from(*t, half_us);
        v = (v << 1) | (jl_hal_dm() ? 1u : 0u);    // 次に下げる直前に読む
    }
    return v;
}

// 半周期 (us、小数は切り上げ)。200kHz なら 3us (実際は約 167kHz)
static uint32_t half_period_us(void) {
    uint32_t h = (1000000u + jl_cfg.clk_hz * 2u - 1u) / (jl_cfg.clk_hz * 2u);
    return h == 0 ? 1 : h;
}

int jl_command(uint8_t cmd, uint32_t adr, const uint8_t *data, uint16_t len,
               uint8_t *resp, uint16_t resp_max, uint16_t *resp_len, uint32_t busy_ms) {
    uint32_t t;
    uint32_t half = half_period_us();
    uint32_t magic;
    uint32_t st;
    uint32_t n;
    uint32_t i;
    uint32_t crc_rx;
    uint16_t crc;
    uint8_t b;
    int ok_len = 1;

    uint32_t tm = jl_hal_now();
    uint32_t tn;

    *resp_len = 0;
    if (!wait_dm(1, 100)) return JL_E_NOT_READY;
    tn = jl_hal_now();
    jl_tm[0] += tn - tm;
    tm = tn;
    if (send_frame(cmd, adr, data, len)) {
        // 送り終えた。ローダはフレームの CRC を確かめてから準備中 (D- = LOW) にする
        // (262 バイトをビットごとに計算するので 1ms 以上かかると推定。余裕を見て 20ms 待つ)
        if (!wait_dm(0, 20)) {
            // 記号を取りこぼして、ローダがまだ受けている。準備中になるまで「短」を送る
            for (i = 0; i < PAD_MAX && send_sym(jl_cfg.ts_us); i++) {
            }
            if (!wait_dm(0, 20)) return JL_E_NO_BUSY;
        }
    }
    tn = jl_hal_now();
    jl_tm[1] += tn - tm;
    tm = tn;
    // ここでは D- = LOW (準備中、2ms 以上続く)。応答の準備完了を待つ
    if (!wait_dm(1, busy_ms + 10)) return JL_E_NO_RESP;
    tn = jl_hal_now();
    jl_tm[2] += tn - tm;
    tm = tn;
    t = wait_from(jl_hal_now(), jl_cfg.ready_delay_us);

    magic = recv_bits(&t, half, 16);
    st = recv_bits(&t, half, 8);
    n = recv_bits(&t, half, 16);
    b = (uint8_t)st;
    crc = jl_crc16(0xFFFFu, &b, 1);
    b = (uint8_t)(n >> 8);
    crc = jl_crc16(crc, &b, 1);
    b = (uint8_t)n;
    crc = jl_crc16(crc, &b, 1);
    for (i = 0; i < n; i++) {
        b = (uint8_t)recv_bits(&t, half, 8);
        crc = jl_crc16(crc, &b, 1);
        if (i < resp_max) resp[i] = b; else ok_len = 0;
    }
    crc_rx = recv_bits(&t, half, 16);
    jl_hal_dp_low();                // もう 1 回下げる: ローダは D- = LOW にする
    t = edge_from(t);
    t = wait_from(t, half);
    i = jl_hal_dm();
    jl_hal_dp_rel();
    t = edge_from(t);
    (void)wait_from(t, half);
    jl_tm[3] += jl_hal_now() - tm;

    if (magic != T2H_MAGIC) return JL_E_RESP_MAGIC;
    if (crc_rx != crc) return JL_E_RESP_CRC;
    if (!ok_len) return JL_E_RESP_LEN;
    if (i != 0) return JL_E_RESP_END;
    *resp_len = (uint16_t)n;
    return (int)st;
}

// ---- よく使う命令 ----

int jl_info(uint8_t info[16]) {
    uint16_t n;
    int r = jl_command(JL_CMD_INFO, 0, 0, 0, info, 16, &n, 50);

    if (r == JL_ST_OK && n != 16) return JL_E_RESP_LEN;
    return r;
}

int jl_map(uint8_t map[16]) {
    uint16_t n;
    int r = jl_command(JL_CMD_MAP, 0, 0, 0, map, 16, &n, 50);

    if (r == JL_ST_OK && n != 16) return JL_E_RESP_LEN;
    return r;
}

int jl_read(uint32_t adr, uint8_t *buf, uint16_t n) {
    uint8_t d[2];
    uint16_t got;
    int r;

    d[0] = (uint8_t)(n >> 8);
    d[1] = (uint8_t)n;
    r = jl_command(JL_CMD_READ, adr, d, 2, buf, n, &got, 50);
    if (r == JL_ST_OK && got != n) return JL_E_RESP_LEN;
    return r;
}

int jl_flash_crc(uint32_t adr, uint32_t n, uint16_t *crc) {
    uint8_t d[3];
    uint8_t r2[2];
    uint16_t got;
    int r;

    d[0] = (uint8_t)(n >> 16);
    d[1] = (uint8_t)(n >> 8);
    d[2] = (uint8_t)n;
    // ローダはビットごとに CRC を計算するので遅い (4KB で数十 ms と推定)。512KB でも足りるよう長めに待つ
    r = jl_command(JL_CMD_CRC, adr, d, 3, r2, 2, &got, 20 + n / 32u);
    if (r == JL_ST_OK) {
        if (got != 2) return JL_E_RESP_LEN;
        *crc = (uint16_t)((r2[0] << 8) | r2[1]);
    }
    return r;
}

int jl_erase(uint32_t adr, uint16_t *polls) {
    uint8_t r2[2];
    uint16_t got;
    int r = jl_command(JL_CMD_ERASE, adr, 0, 0, r2, 2, &got, 1000);

    *polls = got == 2 ? (uint16_t)((r2[0] << 8) | r2[1]) : 0;
    return r;
}

int jl_prog(uint32_t adr, const uint8_t page[256], uint16_t *polls, uint16_t *mismatch) {
    uint8_t r4[4];
    uint16_t got;
    int r = jl_command(JL_CMD_PROG, adr, page, 256, r4, 4, &got, 200);

    *polls = got == 4 ? (uint16_t)((r4[0] << 8) | r4[1]) : 0;
    *mismatch = got == 4 ? (uint16_t)((r4[2] << 8) | r4[3]) : 0;
    return r;
}

int jl_reset(uint8_t kind) {
    uint16_t got;

    // データは方法の 1 バイト (ローダの版 3)。ローダは応答を返し終えてから約 1.2ms 後にリセットする。
    // ISP に入り直すなら (kind = JL_RESET_P33)、呼び出し側はすぐに ISP のキーを送り始める
    return jl_command(JL_CMD_RESET, 0, &kind, 1, 0, 0, &got, 50);
}

const char *jl_status_name(int st) {
    static const char *const names[] = {
        "OK", "SYNC", "MAGIC", "LEN", "CRC", "CMD", "GUARD", "PROT", "WEL", "TIMEOUT", "VERIFY", "ARG",
    };
    static const char *const enames[] = {
        "E_NOT_READY", "E_NO_BUSY", "E_NO_RESP", "E_RESP_MAGIC", "E_RESP_CRC", "E_RESP_LEN", "E_RESP_END",
    };

    if (st >= 0 && st < (int)(sizeof names / sizeof names[0])) return names[st];
    if (st < 0 && -st <= (int)(sizeof enames / sizeof enames[0])) return enames[-st - 1];
    return "?";
}
