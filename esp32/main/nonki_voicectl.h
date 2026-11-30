/* nonki_voicectl.h — 話す速さと声の高さの切り替え（`###<話速><高さ>` 行）の解釈。DLS-393。
 *
 * 行頭の `###XY`:
 *   X（話速）  F = 速い x1.2 / N = 標準 x1.0 / S = 遅い x0.8   → s_v = 基準 s_v / 速さ（nonki_speed.h の speedcmd_to_sv と同じ換算）
 *   Y（高さ）  H = +3 半音 / N = 0 / L = −3 半音              → 予測した F0 に一律で足す（csrc/mora_f0.h の nonki_mora_f0_set_shift）
 * 大文字だけ（小文字は不正）。`###XY` の後ろに文が続けば、その設定にしてから続きの文を喋る（`###FH今日は` のように空白なしで続けてもよい。空白・タブがあれば読み飛ばす）。
 * 後ろが空（空白だけも含む）なら設定だけ。設定は再起動まで保持する（呼び出し側の変数）。
 *
 * ⚠️ `#` は句境界の記号でもある。行頭が `###` で始まる行は、この解釈が先に取る（句境界を 3 つ頭に置く入力は無い）。
 * ヘッダ単独でホストの単体テスト（csrc/voicectl_test.c）から使える。 */
#ifndef NONKI_VOICECTL_H
#define NONKI_VOICECTL_H

#include <stddef.h>

#define NONKI_VOICECTL_SPEED_F 1.2f
#define NONKI_VOICECTL_SPEED_N 1.0f
#define NONKI_VOICECTL_SPEED_S 0.8f
#define NONKI_VOICECTL_SEMI_H  3.0f
#define NONKI_VOICECTL_SEMI_N  0.0f
#define NONKI_VOICECTL_SEMI_L  (-3.0f)

enum { NONKI_VOICECTL_NOT_CMD = 0, NONKI_VOICECTL_OK = 1, NONKI_VOICECTL_BAD = -1 };

/* line[0..n) が `###` で始まるか。始まらなければ NOT_CMD（通常の発話）。
 * 始まって `###XY`（X ∈ {F,N,S}, Y ∈ {H,N,L}）なら *speed と *semi を設定して OK。
 * *rest / *rest_n に続きの文（先頭の空白・タブを除く。無ければ長さ 0）を返す。
 * それ以外（文字が足りない・X か Y が不正）は BAD（*speed *semi *rest は変えない）。 */
static inline int voicecmd_parse_line(const char *line, size_t n, float *speed, float *semi,
                                      const char **rest, size_t *rest_n) {
    if (n < 3 || line[0] != '#' || line[1] != '#' || line[2] != '#') return NONKI_VOICECTL_NOT_CMD;
    if (n < 5) return NONKI_VOICECTL_BAD;
    float sp, se;
    switch (line[3]) {
    case 'F': sp = NONKI_VOICECTL_SPEED_F; break;
    case 'N': sp = NONKI_VOICECTL_SPEED_N; break;
    case 'S': sp = NONKI_VOICECTL_SPEED_S; break;
    default: return NONKI_VOICECTL_BAD;
    }
    switch (line[4]) {
    case 'H': se = NONKI_VOICECTL_SEMI_H; break;
    case 'N': se = NONKI_VOICECTL_SEMI_N; break;
    case 'L': se = NONKI_VOICECTL_SEMI_L; break;
    default: return NONKI_VOICECTL_BAD;
    }
    size_t i = 5;
    while (i < n && (line[i] == ' ' || line[i] == '\t' || line[i] == '\r')) i++;
    *speed = sp; *semi = se;
    *rest = line + i; *rest_n = n - i;
    return NONKI_VOICECTL_OK;
}

#endif
