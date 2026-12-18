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
    return nonki_kanji_to_ids_pfp(d, user, text, nbytes, arena, arena_n, ids, ids_cap, n_ids, n_tokens, opts, pv, pf, pf_ok, NULL, NULL);
}

static uint8_t s_pitch_pool[NONKI_KANJI_PITCH_POOL];   /* DLS-642: 高低を持つ語の符号（1 文の間だけ） */

/* DLS-646: 語の拍の数を、ラベルを作るとき（jpcommon_label.c の JPCommonLabel_push_word）と同じ数え方で数える:
 * NJD のノードの発音（ラベルに渡す直前の値）を、jpcommon_mora_list の最長一致で 1 拍、
 * ’（無声化の印）は数えない、表に無い字が出たらそのノードの残りを数えない（push_word は break する）。
 * ー は前に音素があり、読点などの間（発音が 、？！ だけの語）が挟まらないときだけ 1 拍（文頭・間の後の ー は無視される）。
 * st は文の頭からノードを順に数える間の状態（ph = 前に音素がある、pau = 間が挟まった）。
 * 読みの小さいかなを数えない数え方（pred_feats.c）だと ニィ が 1 拍になり、ids（ニ・ィ の 2 拍）と合わない。
 * 表は Open JTalk の jpcommon_rule_utf_8.h をそのまま読む（書き写さない）。他の表は使わない。
 * Python の nonkitts.jdict.label_moras と同じ規則 */
#if defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-variable"
#endif
#include "openjtalk/jpcommon_rule_utf_8.h"
#if defined(__GNUC__)
#pragma GCC diagnostic pop
#endif
typedef struct { int ph, pau; } kj_lab;
static int kj_prefix(const char *s, const char *p) {
    size_t i = 0;
    for (; p[i]; ++i) if (s[i] != p[i]) return -1;
    return (int)i;
}
static uint16_t kj_pron_moras(const char *buf, kj_lab *st) {
    if (!buf) return 0;
    if (!strcmp(buf, JPCOMMON_MORA_SHORT_PAUSE) || !strcmp(buf, JPCOMMON_MORA_QUESTION) || !strcmp(buf, JPCOMMON_MORA_EXCLAMATION)) {
        st->pau = 1;
        return 0;
    }
    int m = 0;
    for (const char *q = buf; *q;) {
        int k = kj_prefix(q, JPCOMMON_MORA_LONG_VOWEL);
        if (k > 0) { if (st->ph && !st->pau) ++m; q += k; continue; }
        k = kj_prefix(q, JPCOMMON_MORA_UNVOICE);
        if (k > 0) { q += k; continue; }
        int i = 0;
        for (; jpcommon_mora_list[i] != NULL; i += 3) if ((k = kj_prefix(q, jpcommon_mora_list[i])) > 0) break;
        if (jpcommon_mora_list[i] != NULL) { ++m; q += k; st->ph = 1; st->pau = 0; continue; }
        break;                                         /* 表に無い字: このノードの残りを数えない */
    }
    return (uint16_t)(m > 65535 ? 65535 : m);
}

/* DLS-657: 語とラベルの拍の対応。Open JTalk は解析の後でノードを書き換える（njd_set_digit は 九月八日 の読みを替え、
 * 位のノードを足し、読みの無いノードを消す）ので、解析の時の発音で数えると合計が ids と合わない。
 * 語から作ったノードを覚えておき（kj_src）、ラベルに渡す直前のノードの並びを数えて区間（wm・ps・pn）にする。
 * 途中で足されたノードは、どの語の物でもない高低なしの区間。置き場は Viterbi の領域（解析の後は空いている） */
typedef struct { const NJDNode *node; uint32_t rd; uint16_t w, m; } kj_src;   /* rd = 数字を書き換える前の読みのハッシュ、m = その時の拍の数 */
typedef struct {
    uint16_t wm[KJ_MAX_TOK], ps[KJ_MAX_TOK];           /* 区間の拍の数、符号の位置（s_pitch_pool） */
    uint8_t  pn[KJ_MAX_TOK];                           /* 符号の数（0 = 高低なし） */
    int n_src;
    kj_src src[KJ_MAX_TOK];
} kj_pitch_map;

static uint32_t kj_read_hash(NJDNode *p) {               /* FNV-1a */
    uint32_t h = 2166136261u;
    for (const char *q = NJDNode_get_read(p); q && *q; ++q) h = (h ^ (uint8_t)*q) * 16777619u;
    return h;
}

/* 語を 1 つずつ NJD に入れ、その語から作られたノードを覚える（: で区切った語は 2 つ以上） */
static void kj_pitch_load(kj_pitch_map *pm, NJD *njd, char **feat, int nf) {
    kj_lab lab = {0, 0};
    pm->n_src = 0;
    for (int i = 0; i < nf; ++i) {
        const NJDNode *last = njd->tail;
        mecab2njd(njd, &feat[i], 1);
        for (NJDNode *p = last ? last->next : njd->head; p && pm->n_src < KJ_MAX_TOK; p = p->next) {
            kj_src *s = &pm->src[pm->n_src++];
            s->node = p; s->rd = 0; s->w = (uint16_t)i; s->m = kj_pron_moras(NJDNode_get_pron(p), &lab);
        }
    }
}

/* njd_set_digit の直前に呼ぶ。1 拍のかな（フィラー）の並びは njd_set_pronunciation が先頭のノードにまとめて残りを消すので、消えた語を先頭のノードに付け替える。
 * 読みも覚える: njd_set_digit は 134 の 1 のノードを 百 に書き換え、消したノードと同じ番地に位のノードを作りうるので、番地だけでは元の語と言えない。
 * 同じ語の読み替え（イチ → イッ、ホン → ボン）は発音だけが変わり、読みは残る */
static void kj_pitch_merged(kj_pitch_map *pm, const NJD *njd) {
    NJDNode *p = njd->head;
    for (int i = 0; i < pm->n_src; ++i) {
        if (p && pm->src[i].node == p) { pm->src[i].rd = kj_read_hash(p); p = p->next; }
        else if (i > 0) { pm->src[i].node = pm->src[i - 1].node; pm->src[i].rd = pm->src[i - 1].rd; }
    }
}

/* ラベルに渡す直前に呼ぶ。区間の数を返す（区間が置き場を越えたら 0 = その文は高低なし）。
 * *words = 高低を当てる語の数、*bad に拍の数が変わって当てない語の数を足す */
static int kj_pitch_spans(kj_pitch_map *pm, const NJD *njd, const uint16_t *pw_ps, const uint8_t *pw_pn, int nf, int *words, int *bad) {
    kj_lab lab = {0, 0};
    int n = 0, si = 0, prev = -1, had = 0, ok = 0;
    for (int i = 0; i < nf; ++i) had += pw_pn[i] > 0;
    for (NJDNode *p = njd->head; p; p = p->next) {
        const int m = kj_pron_moras(NJDNode_get_pron(p), &lab);
        const uint32_t rd = kj_read_hash(p);
        int a = si, b, sum = 0;
        while (a < pm->n_src && !(pm->src[a].node == p && pm->src[a].rd == rd)) ++a;
        for (b = a; b < pm->n_src && pm->src[b].node == p; ++b) sum += pm->src[b].m;
        if (b > a) si = b;
        const int split = b - a > 1 && sum == m;       /* まとめられた語。拍の数が変わっていなければ語ごとに分ける */
        for (int k = 0; k < (split ? b - a : 1); ++k) {
            const int w = (split || b - a == 1) ? pm->src[a + k].w : -1, c = split ? pm->src[a + k].m : m;
            if (w >= 0 && w == prev) { pm->wm[n - 1] = (uint16_t)(pm->wm[n - 1] + c); continue; }
            if (n >= KJ_MAX_TOK) { *words = 0; *bad += had; return 0; }
            pm->wm[n] = (uint16_t)c;
            pm->ps[n] = w >= 0 ? pw_ps[w] : 0;
            pm->pn[n] = w >= 0 ? pw_pn[w] : 0;
            ++n; prev = w;
        }
    }
    for (int i = 0; i < n; ++i) {
        if (!pm->pn[i]) continue;
        if (pm->pn[i] == pm->wm[i]) ++ok; else pm->pn[i] = 0;
    }
    *words = ok; *bad += had - ok;
    return n;
}

/* --- 桁区切りのカンマ ------------------------------------------------------------------
 * 文字の種類（1 文字ぶん）。0 = その他、1 = 数字、2 = カンマ、3 = 小数点。*len に文字のバイト数を返す。
 * 半角（0-9 , .）と全角（０-９ ， ．= EF BC 90..99 / 8C / 8E）だけを見る。 */
static int kj_dc_class(const unsigned char *p, size_t *len) {
    if (p[0] == 0) { *len = 0; return 0; }
    if (p[0] >= '0' && p[0] <= '9') { *len = 1; return 1; }
    if (p[0] == ',') { *len = 1; return 2; }
    if (p[0] == '.') { *len = 1; return 3; }
    if (p[0] == 0xEF && p[1] == 0xBC && p[2] >= 0x80 && p[2] <= 0xBF) {   /* 3 バイト目が継続バイトのときだけ（EF BC 00 で NUL の先を読まない） */
        *len = 3;
        if (p[2] >= 0x90 && p[2] <= 0x99) return 1;
        if (p[2] == 0x8C) return 2;
        if (p[2] == 0x8E) return 3;
        return 0;
    }
    /* その他の文字は UTF-8 の先頭バイトで長さを決める（壊れた並び・途中で切れた並びは 1 B ずつ進む。
     * && は左から順に見るので、NUL に当たればその先は読まない） */
    if (p[0] >= 0xF0 && p[1] && p[2] && p[3]) *len = 4;
    else if (p[0] >= 0xE0 && p[1] && p[2]) *len = 3;
    else if (p[0] >= 0xC0 && p[1]) *len = 2;
    else *len = 1;
    return 0;
}

/* p から数字が n 個続くか（続けば *end に次の文字を返す） */
static int kj_dc_digits(const unsigned char *p, int n, const unsigned char **end) {
    size_t l;
    for (int i = 0; i < n; i++) {
        if (kj_dc_class(p, &l) != 1) return 0;
        p += l;
    }
    *end = p;
    return 1;
}

size_t nonki_kanji_strip_digit_commas(char *s) {
    unsigned char *r = (unsigned char *)s, *w = (unsigned char *)s;
    int c1 = 0, c2 = 0;                 /* 元の文で 1 つ前・2 つ前の文字の種類 */
    size_t l;
    while (*r) {
        int c = kj_dc_class(r, &l);
        /* 数の頭: 前が数字でなく、「数字 + カンマ」「数字 + 小数点」でもない */
        if (c == 1 && c1 != 1 && !(c2 == 1 && (c1 == 2 || c1 == 3))) {
            const unsigned char *q = r, *e;
            int lead = 0;
            while (kj_dc_class(q, &l) == 1) { q += l; ++lead; }
            int groups = 0, ok = (lead <= 3);
            if (ok) {
                for (;;) {
                    size_t cl;
                    if (kj_dc_class(q, &cl) != 2 || !kj_dc_digits(q + cl, 3, &e)) break;
                    if (kj_dc_class(e, &l) == 1) { ok = 0; break; }      /* カンマの後が 4 桁以上 */
                    ++groups; q = e;
                }
                if (ok && groups > 0) {                                   /* 後ろが「カンマ + 数字」なら区切りではない */
                    size_t cl;
                    if (kj_dc_class(q, &cl) == 2 && kj_dc_class(q + cl, &l) == 1) ok = 0;
                }
            }
            if (ok && groups > 0) {
                /* 数字だけを写す（カンマを落とす）。w <= r なので前へ詰めるだけ */
                while (r < q) {
                    if (kj_dc_class(r, &l) == 1) { memmove(w, r, l); w += l; }
                    r += l;
                }
                c2 = 1; c1 = 1;                 /* 最後に写したのは数字（その前も 3 桁の組の数字） */
                continue;
            }
            /* 対象でない: 数字の並びをそのまま写す */
            while (r < q) {
                kj_dc_class(r, &l);
                memmove(w, r, l); w += l; r += l;
                c2 = c1; c1 = 1;
            }
            continue;
        }
        memmove(w, r, l); w += l; r += l;
        c2 = c1; c1 = c;
    }
    *w = '\0';
    return (size_t)(w - (unsigned char *)s);
}

/* --- 記号の読み ------------------------------------------------------------------------
 * 規則の全文は src/nonkitts/symbol_reading.py（同じ分け方の写し。変えるときは両方）。 */
enum { KS_END, KS_DIGIT, KS_DOT, KS_MINUS, KS_SLASH, KS_STAR, KS_PLUS, KS_EQ, KS_HASH, KS_LP, KS_RP,
       KS_SPACE, KS_CMP, KS_LATIN, KS_KATA, KS_WORD, KS_DEG, KS_STOP, KS_OTHER };

/* p の 1 文字の種類。*len に文字のバイト数（終わりは 0）。長さの決め方は kj_dc_class と同じで、壊れた並びは 1 B ずつ進む */
static int ks_kind(const unsigned char *p, size_t *len) {
    (void)kj_dc_class(p, len);
    uint32_t c;
    switch (*len) {
    case 0: return KS_END;
    case 1: c = p[0]; break;
    case 2: c = ((uint32_t)(p[0] & 0x1F) << 6) | (p[1] & 0x3F); break;
    case 3: c = ((uint32_t)(p[0] & 0x0F) << 12) | ((uint32_t)(p[1] & 0x3F) << 6) | (p[2] & 0x3F); break;
    default: return KS_OTHER;
    }
    if (c >= 0xFF01 && c <= 0xFF5E) c -= 0xFEE0;      /* 全角の英数字・記号 → 半角 */
    if (c >= '0' && c <= '9') return KS_DIGIT;
    if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')) return KS_LATIN;
    switch (c) {
    case '.': return KS_DOT;
    case '-': case 0x2212: return KS_MINUS;
    case '/': return KS_SLASH;
    case '*': return KS_STAR;
    case '+': case 0xD7: case 0xF7: return KS_PLUS;   /* + × ÷（辞書に読みがあるので字は替えない） */
    case '=': return KS_EQ;
    case '#': return KS_HASH;
    case '(': return KS_LP;
    case ')': return KS_RP;
    case ' ': case 0x3000: return KS_SPACE;
    case '<': case '>': case '!': return KS_CMP;
    case '%': case 0x3005: case 0x3064: case 0x304B: return KS_WORD;   /* % 々 つ か */
    case 0x2103: case 0xB0: case 0x5EA6: return KS_DEG;               /* ℃ ° 度 */
    case '?': case ',': case 0x3001: case 0x3002: case 0x306F: return KS_STOP;   /* ? , 、 。 は（式の後に来る字） */
    default: break;
    }
    if ((c >= 0x30A1 && c <= 0x30FA) || c == 0x30FC || (c >= 0xFF66 && c <= 0xFF9F)) return KS_KATA;
    if (c >= 0x3400 && c <= 0x9FFF) return KS_WORD;
    return KS_OTHER;
}

/* p の 1 つ前の文字の種類。*q にその頭（文の頭なら KS_END で *q = p） */
static int ks_prev(const unsigned char *s, const unsigned char *p, const unsigned char **q) {
    size_t l;
    *q = p;
    if (p == s) return KS_END;
    const unsigned char *b = p - 1;
    for (int i = 0; i < 3 && b > s && (*b & 0xC0) == 0x80; i++) b--;
    int k = ks_kind(b, &l);
    if (b + l != p) { b = p - 1; k = KS_OTHER; }      /* 壊れた並び */
    *q = b;
    return k;
}

static const unsigned char *ks_spaces(const unsigned char *p) {
    size_t l;
    while (ks_kind(p, &l) == KS_SPACE) p += l;
    return p;
}

/* 数（数字、小数点 + 数字）の終わり */
static const unsigned char *ks_number(const unsigned char *p) {
    size_t l, l2;
    for (;;) {
        int k = ks_kind(p, &l);
        if (k == KS_DIGIT || (k == KS_DOT && ks_kind(p + l, &l2) == KS_DIGIT)) p += l;
        else return p;
    }
}

/* 先頭が 0 の 2 桁以上の数か（電話番号・郵便番号の部分） */
static int ks_zero_led(const unsigned char *p) {
    size_t l, l2;
    if (ks_kind(p, &l) != KS_DIGIT || (p[l - 1] & 0x0F) != 0) return 0;   /* '0' = 30、０ = EF BC 90 */
    return ks_kind(p + l, &l2) == KS_DIGIT;
}

/* p から始まる「数と演算子だけの並び」が式か。*run_end に並びの終わり */
static int ks_expression(const unsigned char *s, const unsigned char *p, const unsigned char **run_end) {
    const unsigned char *q = p, *end = p, *b;
    size_t l, l2;
    int operand = 0, pending = 0, strong = 0, depth = 0;
    int bad = ks_prev(s, p, &b) == KS_LATIN;
    for (;;) {
        q = ks_spaces(q);
        int k = ks_kind(q, &l);
        if (k == KS_DIGIT) {
            if (operand) break;
            if (ks_zero_led(q)) bad = 1;
            q = end = ks_number(q);
            if (pending) strong = 1;
            pending = 0; operand = 1;
        } else if (k == KS_LP) {
            if (operand) break;                       /* 12/18（5-3=2）: 数の直後の括弧は別の並び */
            operand = 0; ++depth; q += l;
        } else if (k == KS_RP) {
            if (!operand || depth == 0) break;
            --depth; q += l; end = q;
        } else if (k == KS_MINUS && !operand) {
            if (ks_kind(q + l, &l2) != KS_DIGIT) break;
            q += l;
        } else if ((k == KS_MINUS || k == KS_SLASH || k == KS_STAR || k == KS_PLUS) && operand) {
            operand = 0; pending = (k == KS_STAR || k == KS_PLUS); q += l;
        } else if (k == KS_EQ && operand) {
            int n = ks_kind(q + l, &l2);
            if (n == KS_EQ || n == KS_CMP) break;
            q += l;
            n = ks_kind(ks_spaces(q), &l2);
            if (n == KS_DIGIT || n == KS_LP || n == KS_MINUS) { operand = 0; pending = 1; continue; }
            if (n == KS_END || n == KS_STOP) { strong = 1; end = q; }
            break;
        } else break;
    }
    if (end == p) { (void)ks_kind(p, &l); end = p + l; }
    *run_end = end;
    return strong && !bad;
}

/* p の - の前が、負の数の頭になれる文脈か。degree = 後ろの数が温度（12/18 -5℃ は空白の後なら負の数） */
static int ks_before_ok(const unsigned char *s, const unsigned char *p, int degree) {
    const unsigned char *q = p, *b;
    int k, spaced = 0;
    while ((k = ks_prev(s, q, &b)) == KS_SPACE) { q = b; spaced = 1; }
    if (k == KS_DIGIT || k == KS_RP) return degree && spaced;
    if (!spaced && (k == KS_LATIN || k == KS_DOT || k == KS_MINUS || k == KS_SLASH)) return 0;
    if (k == KS_KATA) {                               /* 3キロ-5キロ、3メートル-5メートル */
        const unsigned char *c = q;
        int j;
        while ((j = ks_prev(s, c, &b)) == KS_KATA) c = b;
        if (j == KS_DIGIT) return 0;
    }
    for (int i = 0; i < (degree ? 2 : 3); i++) {      /* 10時-12時、1時間半-2時間半、10% -20%。18日気温-5度 は負の数（q は空白を除いた前の文字の終わり） */
        k = ks_prev(s, q, &b);
        if (k != KS_WORD && k != KS_DEG && k != KS_KATA && k != KS_LATIN) break;
        q = b;
        if (ks_prev(s, q, &b) == KS_DIGIT) return 0;
    }
    return 1;
}

/* 式の外の p の -（長さ l）を マイナス と読むか */
static int ks_negative(const unsigned char *s, const unsigned char *p, size_t l) {
    size_t a, b;
    if (ks_kind(p + l, &a) != KS_DIGIT || ks_zero_led(p + l)) return 0;
    const unsigned char *e = ks_number(p + l);
    int k = ks_kind(e, &a);
    if ((k == KS_MINUS || k == KS_SLASH) && ks_kind(e + a, &b) == KS_DIGIT) return 0;
    return ks_before_ok(s, p, k == KS_DEG);
}

size_t nonki_kanji_read_symbols(char *dst, size_t cap, const char *src) {
    const unsigned char *s = (const unsigned char *)src, *p = s, *run = s, *run_end = s, *b;
    size_t l, l2, n = 0;
    int k, in_expr = 0, last = KS_END;                /* last = 空白を除いた 1 つ前の文字の種類 */
    if (cap == 0) return (size_t)-1;
    while ((k = ks_kind(p, &l)) != KS_END) {
        if (p >= run_end) {
            in_expr = 0;
            if (k == KS_DIGIT || k == KS_LP || k == KS_MINUS) { run = p; in_expr = ks_expression(s, p, &run_end); }
        }
        const char *w = NULL;
        if (k == KS_MINUS) {
            if (in_expr && (last == KS_DIGIT || last == KS_RP)) w = "引く";
            else if (in_expr ? (p > run || ks_before_ok(s, p, 0)) : ks_negative(s, p, l)) w = "マイナス";
        } else if (k == KS_SLASH && in_expr) {
            w = "÷";
        } else if (k == KS_STAR && in_expr) {
            w = "×";
        } else if (k == KS_EQ) {
            int a = ks_prev(s, p, &b), c = ks_kind(p + l, &l2);
            if (a != KS_EQ && a != KS_CMP && c != KS_EQ && c != KS_CMP
                && !(a == KS_KATA && c == KS_KATA)) w = "イコール";   /* ジャン＝リュック は人名の区切り */
        } else if (k == KS_HASH) {
            if (ks_prev(s, p, &b) != KS_HASH && ks_kind(p + l, &l2) != KS_HASH) w = "シャープ";
        }
        size_t wl = w ? strlen(w) : l;
        if (wl >= cap - n) return (size_t)-1;         /* NUL の分を残す */
        memcpy(dst + n, w ? (const void *)w : (const void *)p, wl);
        n += wl; p += l;
        if (k != KS_SPACE) last = k;
    }
    dst[n] = '\0';
    return n;
}

nonki_kanji_status nonki_kanji_to_ids_pfp(const jdict_t *d, const jdict_t *user,
                                        const char *text, size_t nbytes,
                                        void *arena, size_t arena_n,
                                        int32_t *ids, int32_t ids_cap,
                                        int32_t *n_ids, int *n_tokens,
                                        unsigned opts,
                                        const nonki_pf_vocab *pv, uint8_t *pf, int *pf_ok,
                                        uint8_t *pitch, int *pitch_ok) {
    nonki_pf_word pw[KJ_FEAT_TOK];             /* DLS-474: 語ごとの文の情報（pf か pitch を渡したときだけ使う。352 B） */
    uint16_t pw_ps[KJ_FEAT_TOK];               /* DLS-642: 語の高低の符号の位置（s_pitch_pool）と拍の数（0 = 高低なし） */
    uint8_t pw_pn[KJ_FEAT_TOK];
    kj_pitch_map *pm = NULL;                   /* DLS-657: 高低を持つ語のある文だけ（Viterbi の領域に置く） */
    int pitch_words = 0, pitch_bad = 0, n_span = 0;
    size_t pitch_used = 0;
    if (pf_ok) *pf_ok = 0;
    if (pitch_ok) *pitch_ok = 0;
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
     *    入力の写し（nbytes+1）・記号を替えた文（m+1）・出力（最大 3m+1。ASCII 1 文字 = 全角 3 B）を並べる。
     *    vit_n >= 16 KiB は上で確かめてある。大きさの分け方は下の sym_cap。
     *    写しを取るのは、呼び出し側の text が NUL 終端とは限らないため（nbytes で渡される）。
     * ⚠️ **label_ids_convert には元の text を渡す**（疑問 EOS と文末記号は半角 `? ! .` を見る）。
     * ⚠️ text2mecab は制御文字（空白を除く）を捨て、未知の多バイト文字を stderr に警告して捨てる。 */
    const uint8_t *key_src = (const uint8_t *)text;
    size_t key_src_n = nbytes;
#ifndef NONKI_KANJI_NO_TEXT2MECAB   /* ⚠️ **陽性対照専用**（text2mecab を外したビルド。DLS-347） */
    {
        char *in_copy = (char *)vit;
        char *sym = in_copy + nbytes + 1;
        memcpy(in_copy, text, nbytes);
        in_copy[nbytes] = '\0';
        /* 桁区切りのカンマを落とす（3,000円 → 3000円。Open JTalk はカンマで数を切り「サン，ゼロゼロゼロ」と読む）。
         * ⚠️ 写しの上で詰めるだけなので長さは nbytes 以下（上の大きさの見積もりはそのまま）。
         *    語・拍の高低の位置（kj_src、kj_pitch_spans）は全部この後の鍵から数えるので、落とした後の文字列で揃う。
         *    label_ids_convert に渡す元の text は文末の記号しか見ない（カンマは文末に来ない）。 */
        nonki_kanji_strip_digit_commas(in_copy);
        /* 記号を語に替える（-12.3% → マイナス12.3%、5-3=2 → 5引く3イコール2）。長くなるので別の場所へ書く。
         * ⚠️ 残りの領域を 替えた文 m+1 と text2mecab の出力 3m+1 で分ける（m < sym_cap = 残り/4 なので必ず収まる。
         *    vit_n >= 16 KiB のとき sym_cap は 3,840 B 以上）。入りきらない文は黙って切らずに「長すぎ」で返す。 */
        size_t sym_cap = (vit_n - nbytes - 1u) / 4u;
        size_t sym_n = nonki_kanji_read_symbols(sym, sym_cap, in_copy);
        if (sym_n == (size_t)-1) return NONKI_KANJI_ERR_TOO_LONG;
        char *t2m_out = sym + sym_n + 1u;
        size_t t2m_cap = 3u * sym_n + 1u;
        if (text2mecab(t2m_out, t2m_cap, sym) != TEXT2MECAB_RESULT_SUCCESS)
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
        pw_pn[nf] = 0; pw_ps[nf] = 0;
        if (pitch && user && (s_tok[i].entry & JDICT_USER_FLAG) && !(s_tok[i].entry & JDICT_UNKNOWN_FLAG)) {
            const int room = (int)(sizeof s_pitch_pool - pitch_used);
            const int m = jdict_user_pitch(user, s_tok[i].entry & ~JDICT_USER_FLAG, s_pitch_pool + pitch_used, room);
            if (m > 0 && m <= 255) {
                pw_ps[nf] = (uint16_t)pitch_used; pw_pn[nf] = (uint8_t)m;
                pitch_used += (size_t)m; ++pitch_words;
            } else if (m != 0) {
                ++pitch_bad;                     /* 置き場が足りない（-1） */
            }
        }
        nf++;
    }
    if (nf <= 0) return NONKI_KANJI_ERR_FEATURE;

    NJD njd; JPCommon jp;
    NJD_initialize(&njd);
    JPCommon_initialize(&jp);
    if (pitch_words > 0) {
        pm = (kj_pitch_map *)vit;              /* vit_n >= 16 KiB は上で確かめてある */
        kj_pitch_load(pm, &njd, s_feat, nf);
    } else {
        mecab2njd(&njd, s_feat, nf);
    }
    njd_set_pronunciation(&njd);
    njd_rules_before_chaining(&njd);
    if (pm) kj_pitch_merged(pm, &njd);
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

    if (pm) n_span = kj_pitch_spans(pm, &njd, pw_ps, pw_pn, nf, &pitch_words, &pitch_bad);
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
    if (pitch && ks == LABEL_IDS_OK) {          /* DLS-642: 語の拍の数で突き合わせて拍の高低の符号を広げる（置き場は Viterbi の領域の pm の後ろ。下の pf が先頭から使うので、先に済ませる） */
        int r = 1;
        if (pitch_words > 0) r = nonki_pitch_expand(pm->wm, n_span, pm->ps, pm->pn, s_pitch_pool, ids, (int)*n_ids,
                                                     (char *)vit + NONKI_KANJI_A16(sizeof *pm), vit_n - NONKI_KANJI_A16(sizeof *pm), pitch);
        else memset(pitch, 0, (size_t)*n_ids);
        if (r <= 0) memset(pitch, 0, (size_t)*n_ids);
        /* 当てた語の数。1 語も当てられず、高低を持つ語があった（合わなかった・置き場が足りない）ときは -1 */
        if (pitch_ok) *pitch_ok = (r > 0 && pitch_words > 0) ? pitch_words : (pitch_words + pitch_bad > 0 ? -1 : 0);
    }
    if (pf && ks == LABEL_IDS_OK) {
        /* モーラ表の置き場は Viterbi の領域を借りる（解析は済んでいて、この後は誰も読まない。4 B/モーラ、16 KiB 以上ある） */
        const int r = nonki_pf_expand(pw, nf, ids, (int)*n_ids, vit, vit_n, pf);
        if (pf_ok) *pf_ok = r > 0;
    }
    return (ks == LABEL_IDS_OK) ? NONKI_KANJI_OK : NONKI_KANJI_ERR_IDS;
}
