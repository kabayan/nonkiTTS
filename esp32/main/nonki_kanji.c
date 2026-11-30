#include "nonki_kanji.h"

#include <stdio.h>
#include <string.h>

#include "accent.h"
#include "njd_rules.h"
#include "label_ids.h"
#include "dan_table.h"
#include "openjtalk/njd.h"
#include "openjtalk/jpcommon.h"
#include "openjtalk/mecab2njd.h"

/* --- 英字の語のあいだの空白（DLS-421）-----------------------------------------------------------
 * 空白は形態素解析で「記号,空白」の 1 語になり、読点と同じ間（ポーズ）になる。英文の語の区切り
 * （Hello World）で毎回間が空くので、**英字で終わる語と英字で始まる語に挟まれた空白だけ**を NJD に渡さない。
 * 空白を落とすと 2 語が 1 つのアクセント句につながりうるので、英字の語どうしの継ぎ目はアクセント句を切る
 * （ハロー｜ワールド。間は無い）。 */
static uint32_t kj_u8_cp(const unsigned char *p, int *len) {
    if (p[0] < 0x80) { *len = 1; return p[0]; }
    if ((p[0] & 0xE0) == 0xC0 && p[1]) { *len = 2; return ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); }
    if ((p[0] & 0xF0) == 0xE0 && p[1] && p[2]) {
        *len = 3; return ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F);
    }
    *len = 1; return 0;
}
static int kj_latin(uint32_t cp) {
    return (cp >= 'A' && cp <= 'Z') || (cp >= 'a' && cp <= 'z') || (cp >= 0xFF21 && cp <= 0xFF3A) || (cp >= 0xFF41 && cp <= 0xFF5A);
}
static int kj_first_latin(const char *s) {
    int l; return s && s[0] && kj_latin(kj_u8_cp((const unsigned char *)s, &l));
}
static int kj_last_latin(const char *s) {
    uint32_t last = 0; int l;
    for (const unsigned char *p = (const unsigned char *)s; p && *p; p += l) last = kj_u8_cp(p, &l);
    return kj_latin(last);
}
static int kj_is_space(const char *s) { return strcmp(s, "\xE3\x80\x80") == 0 || strcmp(s, " ") == 0; }
#include "openjtalk/text2mecab.h"
#include "openjtalk/njd2jpcommon.h"
#include "openjtalk/njd_set_pronunciation.h"
#include "openjtalk/njd_set_digit.h"
#include "openjtalk/njd_set_accent_phrase.h"
#include "openjtalk/njd_set_accent_type.h"
#include "openjtalk/njd_set_unvoiced_vowel.h"
#include "openjtalk/njd_set_long_vowel.h"

/* ⚠️ **.bss には置けない。** 静的に持つと DRAM が 419 KB 溢れ、
 *    heap から取ろうとしても**空きが 20,964 B しか無い**（どちらも QEMU で実測）。
 *    ⚠️ PSRAM は使えない — **QEMU が octal PSRAM を持っていない**。
 *
 * **固定長の配列は全部、合成用 arena から切り出す。**
 * G2P と合成は同時に走らないので競合しない。.bss に残るのは `s_feat` の
 * ポインタ表 384 B だけ（2026-09-03 に 14,464 B を arena へ移した = T10(a)）。
 *
 * 寸法（KJ_MAX_TOK / KJ_FEAT_MAX / KJ_VITERBI_N）は nonki_kanji.h の NONKI_KANJI_* にある
 * （雛形が arena に収まることをコンパイル時に検査するため。T4） */
#define KJ_MAX_TOK    NONKI_KANJI_MAX_TOK
#define KJ_MAX_LABEL  NONKI_KANJI_MAX_LABEL
#define KJ_KEY_MAX    NONKI_KANJI_KEY_MAX
#define KJ_FEAT_MAX   NONKI_KANJI_FEAT_MAX
#define KJ_FEAT_TOK   NONKI_KANJI_FEAT_TOK   /* ⚠️ 96 ではなく 44。nonki_kanji.h の導出を読むこと */
#define KJ_VITERBI_N  NONKI_KANJI_VITERBI_N

/* M-98: 入力トークンの上限が Open JTalk の一時ヒープの予算に収まっているか。
 * ⚠️ **ここで止めないと、PSRAM の無い板で内部 DRAM を食い潰す。**
 *    `-DNONKI_KANJI_MAX_INPUT_TOK=` を上げるなら
 *    `-DNONKI_KANJI_OJ_BUDGET_BYTES=` も上げ、**その板で低水位を測り直すこと**。 */
_Static_assert(NONKI_KANJI_OJ_MAX_BYTES <= NONKI_KANJI_OJ_BUDGET_BYTES,
               "NONKI_KANJI_MAX_INPUT_TOK が OJ ヒープの予算を超えている");

/* エラー文言に上限の数字をそのまま出す（人が手で書き写すと必ずずれる）。 */
#define STR_(x) #x
#define STR(x)  STR_(x)

/* .bss に残すのはポインタ表 1 本だけ（96 × sizeof(char*) = 384 B）。
 * ⚠️ **s_key / s_tok / s_lab と K-7 のトークン表は 2026-09-03 に arena へ移した**（T10(a)）。
 *    当時は合計 14,464 B（K-7 の表が 640 本）だったが、**いまは 8,320 B**
 *    （表を 256 本に落とした = M-140。s_key 1,024 + s_tok 1,152 + s_lab 2,048 + 表 4,096）。
 *    M5 の内部 DRAM は 341,760 B しか無く、当時は arena 204 KB + M5Unified + M5GFX で埋まっていた
 *    （いまは arena 136 KB / 静的 DIRAM 211,535 B = [M-147](../../docs/measurements.md#m-147) の実機実測）。 */
static char *s_feat[KJ_FEAT_TOK];

/* arena から切り出す */
static char *s_feat_flat;
static accent_node_t *s_k4;
static char *s_key;
static jdict_token_t *s_tok;
static const char **s_lab;

/* 16 バイト境界に切り上げる（PIE の SOC_SIMD_PREFERRED_DATA_ALIGNMENT と同じ）。
 * ⚠️ **ヘッダの NONKI_KANJI_A16 と同じ式**（マクロ側は静的検査に使う。両方を保つのは
 *    check_esp32_template.sh §10 がコンパイル時定数を要求するため）。 */
#define KJ_ALIGN16(x) NONKI_KANJI_A16(x)
#define KJ_K7_SCRATCH NONKI_KANJI_K7_SCRATCH

/* arena の先頭に並べる分（Viterbi を除く）。**layout() と 1 行ずつ対応させること。** */
static size_t kj_prefix_bytes(void) {
    size_t n = 0;
    n  = KJ_ALIGN16((size_t)KJ_FEAT_TOK * KJ_FEAT_MAX);
    n += KJ_ALIGN16(sizeof(accent_node_t) * KJ_MAX_TOK);
    n += KJ_ALIGN16((size_t)KJ_KEY_MAX);
    n += KJ_ALIGN16(sizeof(jdict_token_t) * KJ_MAX_TOK);
    n += KJ_ALIGN16(sizeof(const char *) * KJ_MAX_LABEL);
    n += KJ_ALIGN16(KJ_K7_SCRATCH);
    return n;
}

/* ⚠️ **ヘッダの NONKI_KANJI_WORKBYTES と同じ値**でなければならない（`make -C csrc k7` の G25c が突き合わせる）。
 *    ずれると main.c の静的検査（typedef）が守る境界と実際の要求が食い違う。 */
size_t nonki_kanji_workbytes(void) { return kj_prefix_bytes() + KJ_VITERBI_N; }

size_t nonki_kanji_vitbytes(size_t arena_n) {
    size_t pre = kj_prefix_bytes();
    return (arena_n > pre) ? (arena_n - pre) : 0u;
}

static nonki_kanji_hwm_t s_hwm;
const nonki_kanji_hwm_t *nonki_kanji_hwm(void) { return &s_hwm; }

/* 高水位を更新する（測定用。M-141）。⚠️ **1 発話 1 回だけ呼ぶ。** */
static void hwm_update(int nt, int nf, int nk, int nl) {
    if (nt > s_hwm.nt) s_hwm.nt = nt;
    if (nf > s_hwm.nf) s_hwm.nf = nf;
    if (nk > s_hwm.nk) s_hwm.nk = nk;
    if (nl > s_hwm.nl) s_hwm.nl = nl;
    for (int i = 0; i < nk; ++i) {
        int v;
        v = (int)strlen(s_k4[i].pos);   if (v > s_hwm.pos)   s_hwm.pos   = v;
        v = (int)strlen(s_k4[i].ctype); if (v > s_hwm.ctype) s_hwm.ctype = v;
        v = (int)strlen(s_k4[i].cform); if (v > s_hwm.cform) s_hwm.cform = v;
        v = (int)strlen(s_k4[i].orig);  if (v > s_hwm.orig)  s_hwm.orig  = v;
        v = (int)strlen(s_k4[i].pron);  if (v > s_hwm.pron)  s_hwm.pron  = v;
        v = (int)strlen(s_k4[i].read);  if (v > s_hwm.read)  s_hwm.read  = v;
    }
    ++s_hwm.n_utt;
}

int nonki_kanji_init(void) { return 1; }   /* 確保はしない。arena を借りる */

/* arena の先頭に固定長の配列を並べ、残りを Viterbi に回す。
 * ⚠️ **毎回やり直す。** 合成が arena を上書きするので、ポインタを
 *    起動時に 1 回だけ作ると次の発話で壊れたところを指す。
 * ⚠️ **arena は 16 バイト境界で渡される前提**（main.c の g_arena）。
 *    先頭がずれていると全部の切り出しが 16 バイト境界を外す。 */
static void *layout(void *arena, size_t arena_n, size_t *vit_n) {
    unsigned char *p = (unsigned char *)arena;
    if (arena_n < nonki_kanji_workbytes()) { *vit_n = 0; return NULL; }
    s_feat_flat = (char *)p;       p += KJ_ALIGN16((size_t)KJ_FEAT_TOK * KJ_FEAT_MAX);
    s_k4 = (accent_node_t *)(void *)p; p += KJ_ALIGN16(sizeof(accent_node_t) * KJ_MAX_TOK);
    s_key = (char *)p;             p += KJ_ALIGN16((size_t)KJ_KEY_MAX);
    s_tok = (jdict_token_t *)(void *)p;
                                   p += KJ_ALIGN16(sizeof(jdict_token_t) * KJ_MAX_TOK);
    s_lab = (const char **)(void *)p;
                                   p += KJ_ALIGN16(sizeof(const char *) * KJ_MAX_LABEL);
    /* K-7 のトークン表（`static char tok[640][16]` だったもの）。 */
#if defined(LABEL_IDS_EXTERNAL_SCRATCH) && LABEL_IDS_EXTERNAL_SCRATCH
    label_ids_set_scratch(p, LABEL_IDS_SCRATCH_BYTES);
#endif
                                   p += KJ_ALIGN16(KJ_K7_SCRATCH);
    for (int i = 0; i < KJ_FEAT_TOK; i++) s_feat[i] = s_feat_flat + (size_t)i * KJ_FEAT_MAX;
    *vit_n = arena_n - (size_t)(p - (unsigned char *)arena);
    return p;
}

const char *nonki_kanji_strerror(nonki_kanji_status s) {
    switch (s) {
    case NONKI_KANJI_OK:            return "OK";
    case NONKI_KANJI_ERR_KEY:       return "辞書の鍵に符号化できない";
    case NONKI_KANJI_ERR_ANALYZE:   return "経路が張れない";
    case NONKI_KANJI_ERR_FEATURE:   return "素性を復元できない";
    case NONKI_KANJI_ERR_IDS:       return "ids を作れない";
    case NONKI_KANJI_ERR_TOO_LONG:  return "長すぎる（形態素 " STR(NONKI_KANJI_MAX_INPUT_TOK)
                                          " 個まで。短く区切ること）";
    }
    return "不明なエラー";
}

nonki_kanji_status nonki_kanji_to_ids(const jdict_t *d,
                                    const char *text, size_t nbytes,
                                    void *arena, size_t arena_n,
                                    int32_t *ids, int32_t ids_cap,
                                    int32_t *n_ids, int *n_tokens) {
    return nonki_kanji_to_ids_ex(d, NULL, text, nbytes, arena, arena_n,
                                ids, ids_cap, n_ids, n_tokens);
}

unsigned nonki_kanji_opts_for_vocab(int vocab) {
    return (vocab > 57) ? (NONKI_KANJI_OPT_KEEP_FY | NONKI_KANJI_OPT_KATA_R4) : 0u;
}

/* --- NONKI_KANJI_OPT_KATA_R4（DLS-347）---------------------------------------------------
 * 辞書が 2 個以上のノードに切ったカタカナ語は、OpenJTalk のアクセント規則が**ノードごとに核を置く**ので、
 * 1 語の中に [ ] が何個も立つ（「タカアシガニ」= タカ / アシ / ガニ）。Irodori の音声は 1 語を 1 つの山で読むので、
 * 語を 1 つのアクセント句にして**尾高**（最後のモーラの直後に下降）に書き直す。
 *
 * 書き換えは NJD の後（njd_set_long_vowel と、上の accent_apply の書き戻しの後）で、ノードの
 * chain_flag と acc だけを触る（Open JTalk の取り込み版には触れない = k4b_vendor.py --check が保たれる）。
 *   先頭ノード: chain_flag は**そのまま**。0（句頭）なら acc = 語のモーラ数（尾高）。1（前の語に連なる）なら何もしない。
 *   2 番目以降: chain_flag = 1（先頭のアクセント句に連ねる。語の中に [ が立たない）、acc = 0。
 * 対象は「表層がカタカナだけ（ァ-ヴヵヶー）のノードの連続」で、
 *   ・ノード数が 2 以上 または フィラー（未知語の読みが当たるものを含む）1 ノード、かつ
 *   ・モーラ数の合計が 2 以上。
 * 1 つの辞書語として引けたカタカナ語（1 ノード・フィラーでない）と 1 モーラの語は変えない。 */
static int kj_is_kata_char(const unsigned char *s) {
    if (s[0] != 0xE3) return 0;
    if (s[1] == 0x82) return s[2] >= 0xA1 && s[2] <= 0xBF;            /* U+30A1..U+30BF */
    if (s[1] == 0x83) return (s[2] >= 0x80 && s[2] <= 0xB6) || s[2] == 0xBC;   /* U+30C0..U+30F6 と ー U+30FC */
    return 0;
}
static int kj_is_kata(const char *str) {
    const unsigned char *s = (const unsigned char *)str;
    if (!*s) return 0;
    while (*s) {
        if (!kj_is_kata_char(s)) return 0;
        s += 3;
    }
    return 1;
}
static void kj_kata_r4(NJD *njd) {
    NJDNode *p = njd->head;
    while (p) {
        if (!kj_is_kata(NJDNode_get_string(p))) { p = p->next; continue; }
        NJDNode *last = p;
        int n = 1, moras = NJDNode_get_mora_size(p);
        int filler = strcmp(NJDNode_get_pos(p), "フィラー") == 0;
        for (NJDNode *q = p->next; q && kj_is_kata(NJDNode_get_string(q)); q = q->next) {
            last = q;
            n++;
            moras += NJDNode_get_mora_size(q);
            if (strcmp(NJDNode_get_pos(q), "フィラー") == 0) filler = 1;
        }
        if ((n >= 2 || filler) && moras >= 2) {
            if (NJDNode_get_chain_flag(p) != 1) NJDNode_set_acc(p, moras);
            for (NJDNode *q = p->next; q != last->next; q = q->next) {
                NJDNode_set_chain_flag(q, 1);
                NJDNode_set_acc(q, 0);
            }
        }
        p = last->next;
    }
}

nonki_kanji_status nonki_kanji_to_ids_ex(const jdict_t *d, const jdict_t *user,
                                       const char *text, size_t nbytes,
                                       void *arena, size_t arena_n,
                                       int32_t *ids, int32_t ids_cap,
                                       int32_t *n_ids, int *n_tokens) {
    return nonki_kanji_to_ids_opt(d, user, text, nbytes, arena, arena_n,
                                 ids, ids_cap, n_ids, n_tokens, 0u);
}

nonki_kanji_status nonki_kanji_to_ids_opt(const jdict_t *d, const jdict_t *user,
                                        const char *text, size_t nbytes,
                                        void *arena, size_t arena_n,
                                        int32_t *ids, int32_t ids_cap,
                                        int32_t *n_ids, int *n_tokens,
                                        unsigned opts) {
    return nonki_kanji_to_ids_pf(d, user, text, nbytes, arena, arena_n, ids, ids_cap, n_ids, n_tokens, opts, NULL, NULL, NULL);
}

nonki_kanji_status nonki_kanji_to_ids_pf(const jdict_t *d, const jdict_t *user,
                                       const char *text, size_t nbytes,
                                       void *arena, size_t arena_n,
                                       int32_t *ids, int32_t ids_cap,
                                       int32_t *n_ids, int *n_tokens,
                                       unsigned opts,
                                       const nonki_pf_vocab *pv, uint8_t *pf, int *pf_ok) {
    nonki_pf_word pw[KJ_FEAT_TOK];             /* DLS-474: 語ごとの文の情報（pf を渡したときだけ使う。352 B） */
    if (pf_ok) *pf_ok = 0;
    if (n_tokens) *n_tokens = 0;
    if (nbytes >= KJ_KEY_MAX) return NONKI_KANJI_ERR_TOO_LONG;
    size_t vit_n = 0;
    void *vit = layout(arena, arena_n, &vit_n);
    if (!vit || vit_n < 16u * 1024u) return NONKI_KANJI_ERR_TOO_LONG;
    /* DLS-347: **辞書経路の入力は、形態素解析の前に Open JTalk の text2mecab を通す**
     * （半角 ASCII → 全角。ホストの pyopenjtalk と同じ）。通さないと半角の数字・英字・
     * 記号が辞書に引けず、`32` は無音、`1本` は「ほん」になる。
     * ⚠️ **かな経路には掛けない。** ここは classify が「辞書」と判定した行だけが来る
     *    （かな経路は bit 一致が必須で、端末は正規化しない = 入力仕様）。
     * ⚠️ **置き場所は Viterbi の領域の先頭**（追加の RAM は 0 B）。符号化した鍵 `s_key` を
     *    作り終えるまでしか使わず、`jdict_analyze_ex` が vit を使い始める前に用が済む。
     *    入力の写し（nbytes+1）と出力（最大 3*nbytes+1。ASCII 1 文字 = 全角 3 B）で
     *    4*nbytes+2 <= 4,094 B。vit_n >= 16 KiB は上で確かめてある。
     *    写しを取るのは、呼び出し側の text が NUL 終端とは限らないため（nbytes で渡される）。
     * ⚠️ **label_ids_convert には元の text を渡す**（疑問 EOS と文末記号は半角 `? ! .` を見る）。
     * ⚠️ text2mecab は制御文字（空白を除く）を捨て、未知の多バイト文字を stderr に警告して捨てる。 */
    const uint8_t *key_src = (const uint8_t *)text;
    size_t key_src_n = nbytes;
#ifndef NONKI_KANJI_NO_TEXT2MECAB   /* ⚠️ **陽性対照専用**（text2mecab を外したビルド。DLS-347） */
    {
        char *in_copy = (char *)vit;
        char *t2m_out = in_copy + nbytes + 1;
        size_t t2m_cap = 3u * nbytes + 1u;
        memcpy(in_copy, text, nbytes);
        in_copy[nbytes] = '\0';
        if (text2mecab(t2m_out, t2m_cap, in_copy) != TEXT2MECAB_RESULT_SUCCESS)
            return NONKI_KANJI_ERR_KEY;   /* 黙って切らない。出力は空にされるので使わない */
        key_src = (const uint8_t *)t2m_out;
        key_src_n = strlen(t2m_out);
    }
#endif
    size_t key_n = KJ_KEY_MAX;
    if (jdict_encode_key(d, key_src, key_src_n,
                      (uint8_t *)s_key, &key_n) != 0)
        return NONKI_KANJI_ERR_KEY;

    /* ⚠️ 拗音を別の語に切って誤読しないよう、小さいかな直前の分割を避ける。 */
    int nt = jdict_analyze_ex2(d, user, (const uint8_t *)s_key, key_n, vit, vit_n,
                        s_tok, KJ_MAX_TOK, JDICT_ANALYZE_NO_SPLIT_BEFORE_SMALL_KANA);
    if (nt <= 0) return NONKI_KANJI_ERR_ANALYZE;
    if (n_tokens) *n_tokens = nt;
    /* M-98: **ここで止める。** この行より下（mecab2njd 以降）が Open JTalk の
     * 一時ヒープを取る。Viterbi は arena しか使わないので、形態素数が分かった
     * この時点ではまだ 1 バイトも malloc していない。
     * ⚠️ **`ids > NONKI_MAX_IDS` の検査では遅い。** あれは呼び出し側が
     *    G2P の**後**に見るので、喋らないと分かっている文でも先に
     *    99,668 B（実測・最長文）を内部 DRAM から取ってしまう。 */
    if (nt > NONKI_KANJI_MAX_INPUT_TOK) return NONKI_KANJI_ERR_TOO_LONG;

    int nf = 0;
    /* nt <= NONKI_KANJI_MAX_INPUT_TOK は上で弾いてあるので nf < KJ_FEAT_TOK は必ず成り立つ。
     * ⚠️ それでも条件を残すのは、上の検査を消したときに**黙って隣を壊さない**ため。 */
    char prev_surf[128] = "";
    for (int i = 0; i < nt && nf < KJ_FEAT_TOK; i++) {
        char surf[128];
        if (jdict_key_to_utf8(d, (const uint8_t *)s_key, s_tok[i].begin,
                           s_tok[i].end, surf, sizeof surf) < 0)
            return NONKI_KANJI_ERR_FEATURE;
        if (kj_is_space(surf) && i > 0 && i + 1 < nt && kj_last_latin(prev_surf)) {
            char next[128];
            if (jdict_key_to_utf8(d, (const uint8_t *)s_key, s_tok[i + 1].begin, s_tok[i + 1].end, next, sizeof next) >= 0
                && kj_first_latin(next))
                continue;                    /* DLS-421: 英字の語のあいだの空白は間にしない */
        }
        snprintf(prev_surf, sizeof prev_surf, "%s", surf);
        int r = -1;
        if (s_tok[i].entry & JDICT_UNKNOWN_FLAG) {
            /* ⚠️ **まず読みを推測する**（M-75）。落とすと語が無音で消える。 */
            r = jdict_unk_guess(d, s_tok[i].entry, surf, s_feat[nf],
                             KJ_FEAT_MAX);
            if (r < 0)
                r = jdict_unk_feature(d, s_tok[i].entry, surf, s_feat[nf],
                                   KJ_FEAT_MAX);
        } else {
            r = jdict_entry_feature_ex(d, user, s_tok[i].entry, surf, s_feat[nf],
                                    KJ_FEAT_MAX);
        }
        if (r < 0) return NONKI_KANJI_ERR_FEATURE;
        if (pf) nonki_pf_parse(pv, s_feat[nf], &pw[nf]);   /* 素性文字列は arena の上にあり合成が上書きするので、ここで読んでおく */
        nf++;
    }
    if (nf <= 0) return NONKI_KANJI_ERR_FEATURE;

    NJD njd; JPCommon jp;
    NJD_initialize(&njd);
    JPCommon_initialize(&jp);
    mecab2njd(&njd, s_feat, nf);
    njd_set_pronunciation(&njd);
    njd_rules_before_chaining(&njd);
    njd_set_digit(&njd);
    njd_set_accent_phrase(&njd);
    /* DLS-421: 英字の語どうしの継ぎ目はアクセント句を切る（空白を落とした所で 1 句につながらないように） */
    for (NJDNode *p = njd.head; p && p->next; p = p->next)
        if (kj_last_latin(NJDNode_get_orig(p)) && kj_first_latin(NJDNode_get_orig(p->next)))
            NJDNode_set_chain_flag(p->next, 0);
    njd_set_accent_type(&njd);
    njd_set_unvoiced_vowel(&njd);
    njd_set_long_vowel(&njd);

    int nk = 0;
    for (NJDNode *p = njd.head; p && nk < KJ_MAX_TOK; p = p->next, nk++) {
        snprintf(s_k4[nk].pos,   ACCENT_STR_MAX,  "%s", NJDNode_get_pos(p));
        snprintf(s_k4[nk].ctype, ACCENT_STR_MAX,  "%s", NJDNode_get_ctype(p));
        snprintf(s_k4[nk].cform, ACCENT_STR_MAX,  "%s", NJDNode_get_cform(p));
        snprintf(s_k4[nk].orig,  ACCENT_STR_MAX,  "%s", NJDNode_get_orig(p));
        snprintf(s_k4[nk].pron,  ACCENT_PRON_MAX, "%s", NJDNode_get_pron(p));
        snprintf(s_k4[nk].read,  ACCENT_PRON_MAX, "%s", NJDNode_get_read(p));
        s_k4[nk].acc = NJDNode_get_acc(p);
        s_k4[nk].mora_size = NJDNode_get_mora_size(p);
        s_k4[nk].chain_flag = NJDNode_get_chain_flag(p);
    }
    accent_apply(s_k4, nk, ACCENT_ALL, k7_dan_table, K7_N_DAN);
    {
        int i = 0;
        for (NJDNode *p = njd.head; p && i < nk; p = p->next, i++) {
            NJDNode_set_pron(p, s_k4[i].pron);
            NJDNode_set_acc(p, s_k4[i].acc);
            NJDNode_set_chain_flag(p, s_k4[i].chain_flag);
        }
    }

#ifndef NONKI_KANJI_TEST_NO_KATA_R4   /* ⚠️ 陽性対照専用: 規則本体を外したビルド（--kata-r4 を付けても ids が変わらないこと。DLS-347） */
    if (opts & NONKI_KANJI_OPT_KATA_R4) kj_kata_r4(&njd);   /* opts == 0 は何もしない */
#endif

    njd2jpcommon(&jp, &njd);
    JPCommon_make_label(&jp);
    int nl = JPCommon_get_label_size(&jp);
    char **ls = JPCommon_get_label_feature(&jp);
    if (nl > KJ_MAX_LABEL) nl = KJ_MAX_LABEL;
    for (int i = 0; i < nl; i++) s_lab[i] = ls[i];

    hwm_update(nt, nf, nk, nl);   /* 測定用。s_k4 が生きているうちに */

    label_ids_status ks = label_ids_convert_ex(s_lab, nl, text, ids, ids_cap, n_ids,
                                               (opts & NONKI_KANJI_OPT_KEEP_FY) ? LABEL_IDS_OPT_KEEP_FY : 0u);

    JPCommon_clear(&jp);
    NJD_clear(&njd);
    if (pf && ks == LABEL_IDS_OK) {
        /* モーラ表の置き場は Viterbi の領域を借りる（解析は済んでいて、この後は誰も読まない。4 B/モーラ、16 KiB 以上ある） */
        const int r = nonki_pf_expand(pw, nf, ids, (int)*n_ids, vit, vit_n, pf);
        if (pf_ok) *pf_ok = r > 0;
    }
    return (ks == LABEL_IDS_OK) ? NONKI_KANJI_OK : NONKI_KANJI_ERR_IDS;
}
