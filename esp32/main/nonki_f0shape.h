/* nonki_f0shape.h — 声の高さの整形（V4）の係数 k を実行中に変える `@f0` 行の解釈。
 *
 * 整形そのものは C コアの `nonki_stream_set_f0shape`（csrc/nonkitts_stream.h）。ここは
 * 「シリアルの行 → (声の番号, k)」の解釈だけで、ヘッダ単独でホストの単体テスト（csrc/f0shape_test.c）から使える。
 *
 * 書式（行頭。`@speed` と同じ作法: `@f0X` のように直後が空白でも行末でもなければ通常の入力）:
 *   @f0                 今の設定を全部の声について出す
 *   @f0 <声> <k>        声 <声>（1 = 1 本目 / 2 = 2 本目）の k を変えて NVS に保存する。k は 0.5〜3.0、1.0 = 無効
 *   @f0 <k>             声が 1 つのビルドだけ: 声 1 の k を変える
 *   @f0 <声> default    声 <声> の k をビルド時の値に戻す（NVS の保存を消す）
 * 声の番号: 2 声ファームの 1 本目 = NONKI_MODEL_BLOB（female2）/ 2 本目 = NONKI_MODEL_BLOB2（man2）。 */
#ifndef NONKI_F0SHAPE_H
#define NONKI_F0SHAPE_H

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define NONKI_F0CMD_K_MIN 0.5
#define NONKI_F0CMD_K_MAX 3.0

enum { NONKI_F0CMD_NOT_CMD = 0, NONKI_F0CMD_SHOW = 1, NONKI_F0CMD_SET = 2, NONKI_F0CMD_DEFAULT = 3, NONKI_F0CMD_BAD = -1 };

/* line[0..n) が `@f0` で始まるか。始まらなければ NOT_CMD。始まるなら解釈する:
 *   SHOW … 引数なし
 *   SET … *slot（0 始まり）と *k に入れる
 *   DEFAULT … *slot に入れる
 *   BAD … それ以外（声の番号が範囲外 / k が数でない・範囲外 / 余計な語）。*slot / *k は変えない
 * nslots は声の数（1 または 2）。 */
static inline int f0cmd_parse_line(const char *line, size_t n, int nslots, int *slot, double *k) {
    static const char key[] = "@f0";
    const size_t kl = sizeof(key) - 1;
    if (n < kl || memcmp(line, key, kl) != 0) return NONKI_F0CMD_NOT_CMD;
    if (n > kl && line[kl] != ' ' && line[kl] != '\t' && line[kl] != '\r') return NONKI_F0CMD_NOT_CMD;   /* `@f0x` は通常の入力 */
    char buf[48];
    size_t i = kl, m = 0;
    while (i < n && m < sizeof(buf) - 1) buf[m++] = line[i++];
    if (i < n) return NONKI_F0CMD_BAD;                                                                   /* 長すぎる */
    while (m > 0 && (buf[m - 1] == ' ' || buf[m - 1] == '\t' || buf[m - 1] == '\r' || buf[m - 1] == '\n')) m--;
    buf[m] = '\0';
    /* 語に割る（空白・タブ区切り。最大 3 語まで見て、4 語目があれば BAD） */
    char *tok[4]; int nt = 0;
    for (char *p = buf; *p;) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (nt == 4) return NONKI_F0CMD_BAD;
        tok[nt++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
    if (nt == 0) return NONKI_F0CMD_SHOW;
    if (nt > 2) return NONKI_F0CMD_BAD;
    int sl = 0;
    const char *kt = NULL;
    if (nt == 1) {
        if (nslots != 1) return NONKI_F0CMD_BAD;          /* 声が 2 つあるときは声の番号が要る */
        kt = tok[0];
        if (strcmp(kt, "default") == 0) { *slot = 0; return NONKI_F0CMD_DEFAULT; }
    } else {
        char *end = NULL;
        const long v = strtol(tok[0], &end, 10);
        if (end == tok[0] || *end != '\0' || v < 1 || v > nslots) return NONKI_F0CMD_BAD;
        sl = (int)v - 1;
        kt = tok[1];
        if (strcmp(kt, "default") == 0) { *slot = sl; return NONKI_F0CMD_DEFAULT; }
    }
    char *end = NULL;
    const double v = strtod(kt, &end);
    if (end == kt || *end != '\0') return NONKI_F0CMD_BAD;
    if (!(v >= NONKI_F0CMD_K_MIN && v <= NONKI_F0CMD_K_MAX)) return NONKI_F0CMD_BAD;   /* NaN もここで落ちる */
    *slot = sl; *k = v;
    return NONKI_F0CMD_SET;
}

#endif
