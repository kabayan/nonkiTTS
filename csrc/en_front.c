/* 英語の前処理。仕様は scripts/v5/en_front.py の docstring（DLS-517）。詳細は en_front.h。 */
#include "en_front.h"

#include <math.h>
#include <string.h>

/* ARPA の基本音素（強勢の数字なし）。en_dict.bin の符号はこの並びで、母音は 0/1/2 の 3 つずつ。 */
#define N_ARPA 39
static const char *const kArpa[N_ARPA] = {
    "AA","AE","AH","AO","AW","AY","B","CH","D","DH","EH","ER","EY","F","G","HH","IH","IY","JH","K",
    "L","M","N","NG","OW","OY","P","R","S","SH","T","TH","UH","UW","V","W","Y","Z","ZH" };
/* 基本音素 → 生徒の index（src/nonkitts/vocab.py の EN_ARPA と同じ） */
static const uint8_t kArpaId[N_ARPA] = {
    67, 68, 69, 70, 71, 72, 37, 63, 33, 60, 73, 74, 75, 58, 28, 46, 76, 77, 64, 25,
    65, 51, 49, 22, 78, 79, 35, 66, 41, 61, 31, 59, 80, 81, 48, 55, 56, 43, 62 };
static int is_vowel_base(int a) { return kArpaId[a] >= 67; }

/* g2p_en の音素の表（scripts/v5/en_front.py の PHONEMES と同じ） */
#define N_PHON 74
static const char *const kPhon[N_PHON] = {
    "<pad>","<unk>","<s>","</s>",
    "AA0","AA1","AA2","AE0","AE1","AE2","AH0","AH1","AH2","AO0","AO1","AO2","AW0","AW1","AW2","AY0","AY1","AY2",
    "B","CH","D","DH","EH0","EH1","EH2","ER0","ER1","ER2","EY0","EY1","EY2","F","G","HH","IH0","IH1","IH2",
    "IY0","IY1","IY2","JH","K","L","M","N","NG","OW0","OW1","OW2","OY0","OY1","OY2","P","R","S","SH","T","TH",
    "UH0","UH1","UH2","UW","UW0","UW1","UW2","V","W","Y","Z","ZH" };

const char *en_g2p_phoneme_name(int idx) { return (idx >= 0 && idx < N_PHON) ? kPhon[idx] : "?"; }

/* 名前 "AH1" / "B" / "UW" → 基本音素と強勢（子音と強勢なしの母音は -1） */
static int split_name(const char *nm, int *stress) {
    size_t L = strlen(nm);
    *stress = -1;
    if (L && nm[L - 1] >= '0' && nm[L - 1] <= '2') { *stress = nm[L - 1] - '0'; L--; }
    for (int a = 0; a < N_ARPA; a++)
        if (strlen(kArpa[a]) == L && memcmp(kArpa[a], nm, L) == 0) return a;
    return -1;
}

int en_symbol_ids(const char *s, size_t n, int32_t out[2]) {
    char nm[8];
    if (!s || n == 0 || n >= sizeof nm) return 0;
    memcpy(nm, s, n); nm[n] = '\0';
    int st, a = split_name(nm, &st);
    if (a < 0) return 0;
    if (is_vowel_base(a) != (st >= 0)) return 0;          /* 母音は数字が要る・子音には付けない */
    int k = 0;
    if (st == 1) out[k++] = EN_FRONT_STRESS1;
    else if (st == 2) out[k++] = EN_FRONT_STRESS2;
    out[k++] = kArpaId[a];
    return k;
}

const char *en_id_symbol(int32_t id) {
    for (int a = 0; a < N_ARPA; a++) if (kArpaId[a] == id) return kArpa[a];
    return NULL;
}

/* 辞書の符号（1 始まり）→ 基本音素・強勢。表は初回に作る */
static int8_t code_base[128], code_stress[128];
static int8_t phon_base[N_PHON], phon_stress[N_PHON];
static int tables_ready = 0;
static void make_tables(void) {
    if (tables_ready) return;
    int c = 1;
    for (int a = 0; a < N_ARPA; a++) {
        if (is_vowel_base(a)) { for (int s = 0; s < 3; s++) { code_base[c] = (int8_t)a; code_stress[c] = (int8_t)s; c++; } }
        else { code_base[c] = (int8_t)a; code_stress[c] = -1; c++; }
    }
    for (int i = 0; i < N_PHON; i++) {
        int st; int a = i < 4 ? -1 : split_name(kPhon[i], &st);
        phon_base[i] = (int8_t)a; phon_stress[i] = (int8_t)(a < 0 ? -1 : st);
    }
    tables_ready = 1;
}

/* ------------------------------------------------------------------ 辞書 */

static uint32_t rd32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | p[1] << 8); }

int en_dict_open(en_dict_t *d, const uint8_t *blob, size_t n) {
    make_tables();
    if (!d || !blob || n < 20 || memcmp(blob, "END1", 4) != 0 || rd16(blob + 4) != 1) return EN_FRONT_ERR_BLOB;
    d->blob = blob; d->n = n;
    d->block = rd16(blob + 6); d->n_words = rd32(blob + 8); d->n_blocks = rd32(blob + 12);
    d->index = blob + 20;
    size_t wb = 20 + (size_t)8 * d->n_blocks;
    if (d->block == 0 || d->n_blocks == 0 || d->n_words == 0 || wb > n
        || d->n_blocks != (d->n_words + d->block - 1u) / d->block) return EN_FRONT_ERR_BLOB;
    d->wbase = blob + wb;
    /* 語の部分の長さは書いていないので、最後の区画を読み切った先が発音の部分の先頭。最後の区画を数えて求める。
     * 区画の位置と各語の記録は読む前に blob の範囲に収まるかを確かめる（壊れた blob で範囲の外を読まない） */
    size_t off = wb + rd32(d->index + 8 * (d->n_blocks - 1));
    uint32_t last = d->n_words - (d->n_blocks - 1) * d->block;
    for (uint32_t i = 0; i < last; i++) {
        if (off + 2 > n || off + 2 + blob[off + 1] > n) return EN_FRONT_ERR_BLOB;
        off += 2u + blob[off + 1];
    }
    d->pbase = blob + off;
    for (uint32_t i = 0; i < d->n_blocks; i++)
        if (wb + rd32(d->index + 8 * i) >= off || off + rd32(d->index + 8 * i + 4) >= n) return EN_FRONT_ERR_BLOB;
    return EN_FRONT_OK;
}

static int keycmp(const uint8_t *a, size_t an, const uint8_t *b, size_t bn) {
    size_t m = an < bn ? an : bn;
    int c = memcmp(a, b, m);
    if (c) return c;
    return an < bn ? -1 : (an > bn ? 1 : 0);
}

int en_dict_lookup(const en_dict_t *d, const char *w, size_t wn, uint8_t *codes, int cap) {
    const uint8_t *key = (const uint8_t *)w;
    uint32_t lo = 0, hi = d->n_blocks;
    while (lo < hi) {
        uint32_t mid = (lo + hi) / 2;
        const uint8_t *fw = d->wbase + rd32(d->index + 8 * mid);
        if (keycmp(fw + 2, fw[1], key, wn) <= 0) lo = mid + 1; else hi = mid;
    }
    if (lo == 0) return -1;
    uint32_t bi = lo - 1;
    const uint8_t *wp = d->wbase + rd32(d->index + 8 * bi), *pp = d->pbase + rd32(d->index + 8 * bi + 4);
    uint8_t prev[256]; size_t pn = 0;
    uint32_t cnt = d->n_words - bi * d->block; if (cnt > d->block) cnt = d->block;
    for (uint32_t i = 0; i < cnt; i++) {
        uint8_t k = wp[0], m = wp[1];
        memcpy(prev + k, wp + 2, m); pn = (size_t)k + m; wp += 2 + m;
        uint8_t np = *pp++;
        int hit = keycmp(prev, pn, key, wn) == 0;
        for (uint8_t j = 0; j < np; j++) {
            uint8_t L = *pp++;
            if (hit && j == 0) {
                if (L > cap) return -1;
                memcpy(codes, pp, L);
                return L;
            }
            pp += L;
        }
        if (hit) return -1;
    }
    return -1;
}

/* ------------------------------------------------------------------ G2P */

int en_g2p_open(en_g2p_t *g, const uint8_t *blob, size_t n) {
    make_tables();
    if (!g || !blob || n < 16 || memcmp(blob, "EG2P", 4) != 0 || rd16(blob + 4) != 1 || ((uintptr_t)blob & 3u)) return EN_FRONT_ERR_BLOB;
    g->hid = rd16(blob + 6); g->n_graph = rd16(blob + 8); g->n_phon = rd16(blob + 10);
    if (g->n_graph != 29 || g->n_phon != N_PHON) return EN_FRONT_ERR_BLOB;
    int H = g->hid;
    const int rows[12] = { g->n_graph, 3*H, 3*H, 3*H, 3*H, g->n_phon, 3*H, 3*H, 3*H, 3*H, g->n_phon, g->n_phon };
    const int two_d[12] = { 1, 1, 1, 0, 0, 1, 1, 1, 0, 0, 1, 0 };
    size_t off = 16;
    for (int k = 0; k < 12; k++) {
        g->q[k] = NULL; g->s[k] = NULL; g->b[k] = NULL;
        if (two_d[k]) {
            g->q[k] = (const int8_t *)(blob + off); off += (size_t)rows[k] * H; off += (4 - off % 4) % 4;
            g->s[k] = (const float *)(const void *)(blob + off); off += 4u * (size_t)rows[k];
        } else {
            g->b[k] = (const float *)(const void *)(blob + off); off += 4u * (size_t)rows[k];
        }
        if (off > n) return EN_FRONT_ERR_BLOB;
    }
    return off == n ? EN_FRONT_OK : EN_FRONT_ERR_BLOB;
}

#define G2P_HMAX 256
/* G2P の作業領域（gi・gh・h・x・lg。8,488 B）。
 * EN_FRONT_WORK_EXTERN を定義したビルドでは .bss に置かず、呼び手が en_front_set_work で渡す（端末が PSRAM に取り、
 * 内部 SRAM の静的領域を減らすため）。渡す前の en_g2p_predict は 0 を返す（辞書に無い語は読まない）。
 * 定義しないビルド（ホストの道具・このリポジトリの端末）は静的な配列のまま。 */
#ifdef EN_FRONT_WORK_EXTERN
static float *s_work;
void en_front_set_work(float *work) { s_work = work; }
#define W_GI (s_work)
#define W_GH (s_work + 3 * G2P_HMAX)
#define W_H  (s_work + 6 * G2P_HMAX)
#define W_X  (s_work + 7 * G2P_HMAX)
#define W_LG (s_work + 8 * G2P_HMAX)
#else
static float s_gi[3 * G2P_HMAX], s_gh[3 * G2P_HMAX], s_h[G2P_HMAX], s_x[G2P_HMAX], s_lg[N_PHON];
#define W_GI s_gi
#define W_GH s_gh
#define W_H  s_h
#define W_X  s_x
#define W_LG s_lg
#endif
_Static_assert(EN_FRONT_WORK_FLOATS >= 8 * G2P_HMAX + N_PHON, "EN_FRONT_WORK_FLOATS が作業領域より小さい");
static void mv(const en_g2p_t *g, int k, const float *x, float *out) {
    int H = g->hid, R = (k == 10) ? g->n_phon : 3 * H;
    const int8_t *q = g->q[k];
    for (int i = 0; i < R; i++) {
        float acc = 0.f;
        const int8_t *r = q + (size_t)i * H;
        for (int j = 0; j < H; j++) acc += (float)r[j] * x[j];
        out[i] = acc * g->s[k][i];
    }
}
static void emb(const en_g2p_t *g, int k, int i, float *x) {
    const int8_t *r = g->q[k] + (size_t)i * g->hid;
    for (int j = 0; j < g->hid; j++) x[j] = (float)r[j] * g->s[k][i];
}
static float sigm(float v) { return 1.f / (1.f + expf(-v)); }
static void gru(const en_g2p_t *g, int base, const float *x, float *h) {
    float *gi = W_GI, *gh = W_GH;
    int H = g->hid;
    mv(g, base + 1, x, gi); mv(g, base + 2, h, gh);
    const float *bi = g->b[base + 3], *bh = g->b[base + 4];
    for (int j = 0; j < H; j++) {
        float r = sigm(gi[j] + bi[j] + gh[j] + bh[j]);
        float u = sigm(gi[H + j] + bi[H + j] + gh[H + j] + bh[H + j]);
        float nn = tanhf(gi[2 * H + j] + bi[2 * H + j] + r * (gh[2 * H + j] + bh[2 * H + j]));
        h[j] = (1.f - u) * nn + u * h[j];
    }
}

int en_g2p_predict(const en_g2p_t *g, const char *w, size_t wn, uint8_t *ph, int cap) {
    float *h = W_H, *x = W_X, *lg = W_LG;
#ifdef EN_FRONT_WORK_EXTERN
    if (!s_work) return 0;
#endif
    if (g->hid > G2P_HMAX) return 0;
    memset(h, 0, sizeof(float) * (size_t)g->hid);
    for (size_t i = 0; i <= wn; i++) {
        int gi = 2;
        if (i < wn) { char c = w[i]; gi = (c >= 'a' && c <= 'z') ? 3 + (c - 'a') : 1; }
        emb(g, 0, gi, x); gru(g, 0, x, h);
    }
    emb(g, 5, 2, x);
    int n = 0;
    for (int t = 0; t < EN_FRONT_G2P_MAX; t++) {
        gru(g, 5, x, h);
        mv(g, 10, h, lg);
        int best = 0; float bv = lg[0] + g->b[11][0];
        for (int i = 1; i < g->n_phon; i++) { float v = lg[i] + g->b[11][i]; if (v > bv) { bv = v; best = i; } }
        if (best == 3) break;
        if (best > 3 && n < cap) ph[n++] = (uint8_t)best;
        emb(g, 5, best, x);
    }
    return n;
}

/* ------------------------------------------------------------------ 本文 → ids */

typedef struct { int32_t *ids; int32_t cap, n; int over; } out_t;
static void put_raw(out_t *o, int32_t v) { if (o->n < o->cap) o->ids[o->n++] = v; else o->over = 1; }
/* トークンを 1 つ出し、PAD 以外なら後ろに PAD を挟む（csrc/g2p.h の「intersperse PAD」と同じ規約） */
static void put(out_t *o, int32_t v) { put_raw(o, v); if (v != 0) put_raw(o, 0); }
static void put_phone(out_t *o, int base, int stress) {
    if (is_vowel_base(base)) {
        if (stress == 1) put(o, EN_FRONT_STRESS1);
        else if (stress == 2) put(o, EN_FRONT_STRESS2);
    }
    put(o, kArpaId[base]);
}

static int is_punct(char c) { return c == ',' || c == ';' || c == ':' || c == '.' || c == '!' || c == '?'; }
static int is_alpha(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z'); }
static int is_digit(char c) { return c >= '0' && c <= '9'; }

/* 語を 1 つ出す状態（語の境目・約物の保留・文末の ?・G2P で読んだ語の数） */
typedef struct {
    out_t o; const en_dict_t *d; const en_g2p_t *g;
    int have_word, pend, q, ng;
} emit_t;

/* 語（小文字、wn は EN_FRONT_MAX_WORD まで）を 1 つ出す: 直前が語なら | か（約物を挟んだなら）_、辞書か G2P の音素 */
static void emit_word(emit_t *e, const char *w, size_t wn) {
    if (e->have_word) put(&e->o, e->pend ? 0 : EN_FRONT_WB);
    e->pend = 0; e->q = 0; e->have_word = 1;
    uint8_t codes[64];
    int L = en_dict_lookup(e->d, w, wn, codes, (int)sizeof codes);
    if (L >= 0) {
        for (int k = 0; k < L; k++) put_phone(&e->o, code_base[codes[k]], code_stress[codes[k]]);
    } else {
        uint8_t ph[EN_FRONT_G2P_MAX];
        int m = en_g2p_predict(e->g, w, wn, ph, EN_FRONT_G2P_MAX);
        for (int k = 0; k < m; k++) put_phone(&e->o, phon_base[ph[k]], phon_stress[ph[k]]);
        e->ng++;
    }
}
static void emit_str(emit_t *e, const char *w) { emit_word(e, w, strlen(w)); }

/* ------------------------------------------------------------------ 数字の読み（DLS-598、規則 6） */

static const char *const kOnes[20] = {
    "zero", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine",
    "ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};
static const char *const kTens[10] = {"", "", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};

static void emit_below_1000(emit_t *e, unsigned v) {   /* 1〜999 */
    if (v >= 100) { emit_str(e, kOnes[v / 100]); emit_str(e, "hundred"); v %= 100; }
    if (v >= 20) { emit_str(e, kTens[v / 10]); v %= 10; if (v) emit_str(e, kOnes[v]); }
    else if (v) emit_str(e, kOnes[v]);
}
static void emit_cardinal(emit_t *e, unsigned long long v) {   /* 0〜999,999,999,999 */
    static const char *const scale[4] = {"billion", "million", "thousand", ""};
    static const unsigned long long div[4] = {1000000000ULL, 1000000ULL, 1000ULL, 1ULL};
    if (v == 0) { emit_str(e, "zero"); return; }
    for (int k = 0; k < 4; k++) {
        unsigned part = (unsigned)(v / div[k]); v %= div[k];
        if (!part) continue;
        emit_below_1000(e, part);
        if (scale[k][0]) emit_str(e, scale[k]);
    }
}
static void emit_digits(emit_t *e, const char *s, size_t n) {   /* 1 桁ずつ（, は飛ばす） */
    for (size_t k = 0; k < n; k++) if (is_digit(s[k])) emit_str(e, kOnes[s[k] - '0']);
}

/* text[i] から数を読み、読んだ語を出して、次の位置を返す。数でなければ i を返す */
static size_t emit_number(emit_t *e, const char *t, size_t n, size_t i) {
    size_t j = i;
    int neg = 0;
    if (t[j] == '-') {
        if (j + 1 >= n || !is_digit(t[j + 1]) || (j > 0 && (is_alpha(t[j - 1]) || is_digit(t[j - 1]) || t[j - 1] == '\''))) return i;
        neg = 1; j++;
    }
    if (j >= n || !is_digit(t[j])) return i;
    size_t a = j;
    while (j < n && is_digit(t[j])) j++;
    size_t run = j - a;
    /* 時刻 h:mm（負でなく、時は 0〜24、分は 00〜59、分の後に数字が続かない） */
    if (!neg && run <= 2 && j + 2 < n && t[j] == ':' && is_digit(t[j + 1]) && is_digit(t[j + 2])
        && !(j + 3 < n && is_digit(t[j + 3]))) {
        unsigned h = (unsigned)(t[a] - '0'); if (run == 2) h = h * 10 + (unsigned)(t[a + 1] - '0');
        unsigned m = (unsigned)(t[j + 1] - '0') * 10 + (unsigned)(t[j + 2] - '0');
        if (h <= 24 && m <= 59) {
            emit_cardinal(e, h);
            if (m == 0) emit_str(e, "o'clock");
            else if (m < 10) { emit_str(e, "oh"); emit_str(e, kOnes[m]); }
            else emit_cardinal(e, m);
            return j + 3;
        }
    }
    /* 3 桁ごとの , （1〜3 桁の後に ,ddd が 1 回以上続き、最後の組の後に数字が続かない） */
    size_t end = j;
    if (run <= 3) {
        size_t k = j;
        while (k + 3 < n && t[k] == ',' && is_digit(t[k + 1]) && is_digit(t[k + 2]) && is_digit(t[k + 3])
               && !(k + 4 < n && is_digit(t[k + 4]))) k += 4;
        end = k;
    }
    if (neg) emit_str(e, "minus");
    size_t nd = 0; for (size_t k = a; k < end; k++) nd += is_digit(t[k]);
    if ((nd > 1 && t[a] == '0') || nd > 12) emit_digits(e, t + a, end - a);
    else {
        unsigned long long v = 0;
        for (size_t k = a; k < end; k++) if (is_digit(t[k])) v = v * 10 + (unsigned)(t[k] - '0');
        emit_cardinal(e, v);
    }
    j = end;
    if (j + 1 < n && t[j] == '.' && is_digit(t[j + 1])) {   /* 小数 */
        emit_str(e, "point");
        j++;
        size_t f = j; while (j < n && is_digit(t[j])) j++;
        emit_digits(e, t + f, j - f);
    }
    if (j < n && t[j] == '%') { emit_str(e, "percent"); j++; }
    return j;
}

en_front_status en_text_to_ids(const en_dict_t *d, const en_g2p_t *g, const char *text, size_t n,
                               int32_t *ids, int32_t cap, int32_t *n_ids, int *n_g2p_words) {
    if (!d || !g || !text || !ids || !n_ids) return EN_FRONT_ERR_ARG;
    emit_t e = { { ids, cap, 0, 0 }, d, g, 0, 0, 0, 0 };
    put(&e.o, 1); /* ^ PAD */
    size_t i = 0;
    while (i <= n) {
        if (i < n) {
            size_t k = emit_number(&e, text, n, i);
            if (k != i) { i = k; continue; }
        }
        char c = i < n ? text[i] : ' ';
        int wc = is_alpha(c) || c == '\'';
        if (!wc) {
            if (is_punct(c)) { e.pend = 1; if (c == '?') e.q = 1; }
            i++; continue;
        }
        size_t a = i;
        while (i < n && (is_alpha(text[i]) || text[i] == '\'')) i++;
        size_t b = i;
        while (a < b && text[a] == '\'') a++;
        while (b > a && text[b - 1] == '\'') b--;
        if (a == b) continue;
        char wbuf[EN_FRONT_MAX_WORD + 1]; size_t wn = b - a; if (wn > EN_FRONT_MAX_WORD) wn = EN_FRONT_MAX_WORD;
        for (size_t k = 0; k < wn; k++) { char ch = text[a + k]; wbuf[k] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch; }
        emit_word(&e, wbuf, wn);
    }
    if (e.q) put(&e.o, 3);   /* ? PAD */
    put_raw(&e.o, 2);        /* $ */
    *n_ids = e.o.n;
    if (n_g2p_words) *n_g2p_words = e.ng;
    return e.o.over ? EN_FRONT_ERR_OVERFLOW : EN_FRONT_OK;
}
