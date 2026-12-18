/* DLS-474: 高さを予測する部分の入力に足す、端末の辞書の文の情報（記号ごとの列）。
 *
 * 列は 5 つ（並びは固定）。値はモーラごとに決め、そのモーラの記号（子音から母音まで）に同じ値を置く。0 = 情報なし
 * （モーラに入らない記号、辞書の語のモーラの数と ids のモーラの数が合わない文）。
 *   wb     1 語の頭のモーラ / 2 それ以外
 *   pos    品詞（素性文字列の 2・3 列目を `,` でつないだ文字列）の番号
 *   cform  活用形（7 列目）の番号
 *   chain  結合の規則（12 列目）の番号
 *   acc    辞書の型（11 列目の `/` の前。0 = 平板）に対する位置: 1 平板 / 2 核より前 / 3 核 / 4 核より後
 * 文字列の番号は声の重みと一緒に配る語彙で決める（2 から。語彙に無い文字列は 1）。
 *
 * 参照は scripts/accent_pred.py の dev_moras・build_feats（端末の列）。モーラの数は読み（9 列目）のかなから数える
 * （小さいかな ァィゥェォャュョヮ は数えない。ッ・ー は数える）。
 * 語は辞書の素性文字列 `表層,品詞 6 列,原形,読み,発音,アクセント,結合`（12 列に足りない語はモーラ 0）。 */
#ifndef NONKI_PRED_FEATS_H
#define NONKI_PRED_FEATS_H

#include <stddef.h>
#include <stdint.h>

#define NONKI_PF_NCOL 5
enum { NONKI_PF_WB = 0, NONKI_PF_POS, NONKI_PF_CFORM, NONKI_PF_CHAIN, NONKI_PF_ACC };
#define NONKI_PF_NSTR 3                       /* 文字列の列（pos・cform・chain）の数 */

/* 文字列の列の語彙。s[i] は NUL で区切った文字列を番号 2 から順に並べたバイト列（nb[i] バイト）。
 * i = 0 pos / 1 cform / 2 chain。s[i] が NULL の列は全部の文字列が 1（語彙に無い）になる。 */
typedef struct {
    const char *s[NONKI_PF_NSTR];
    size_t nb[NONKI_PF_NSTR];
} nonki_pf_vocab;

typedef struct {
    uint16_t n_mora;                          /* 読みのモーラの数 */
    int16_t k;                                /* 辞書の型（0 = 平板・不明） */
    uint8_t col[NONKI_PF_NSTR];               /* pos・cform・chain の番号 */
} nonki_pf_word;

/* 文字列 [p, p + n) の番号（2 から）。語彙に無ければ 1。 */
int nonki_pf_lookup(const char *tab, size_t nb, const char *p, size_t n);

/* 辞書の素性文字列 1 語ぶんを読む。 */
void nonki_pf_parse(const nonki_pf_vocab *v, const char *feat, nonki_pf_word *w);

/* 語の並びを ids の記号の並びに広げる -> out[n_ids * NONKI_PF_NCOL]（行 = 記号）。
 * scratch はモーラ表の置き場（4 B 境界、NONKI_MORA_CAP(n_ids) * 4 B あれば足りる。呼び出しの後は要らない）。
 * 戻り値: 1 = 付いた / 0 = 語のモーラの数の合計が ids のモーラの数と合わない（out は全部 0）/ 負 = ids が読めない・scratch が足りない。 */
int nonki_pf_expand(const nonki_pf_word *w, int nw, const int32_t *ids, int n_ids, void *scratch, size_t scratch_n, uint8_t *out);

/* DLS-642: 語ごとの拍の高低の符号（ユーザー辞書の節 pitch）を ids の記号の並びに広げる -> out[n_ids]（csrc/mora_f0.h の NONKI_PITCH_*）。
 * wm[i] = 語 i の拍の数（呼び出し側がラベルを作るときと同じ数え方で数える。DLS-646: 発音を Open JTalk の jpcommon_mora_list の最長一致で
 * 数えると ニィ = 2 拍になり ids と合う。文の情報の列の読みの数え方〔小さいかなを数えない〕とは別）。
 * 語 i の符号は pool[ps[i] .. ps[i] + pn[i])（pn[i] = 0 は高低なし = 0）。拍の数の合計が ids のモーラの数と合うときだけ付ける。
 * 戻り値: 1 = 付いた / 0 = 合計が合わない（out は全部 0）/ 負 = ids が読めない・scratch が足りない。 */
int nonki_pitch_expand(const uint16_t *wm, int nw, const uint16_t *ps, const uint8_t *pn, const uint8_t *pool,
                       const int32_t *ids, int n_ids, void *scratch, size_t scratch_n, uint8_t *out);

#endif
