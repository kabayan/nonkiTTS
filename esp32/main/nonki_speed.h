/* nonki_speed.h — 話す速さ（`@speed <数>` 行）の解釈。DLS-217。
 *
 * 速さ v は duration の長さスケールにだけ効かせる: s_v = 基準 s_v / v。
 * 合成後の伸縮も再生レートの変更もしない。v = 1.0 のとき s_v は基準 s_v そのもの
 * （float の x / 1.0f は厳密なので PCM は従来と bit 一致する）。
 * ヘッダ単独でホストの単体テスト（csrc/speed_test.c）から使える。 */
#ifndef NONKI_SPEED_H
#define NONKI_SPEED_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define NONKI_SPEED_MIN 0.8
#define NONKI_SPEED_MAX 1.2

enum { NONKI_SPEED_NOT_CMD = 0, NONKI_SPEED_OK = 1, NONKI_SPEED_BAD = -1 };

/* line[0..n) が `@speed` で始まるか。始まらなければ NOT_CMD（通常の発話）。
 * 始まるなら値を解釈し、0.8〜1.2 の数なら *out に入れて OK、そうでなければ BAD（*out は変えない）。 */
static inline int speedcmd_parse_line(const char *line, size_t n, float *out) {
    static const char key[] = "@speed";
    const size_t kl = sizeof(key) - 1;
    if (n < kl || memcmp(line, key, kl) != 0) return NONKI_SPEED_NOT_CMD;
    if (n > kl && line[kl] != ' ' && line[kl] != '\t') return NONKI_SPEED_NOT_CMD;  /* `@speedy` などは通常の入力 */
    char buf[24];
    size_t i = kl, k = 0;
    while (i < n && (line[i] == ' ' || line[i] == '\t')) i++;
    while (i < n && k < sizeof(buf) - 1) buf[k++] = line[i++];
    while (k > 0 && (buf[k - 1] == ' ' || buf[k - 1] == '\t' || buf[k - 1] == '\r')) k--;
    buf[k] = '\0';
    if (i < n || k == 0) return NONKI_SPEED_BAD;   /* 長すぎる / 値なし */
    char *end = NULL;
    double v = strtod(buf, &end);
    if (end == buf || *end != '\0') return NONKI_SPEED_BAD;
    if (!(v >= NONKI_SPEED_MIN && v <= NONKI_SPEED_MAX)) return NONKI_SPEED_BAD;  /* NaN もここで落ちる */
    *out = (float)v;
    return NONKI_SPEED_OK;
}

static inline float speedcmd_to_sv(float base_sv, float speed) { return base_sv / speed; }

#endif
