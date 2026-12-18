/* DLS-474: 端末の辞書の素性から、高さを予測する部分の入力に足す列を作る（pred_feats.h）。 */
#include <string.h>
#include "pred_feats.h"
#include "mora_f0.h"

int nonki_pf_lookup(const char *tab, size_t nb, const char *p, size_t n) {
    if (!tab) return 1;
    int id = 2;
    for (size_t o = 0; o < nb; ++id) {
        const char *z = (const char *)memchr(tab + o, 0, nb - o);
        const size_t len = z ? (size_t)(z - (tab + o)) : nb - o;
        if (len == n && memcmp(tab + o, p, n) == 0) return id;
        o += len + 1;
    }
    return 1;
}

/* 素性文字列の col 列目（0 始まり）の範囲。無ければ 0 を返す。 */
static int pf_col(const char *feat, int col, const char **p, size_t *n) {
    const char *s = feat;
    for (int c = 0; c < col; ++c) {
        s = strchr(s, ',');
        if (!s) return 0;
        ++s;
    }
    const char *e = strchr(s, ',');
    *p = s;
    *n = e ? (size_t)(e - s) : strlen(s);
    return 1;
}

/* 読みのモーラの数。ひらがなはカタカナに読み替え、ァ(U+30A1)〜ヺ(U+30FA) と ー(U+30FC) だけを数え、小さいかなは数えない。 */
static int pf_count_moras(const char *p, size_t n) {
    int m = 0;
    for (size_t i = 0; i < n;) {
        const unsigned char c = (unsigned char)p[i];
        const int len = c < 0x80 ? 1 : (c >> 5) == 0x6 ? 2 : (c >> 4) == 0xE ? 3 : (c >> 3) == 0x1E ? 4 : 1;
        if (len == 3 && i + 2 < n) {
            uint32_t cp = ((uint32_t)(c & 0x0F) << 12) | ((uint32_t)((unsigned char)p[i + 1] & 0x3F) << 6)
                        | (uint32_t)((unsigned char)p[i + 2] & 0x3F);
            if (cp >= 0x3041u && cp <= 0x3096u) cp += 0x60u;
            if ((cp >= 0x30A1u && cp <= 0x30FAu) || cp == 0x30FCu) {
                const int small = cp == 0x30A1u || cp == 0x30A3u || cp == 0x30A5u || cp == 0x30A7u || cp == 0x30A9u
                               || cp == 0x30E3u || cp == 0x30E5u || cp == 0x30E7u || cp == 0x30EEu;
                if (!small) ++m;
            }
        }
        i += (size_t)len;
    }
    return m;
}

void nonki_pf_parse(const nonki_pf_vocab *v, const char *feat, nonki_pf_word *w) {
    const char *p, *q;
    size_t n, nq;
    memset(w, 0, sizeof *w);
    if (!pf_col(feat, 11, &p, &n)) return;            /* 12 列に足りない語はモーラ 0 */
    if (pf_col(feat, 8, &p, &n)) {
        const int m = pf_count_moras(p, n);
        w->n_mora = (uint16_t)(m > 65535 ? 65535 : m);
    }
    if (pf_col(feat, 10, &p, &n)) {                   /* `/` の前が数字だけなら型、そうでなければ 0 */
        const char *sl = memchr(p, '/', n);
        const size_t nd = sl ? (size_t)(sl - p) : n;
        long k = 0;
        int ok = nd > 0;
        for (size_t i = 0; i < nd && ok; ++i) {
            if (p[i] < '0' || p[i] > '9') ok = 0;
            else if (k < 30000) k = k * 10 + (p[i] - '0');
        }
        w->k = (int16_t)(ok ? k : 0);
    }
    if (pf_col(feat, 1, &p, &n) && pf_col(feat, 2, &q, &nq))      /* 2・3 列目は隣り合うので、`,` ごと 1 本の文字列として引く */
        w->col[0] = (uint8_t)nonki_pf_lookup(v ? v->s[0] : NULL, v ? v->nb[0] : 0, p, (size_t)(q - p) + nq);
    if (pf_col(feat, 6, &p, &n))
        w->col[1] = (uint8_t)nonki_pf_lookup(v ? v->s[1] : NULL, v ? v->nb[1] : 0, p, n);
    if (pf_col(feat, 11, &p, &n))
        w->col[2] = (uint8_t)nonki_pf_lookup(v ? v->s[2] : NULL, v ? v->nb[2] : 0, p, n);
}

/* 語の並びと ids のモーラ表を突き合わせる（nonki_pf_expand と nonki_pitch_expand で共通）。
 * モーラの数を返す（語のモーラの数の合計と合わなければ 0 ではなく -3、ids が読めない・scratch が足りなければ -1）。 */
static int pf_moras(const nonki_pf_word *w, int nw, const int32_t *ids, int n_ids, void *scratch, size_t scratch_n, nonki_mora **mo_out) {
    nonki_mora *mo = (nonki_mora *)scratch;
    const size_t cap = scratch_n / sizeof(nonki_mora);
    const int M = nonki_build_moras(ids, n_ids, mo, cap > 32767u ? 32767 : (int)cap, NULL);
    if (M < 0) return -1;
    long total = 0;
    for (int i = 0; i < nw; ++i) total += w[i].n_mora;
    if (total != M) return -3;
    *mo_out = mo;
    return M;
}

int nonki_pitch_expand(const uint16_t *wm, int nw, const uint16_t *ps, const uint8_t *pn, const uint8_t *pool,
                       const int32_t *ids, int n_ids, void *scratch, size_t scratch_n, uint8_t *out) {
    memset(out, 0, (size_t)n_ids);
    nonki_mora *mo = (nonki_mora *)scratch;
    const size_t cap = scratch_n / sizeof(nonki_mora);
    const int M = nonki_build_moras(ids, n_ids, mo, cap > 32767u ? 32767 : (int)cap, NULL);
    if (M < 0) return -1;
    long total = 0;
    for (int i = 0; i < nw; ++i) total += wm[i];
    if (total != M) return 0;
    int wi = 0, j = 0;
    for (int m = 0; m < M; ++m) {
        while (j >= wm[wi]) { ++wi; j = 0; }            /* 合計が M なので wi は nw を越えない */
        const uint8_t c = (pn[wi] && j < pn[wi]) ? pool[ps[wi] + j] : 0;
        for (int t = mo[m].a; t <= mo[m].b; ++t) out[t] = c;
        ++j;
    }
    return 1;
}

int nonki_pf_expand(const nonki_pf_word *w, int nw, const int32_t *ids, int n_ids, void *scratch, size_t scratch_n, uint8_t *out) {
    memset(out, 0, (size_t)n_ids * NONKI_PF_NCOL);
    nonki_mora *mo = NULL;
    const int M = pf_moras(w, nw, ids, n_ids, scratch, scratch_n, &mo);
    if (M == -3) return 0;
    if (M < 0) return -1;
    int wi = 0, j = 0;
    for (int m = 0; m < M; ++m) {
        while (j >= w[wi].n_mora) { ++wi; j = 0; }      /* total == M なので wi は nw を越えない */
        const nonki_pf_word *x = &w[wi];
        const int k = x->k;
        const uint8_t acc = (uint8_t)(k <= 0 ? 1 : j + 1 < k ? 2 : j + 1 == k ? 3 : 4);
        for (int t = mo[m].a; t <= mo[m].b; ++t) {
            uint8_t *o = out + (size_t)t * NONKI_PF_NCOL;
            o[NONKI_PF_WB] = (uint8_t)(j == 0 ? 1 : 2);
            o[NONKI_PF_POS] = x->col[0];
            o[NONKI_PF_CFORM] = x->col[1];
            o[NONKI_PF_CHAIN] = x->col[2];
            o[NONKI_PF_ACC] = acc;
        }
        ++j;
    }
    return 1;
}
