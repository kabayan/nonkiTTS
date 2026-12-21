/* v5 の声（man2s4 / female2s4）をブラウザ（WebAssembly）で合成する薄い層。
 *
 * ⚠️ **ここに新しいロジックを書かない。** 経路判定・G2P・合成は `csrc/` と `esp32/main/` の実装がやる。
 *    この .c の仕事は「AtomS3R の firmware（`esp32/main/main.c` の `speak_kanji()` → `synth_once()`）と
 *    **同じ順序**で呼び、結果を JS が触れる形に置くこと」だけ。`web/nonki_web.c`（上流 v3/v4 のデモ）の骨格を
 *    写して、v5 の構成に合わせた別物で、`web/` は書き換えていない。
 *
 * v5 のために変えた点（`web/nonki_web.c` との差）:
 *   - arena は `NONKI_ARENA_BYTES`（-D で 174080。v5 の firmware と同じ）
 *   - 声を 32 本まで持つ（使う声だけを足せばよい）。重み + ユーザー辞書 + 音量の倍率を声ごとに持ち、`select_voice` で切り替える
 *   - 漢字は `nonki_kanji_to_ids_opt()` + ユーザー辞書。opts は `nonki_kanji_opts_for_vocab(vocab)`（firmware と同じ）
 *   - 合成は `nonki_stream_init_bf()`、arena の期待値は `nonki_stream_arena_used_ex(n, nonki_stream_gd_flags(w, NULL))`
 *   - `NONKI_HEAD_EXT=1`: hout の出力 o1539 は arena の外。init で 1 回渡す（firmware は PSRAM、ここは wasm のヒープ）
 *   - 声の前処理 `nonki_pcm_set_gain` / `nonki_mora_f0_set_shift(0)` を init の前に呼ぶ（`voice_pre_apply`）
 *   - 検査用の入口: `synth_ids`（ids を直接入れる）/ `ids_of`（文 → ids だけ）/ PCM の統計
 *   - 採る形の予測器の重み（DLS-474）なら、漢字経路が ids と一緒に文の情報の列を作り（`nonki_kanji_to_ids_pf`）、
 *     合成の前に `nonki_mora_f0_set_feats` で渡す（firmware の `speak_kanji` / `synth_once` と同じ）。予測器の作業領域は
 *     arena の外に置く（firmware は PSRAM、ここは wasm のヒープ。DLS-477）。今の形の重みでは何も変わらない
 *
 * --- JS 側の呼び方 ---------------------------------------------------------
 *   1. `_nonki_web5_init()`
 *   1'. 日本語の声の前に `_nonki_web5_load_dict(dict, len)`、英語の声の前に `_nonki_web5_load_en(image, len)`（どちらも 1 回。
 *       `_nonki_web5_alloc(len)` → `HEAPU8.set` で書いて渡す。渡したメモリは解放しない）
 *   2. 声ごとに `_nonki_web5_add_voice(model, len, udict, ulen, gain, f0sd)`（戻り値 = 声の番号）
 *   3. `_nonki_web5_select_voice(i)` → `_nonki_web5_synth(text, nbytes)`
 *   3'. 歌は `_nonki_web5_sing(score, slope, icpt, hold, key)`（score = 曲のテキスト、NUL 終端。値は voices.json の sing）
 *   4. `Module.HEAPF32` は毎回 Module から読み直す（メモリ拡張で detach する）
 *
 * ⚠️ **wasm の checksum を ESP32 の checksum と比べない**（float の丸めが違う）。比べてよいのは
 *    同じターゲット上の 2 構成（wasm vs ネイティブ x86 は |max| 一致 + Σx² 相対差で見る。check_web_v5.sh）。 */
#include <stdarg.h>
#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <emscripten/emscripten.h>

#include "nonkitts.h"
#include "nonkitts_stream.h"
#include "g2p.h"
#include "jdict.h"
#include "nonki_kanji.h"
#include "nonki_pcm.h"
#include "mora_f0.h"
#include "nonki_console.h"
#include "en_front.h"
#include "nk_sing.h"

#ifndef NONKI_ARENA_BYTES
#error "NONKI_ARENA_BYTES は build.sh が -D で渡す（v5 の firmware は 174080）"
#endif
#ifndef NONKI_S_V
#error "NONKI_S_V は build.sh が -D で渡す（v5 は 1.04f）"
#endif
#if !defined(NONKI_INT8_ACT) || !NONKI_INT8_ACT
#error "このデモは W8A8（-DNONKI_INT8_ACT=1）だけ"
#endif

/* 受け付ける ids の上限（`main.c` の同名 #define の写し。学習分布の上限 D-017） */
#define NONKI_MAX_IDS 350
#define NONKI_WEB_TEXT_MAX NONKI_CONSOLE_LINE_MAX
#define NONKI_WEB_IDS_CAP (2 * NONKI_WEB_TEXT_MAX + 3)
#define NONKI_WEB_MAX_VOICES 32

/* 漢字経路の作業領域が arena に収まるかをコンパイル時に検査する（`web/nonki_web.c` と同じ式。
 * 負のサイズの配列で止まる）。web は LABEL_IDS_EXTERNAL_SCRATCH を定義しない前提。 */
typedef char nonki_web5_arena_holds_kanji[(NONKI_ARENA_BYTES >= NONKI_KANJI_WORKBYTES) ? 1 : -1];
#if defined(LABEL_IDS_EXTERNAL_SCRATCH) && LABEL_IDS_EXTERNAL_SCRATCH
#error "web ビルドは LABEL_IDS_EXTERNAL_SCRATCH を定義しない前提"
#endif

#define W5_OK            0
#define W5_ERR_ARG      (-1)
#define W5_ERR_ALIGN    (-2)
#define W5_ERR_MODEL    (-3)
#define W5_ERR_LANE     (-4)
#define W5_ERR_DICT     (-5)
#define W5_ERR_NOINIT   (-6)
#define W5_ERR_EMPTY    (-7)
#define W5_ERR_TOO_LONG (-8)
#define W5_ERR_REJECT   (-9)
#define W5_ERR_G2P     (-10)
#define W5_ERR_KANJI   (-11)
#define W5_ERR_NODICT  (-12)
#define W5_ERR_SYNTH   (-13)
#define W5_ERR_ARENA   (-14)
#define W5_ERR_OOM     (-15)
#define W5_ERR_NUL     (-16)
#define W5_ERR_USER    (-17)   /* ユーザー辞書が開けない */
#define W5_ERR_VOICE   (-18)   /* 声の番号が範囲外 / 声が無い */

#define W5_ERR_SONG    (-19)   /* 曲が読めない / 曲と声の言語が違う */

#define NONKI_WEB_SONG_MAX_S 600   /* 1 曲の長さの上限（秒）。PCM の確保の大きさを 32 bit に収める */
#define NONKI_WEB_IDS_FRAME_ONLY 3

/* --- 状態 ----------------------------------------------------------------- */
static __attribute__((aligned(16))) uint8_t g_arena[NONKI_ARENA_BYTES];
static int32_t g_ids[NONKI_WEB_IDS_CAP];
static char    g_text[NONKI_WEB_TEXT_MAX + 1];
static float   g_chunk[NONKI_CHUNK * NONKI_HOP];

static jdict_t g_dict;
static int     g_dict_ok;
static en_dict_t g_en_dict;                 /* 英語の声（語彙 85）の辞書と G2P */
static en_g2p_t  g_en_g2p;
static int       g_en_ok;
static int     g_ready;                     /* init が成功した */
static float  *g_head_ext;                  /* NONKI_HEAD_EXT=1 の o1539（arena の外） */
/* DLS-474: 記号ごとの文の情報の列（`main.c` の g_pf / g_pf_n と同じ役。漢字経路が g_ids と一緒に書く。
 * g_pf_n = その ids の数、0 = 列なし〔かな経路・ids を直接入れた・列を使わない重み〕）。arena の外 */
static uint8_t g_pf[NONKI_WEB_IDS_CAP * NONKI_PF_NCOL];
static int32_t g_pf_n;
static int     g_pf_ok;                     /* 直前の漢字経路で列が付いた（0 = モーラの数が合わず全部 0 / 列を作っていない） */
/* DLS-642: 拍の高低の符号（main.c の g_pitch / g_pitch_n と同じ役。ユーザー辞書の行の 5 列目。g_pitch_n = 0 は列なし） */
static uint8_t g_pitch[NONKI_WEB_IDS_CAP];
static int32_t g_pitch_n;
static int     g_pitch_ok;                  /* nonki_kanji_to_ids_pfp の *pitch_ok（当てた語の数 / 0 / -1） */
static void   *g_pred_scratch;              /* DLS-477: 採る形の予測器の作業領域（arena の外） */

typedef struct {
    nonki_weights w;
    jdict_t      ud;
    int          ud_ok;
    float        gain;
    float        f0sd;       /* 保存だけ。今回は高さを変えない（shift 0） */
    int          used;
} voice_t;
static voice_t g_voice[NONKI_WEB_MAX_VOICES];
static int     g_cur = -1;

static float      *g_pcm;
static size_t      g_pcm_cap;
static int32_t     g_n_samples;
static int32_t     g_n_ids;
static const char *g_route = "";
static int32_t     g_arena_used;
static char        g_msg[512];

static void msg_clear(void) { g_msg[0] = '\0'; }
static void msg_set(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt); vsnprintf(g_msg, sizeof g_msg, fmt, ap); va_end(ap);
}
static void msg_add(const char *fmt, ...) {
    const size_t n = strlen(g_msg);
    if (n + 1 >= sizeof g_msg) return;
    va_list ap; va_start(ap, fmt); vsnprintf(g_msg + n, sizeof g_msg - n, fmt, ap); va_end(ap);
}
static void msg_add_reject_char(const char *text, size_t nbytes, int32_t err_byte) {
    if (err_byte < 0 || (size_t)err_byte >= nbytes) return;
    char ch[8] = {0};
    size_t k = 0;
    for (size_t i = (size_t)err_byte; i < nbytes && k < 4; ++i, ++k) {
        ch[k] = text[i];
        if (k > 0 && ((unsigned char)text[i] & 0xC0u) != 0x80u) { ch[k] = '\0'; break; }
    }
    msg_add("  受け付けない文字: \"%s\"（%d バイト目）", ch, (int)err_byte);
}

/* --- 16 バイト境界のバッファ（emcc の malloc は 8 B 境界しか返さない）------- */
EMSCRIPTEN_KEEPALIVE
void *nonki_web5_alloc(int nbytes) {
    if (nbytes <= 0) return NULL;
    const size_t n = ((size_t)nbytes + 15u) & ~(size_t)15u;
    void *p = aligned_alloc(16, n);
    if (!p) return NULL;
    if (((uintptr_t)p & 15u) != 0u) { free(p); return NULL; }
    return p;
}

/* --- 起動時に 1 回 -------------------------------------------------------- */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_init(void) {
    msg_clear();
    if (g_ready) return W5_OK;
    if (NONKI_WEB_IDS_CAP < nonki_g2p_capacity(NONKI_WEB_TEXT_MAX)) {
        msg_set("NONKI_WEB_IDS_CAP が nonki_g2p_capacity() より小さい（csrc/g2p.c とずれている）");
        return W5_ERR_ARG;
    }
#if defined(NONKI_HEAD_EXT) && NONKI_HEAD_EXT
    /* hout の出力 o1539 は arena の外（firmware は PSRAM）。init より前に 1 回渡す */
    {
        const size_t hb = nonki_stream_head_ext_bytes();
        g_head_ext = (float *)nonki_web5_alloc((int)hb);
        if (!g_head_ext) { msg_set("hout の出力 %u B を確保できない", (unsigned)hb); return W5_ERR_OOM; }
        nonki_stream_set_head_ext(g_head_ext, hb);
    }
#endif
    /* DLS-477: 採る形の予測器の作業領域は arena の外（firmware と同じ大きさ。合成の arena は 174080 B のまま） */
    {
        const size_t pn = nonki_mora_f0_scratch_bytes(NONKI_MAX_IDS, 1);
        g_pred_scratch = nonki_web5_alloc((int)pn);
        if (!g_pred_scratch) { msg_set("予測器の作業領域 %u B を確保できない", (unsigned)pn); return W5_ERR_OOM; }
        nonki_mora_f0_set_scratch(g_pred_scratch, pn);
    }
    g_ready = 1;
    return W5_OK;
}

/* 日本語の辞書（K1D1）。日本語の声を足す前に 1 回 */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_load_dict(const void *dict, int dict_len) {
    msg_clear();
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    if (g_dict_ok) return W5_OK;
    if (!dict || dict_len <= 0) { msg_set("辞書が渡されていない"); return W5_ERR_ARG; }
    if (((uintptr_t)dict & 15u) != 0u) { msg_set("辞書が 16 バイト境界に無い。**nonki_web5_alloc() で取ること**"); return W5_ERR_ALIGN; }
    if (jdict_open(&g_dict, (const uint8_t *)dict, (size_t)dict_len) != 0) { msg_set("辞書 blob を開けない（%d B）", dict_len); return W5_ERR_DICT; }
    if (!nonki_kanji_init()) { msg_set("漢字経路の初期化に失敗した"); return W5_ERR_DICT; }
    g_dict_ok = 1;
    return W5_OK;
}

/* 英語の辞書 + G2P のイメージ（"NKEN"。端末の dict 区画に書くものと同じ。形は esp32/main/nonki_en.c）。英語の声を足す前に 1 回 */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_load_en(const uint8_t *img, int len) {
    msg_clear();
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    if (g_en_ok) return W5_OK;
    if (!img || len < 128 || ((uintptr_t)img & 15u) != 0u || memcmp(img, "NKEN\x01\x00\x80\x00", 8) != 0) {
        msg_set("英語の辞書のイメージを開けない（%d B）", len);
        return W5_ERR_DICT;
    }
    uint32_t h[4];
    memcpy(h, img + 8, 8); memcpy(h + 2, img + 48, 8);
    for (int k = 0; k < 4; k += 2)
        if (h[k] < 128 || (h[k] & 15u) || h[k] > (uint32_t)len || h[k + 1] > (uint32_t)len - h[k]) { msg_set("英語の辞書の見出しが壊れている"); return W5_ERR_DICT; }
    if (en_dict_open(&g_en_dict, img + h[0], h[1]) != EN_FRONT_OK || en_g2p_open(&g_en_g2p, img + h[2], h[3]) != EN_FRONT_OK) {
        msg_set("英語の辞書か G2P の形が違う");
        return W5_ERR_DICT;
    }
    g_en_ok = 1;
    return W5_OK;
}

/* --- 声を足す --------------------------------------------------------------
 * `ud` は NULL / 0 でもよい（ユーザー辞書なし）。戻り値 = 声の番号（0 起点）/ 負 = エラー */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_add_voice(const void *model, int model_len, const void *ud, int ud_len,
                        double gain, double f0sd) {
    msg_clear();
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    int slot = -1;
    for (int i = 0; i < NONKI_WEB_MAX_VOICES; ++i) if (!g_voice[i].used) { slot = i; break; }
    if (slot < 0) { msg_set("声は %d 本まで", NONKI_WEB_MAX_VOICES); return W5_ERR_VOICE; }
    if (!model || model_len <= 0) { msg_set("重み blob が渡されていない"); return W5_ERR_ARG; }
    if (((uintptr_t)model & 15u) != 0u) {
        msg_set("重み blob が 16 バイト境界に無い。**nonki_web5_alloc() で取ること**");
        return W5_ERR_ALIGN;
    }
    voice_t *v = &g_voice[slot];
    memset(v, 0, sizeof *v);
    nonki_status s = nonki_weights_open(&v->w, model, (size_t)model_len);
    if (s != NONKI_OK) {
        msg_set("重み blob を開けない: %s（%d B）", nonki_strerror(s), model_len);
        return W5_ERR_MODEL;
    }
    /* W8A8 で fp32 blob を渡しても黙って動く（int8 経路が 1 度も走らない）。int8 blob だけが `<name>.scale` を持つ */
    {
        uint32_t dt = 0, d[4] = {0};
        uint64_t nb = 0;
        if (!nonki_tensor(&v->w, "duration.blocks.0.c1.weight.scale", &dt, d, &nb)) {
            msg_set("W8A8 なのに **fp32 blob** が渡された。int8 blob（model-int8.bin）を渡すこと");
            return W5_ERR_LANE;
        }
    }
    const int en = nonki_weights_vocab(&v->w) == NONKI_VOCAB_EN;
    if (en ? !g_en_ok : !g_dict_ok) { msg_set(en ? "英語の辞書を先に読み込むこと" : "日本語の辞書を先に読み込むこと"); return W5_ERR_NODICT; }
    if (ud && ud_len > 0) {
        if (((uintptr_t)ud & 15u) != 0u) {
            msg_set("ユーザー辞書が 16 バイト境界に無い。**nonki_web5_alloc() で取ること**");
            return W5_ERR_ALIGN;
        }
        int r = jdict_open_user(&v->ud, (const uint8_t *)ud, (size_t)ud_len, &g_dict);
        if (r != 0) { msg_set("ユーザー辞書を開けない（%d B / rc %d）", ud_len, r); return W5_ERR_USER; }
        v->ud_ok = 1;
    }
    v->gain = (float)gain;
    v->f0sd = (float)f0sd;
    v->used = 1;
    if (g_cur < 0) g_cur = slot;
    return slot;
}

EMSCRIPTEN_KEEPALIVE
int nonki_web5_select_voice(int i) {
    msg_clear();
    if (i < 0 || i >= NONKI_WEB_MAX_VOICES || !g_voice[i].used) {
        msg_set("声 %d は無い", i);
        return W5_ERR_VOICE;
    }
    g_cur = i;
    return W5_OK;
}

/* --- 文 → ids（`speak_auto` と同じ順序）------------------------------------- */
static int text_to_ids(const char *text, int nbytes) {
    g_n_ids = 0; g_route = "";
    g_pf_n = 0; g_pf_ok = 0;            /* 列は漢字経路が成功したときだけ付く（かな経路は列を作らない） */
    g_pitch_n = 0; g_pitch_ok = 0;
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    if (g_cur < 0 || !g_voice[g_cur].used) { msg_set("声が選ばれていない"); return W5_ERR_VOICE; }
    if (!text || nbytes < 0) { msg_set("引数が不正"); return W5_ERR_ARG; }
    if (nbytes == 0) {
        msg_set("空行。漢字かな交じり文を入力すること（例: 今日は良い天気ですね。）");
        return W5_ERR_EMPTY;
    }
    if (nbytes > NONKI_WEB_TEXT_MAX) {
        msg_set("入力が %d B で上限 %d B を超えた。**行ごと拒否した**（切り詰めていない）。短く区切ること",
                nbytes, (int)NONKI_WEB_TEXT_MAX);
        return W5_ERR_TOO_LONG;
    }
    const size_t n = (size_t)nbytes;
    {
        const void *z = memchr(text, 0, n);
        if (z != NULL) {
            msg_set("入力の %d バイト目に NUL がある（全 %d B）。**喋らない**",
                    (int)((const char *)z - text), nbytes);
            return W5_ERR_NUL;
        }
    }
    /* 下流の question_type() は strlen を見るので、必ず写して NUL 終端してから渡す */
    memcpy(g_text, text, n);
    g_text[n] = '\0';

    if (nonki_weights_vocab(&g_voice[g_cur].w) == NONKI_VOCAB_EN) {   /* 英語の声（端末の speak_en と同じ） */
        int32_t en_n = 0;
        g_route = "英語";
        const int rc = (int)en_text_to_ids(&g_en_dict, &g_en_g2p, g_text, n, g_ids, NONKI_WEB_IDS_CAP, &en_n, NULL);
        if (rc != EN_FRONT_OK) { msg_set("英語の前処理に失敗した（%d）", rc); return W5_ERR_G2P; }
        if (en_n <= NONKI_WEB_IDS_FRAME_ONLY) { msg_set("読める英単語がありません。英語の声には英文を入力してください。"); return W5_ERR_REJECT; }
        if (en_n > NONKI_MAX_IDS) { msg_set("ids が %d 個で上限 %d を超えた。**喋らない**（短く区切ること）", (int)en_n, (int)NONKI_MAX_IDS); return W5_ERR_TOO_LONG; }
        g_n_ids = en_n;
        return W5_OK;
    }

    nonki_g2p_status why = NONKI_G2P_OK;
    int32_t err_byte = -1;
    const nonki_g2p_route route = nonki_g2p_classify(g_text, n, &why, &err_byte);
    g_route = nonki_g2p_route_name(route);

    int32_t n_ids = 0;
    int n_tok = -1;
    voice_t *v = &g_voice[g_cur];

    if (route == NONKI_G2P_ROUTE_KANA) {
        nonki_g2p_info gi;
        const nonki_g2p_status gs = nonki_g2p(g_text, n, g_ids, NONKI_WEB_IDS_CAP, &n_ids, &gi);
        if (gs != NONKI_G2P_OK) {
            msg_set("G2P 失敗: %s（%d バイト目）", nonki_g2p_strerror(gs), (int)gi.err_byte);
            if (gs == NONKI_G2P_ERR_UNKNOWN) msg_add_reject_char(g_text, n, gi.err_byte);
            return W5_ERR_G2P;
        }
        if (gi.n_dropped_long > 0 || gi.n_dropped_devoice > 0)
            msg_set("⚠️ 黙って落ちた: ー %d 個 / ° %d 個（直前が平母音でないと効かない規約）",
                    (int)gi.n_dropped_long, (int)gi.n_dropped_devoice);
    } else if (route == NONKI_G2P_ROUTE_DICT) {
        if (!g_dict_ok) { msg_set("辞書が開けていない"); return W5_ERR_NODICT; }
        n_tok = 0;
        /* firmware の speak_kanji と同じ: opts は重みの語彙で決まる。ユーザー辞書は声ごと */
        const unsigned kj_opts = nonki_kanji_opts_for_vocab(nonki_weights_vocab(&v->w));
        /* DLS-474: 採る形の予測器の重みなら、辞書の素性から文の情報の列も作る（語彙は重みの blob から引く）。
         * pf == NULL のときは nonki_kanji_to_ids_opt と同じ（今の形の重みの ids は変わらない） */
        nonki_pf_vocab pf_vocab;
        const int use_pf = nonki_mora_f0_gru(&v->w);
        int pf_ok = 0, pitch_ok = 0;
        if (use_pf) (void)nonki_mora_f0_vocab(&v->w, &pf_vocab);
        const nonki_kanji_status ks =
            nonki_kanji_to_ids_pfp(&g_dict, v->ud_ok ? &v->ud : NULL, g_text, n,
                                 g_arena, NONKI_ARENA_BYTES,
                                 g_ids, NONKI_WEB_IDS_CAP, &n_ids, &n_tok, kj_opts,
                                 use_pf ? &pf_vocab : NULL, use_pf ? g_pf : NULL, &pf_ok,
                                 v->ud_ok ? g_pitch : NULL, &pitch_ok);
        if (ks != NONKI_KANJI_OK) {
            msg_set("漢字 G2P 失敗: %s", nonki_kanji_strerror(ks));
            return W5_ERR_KANJI;
        }
        if (use_pf) { g_pf_n = n_ids; g_pf_ok = pf_ok; }
        g_pitch_ok = pitch_ok;
        if (pitch_ok > 0) g_pitch_n = n_ids;   /* DLS-642: 高低を当てた語があるときだけ渡す */
    } else {
        if (why == NONKI_G2P_ERR_UTF8) {
            msg_set("不正な UTF-8（%d バイト目）。UTF-8 しか受けない", (int)err_byte);
            return W5_ERR_REJECT;
        }
        msg_set("かな中間表現として読めないのに、中間表現の記号（[ ] # ° _ ^ $ ? ?! ?. ?~）が混じっている。**喋らない**。");
        msg_add_reject_char(g_text, n, err_byte);
        return W5_ERR_REJECT;
    }

    if (n_ids <= NONKI_WEB_IDS_FRAME_ONLY) {
        msg_add("%s⚠️ 音素が 1 つも出なかった（ids は ^ _ $ の %d 個だけ）。**入力が丸ごと落ちている。** "
                "ほぼ無音が出るが、これは合成結果ではない", g_msg[0] ? " / " : "", (int)n_ids);
        if (n_tok >= 0) msg_add("。辞書経路は形態素 %d 個に切ったが、読みのある語が 1 つも無かった", n_tok);
    }
    if (n_ids > NONKI_MAX_IDS) {
        msg_set("ids が %d 個で上限 %d を超えた。**喋らない**（短く区切ること）", (int)n_ids, (int)NONKI_MAX_IDS);
        return W5_ERR_TOO_LONG;
    }
    g_n_ids = n_ids;
    return W5_OK;
}

/* --- 合成本体（`main.c` の synth_once の順序）------------------------------- */
static int synth_once(const int32_t *ids, int32_t n_ids) {
    voice_t *v = &g_voice[g_cur];
    const nonki_weights *w = &v->w;

    nonki_pcm_reset();
    g_n_samples = 0;
    /* voice_pre_apply と同じ。nonki_stream_init の前（予測器が init の中で走る） */
    nonki_mora_f0_set_shift(0.0f);
    nonki_pcm_set_gain(v->gain);
    /* DLS-474: g_ids と一緒に作った列だけを渡す（init の中の予測器が 1 回使って外す。それ以外は全部 0 = 情報なし） */
    if (ids == g_ids && g_pf_n == n_ids && n_ids > 0 && nonki_mora_f0_gru(w)) nonki_mora_f0_set_feats(g_pf, (int)n_ids);
    else nonki_mora_f0_set_feats(NULL, 0);
    if (ids == g_ids && g_pitch_n == n_ids && n_ids > 0) nonki_mora_f0_set_pitch(g_pitch, (int)n_ids);   /* DLS-642 */
    else nonki_mora_f0_set_pitch(NULL, 0);

    nonki_arena a;
    /* G2P が先、arena の巻き戻しが後（漢字経路の作業領域と arena は同じメモリ） */
    nonki_arena_init(&a, g_arena, NONKI_ARENA_BYTES);

    nonki_stream st;
    nonki_status s = nonki_stream_init_bf(&st, w, &a, ids, n_ids, (float)NONKI_S_V, NULL);
    if (s != NONKI_OK) {
        msg_set("nonki_stream_init: %s（%d ids）", nonki_strerror(s), (int)n_ids);
        return W5_ERR_SYNTH;
    }
    {   /* 疑問文の文末の上がり。端末の既定（main.c の qrise_apply。+4 半音・+7 dB）と同じ値 */
        const nonki_qrise q = {4.0f, 1, 1.0f, 7.0f};
        if (nonki_stream_set_qrise(&st, &q) != NONKI_OK) { msg_set("疑問文の上がりを設定できない"); return W5_ERR_SYNTH; }
    }
    {
        const size_t used_expect = nonki_stream_arena_used_ex(n_ids, nonki_stream_gd_flags(w, NULL));
        if (a.used != used_expect) {
            msg_set("nonki_stream_init は OK を返したが a.used が %u B（期待 %u B）。確保が黙って失敗している",
                    (unsigned)a.used, (unsigned)used_expect);
            return W5_ERR_ARENA;
        }
        g_arena_used = (int32_t)a.used;
    }

    const size_t need = (size_t)st.n_frames * NONKI_HOP;
    if (need > g_pcm_cap) {
        float *p = (float *)nonki_web5_alloc((int)(need * sizeof(float)));
        if (!p) { msg_set("PCM バッファ %u sample を確保できない", (unsigned)need); return W5_ERR_OOM; }
        free(g_pcm);
        g_pcm = p;
        g_pcm_cap = need;
    }

    size_t total = 0;
    const float gain = nonki_pcm_get_gain();
    for (;;) {
        int32_t n = 0;
        s = nonki_stream_pull(&st, g_chunk, &n);
        if (s != NONKI_OK) {
            msg_set("nonki_stream_pull: %s（%u sample まで）", nonki_strerror(s), (unsigned)total);
            return W5_ERR_SYNTH;
        }
        if (n <= 0) break;
        const size_t k = (size_t)n * NONKI_HOP;
        if (total + k > g_pcm_cap) {
            msg_set("PCM が溢れた（%u + %u > 容量 %u sample）", (unsigned)total, (unsigned)k, (unsigned)g_pcm_cap);
            return W5_ERR_SYNTH;
        }
        /* 統計は nonki_pcm.c に任せる（gain はその中で掛かる）。再生バッファは同じ x に gain を掛けて軟リミッタを通す */
        for (size_t i = 0; i < k; ++i) {
            const float x = g_chunk[i];
            (void)nonki_f32_to_i16(x);
            const float xg = (gain != 1.0f) ? x * gain : x;
            const float y = nonki_soft_limit(xg);
            g_pcm[total + i] = y > 1.0f ? 1.0f : (y < -1.0f ? -1.0f : y);
        }
        total += k;
    }
    g_n_samples = (int32_t)total;

    if (nonki_pcm_limit_count() > 0)
        msg_add("%s軟リミッタ %u sample", g_msg[0] ? " / " : "", (unsigned)nonki_pcm_limit_count());
    if (nonki_pcm_clip_count() > 0)
        msg_add("%s⚠️ int16 に直すと %u sample がクリップする", g_msg[0] ? " / " : "", (unsigned)nonki_pcm_clip_count());
    return W5_OK;
}

EMSCRIPTEN_KEEPALIVE
int nonki_web5_synth(const char *text, int nbytes) {
    msg_clear();
    g_n_samples = 0; g_arena_used = 0;
    int rc = text_to_ids(text, nbytes);
    if (rc != W5_OK) return rc;
    return synth_once(g_ids, g_n_ids);
}

/* --- 歌 --------------------------------------------------------------------
 * 曲のテキスト（js/songs/、書式は csrc/nk_sing.h）を、選んだ声で句ごとに合成して 1 曲の PCM に並べる。
 * 計画（長さ・高さ）と音量の補正は nk_sing.c がやる。頭に 0.5 秒の無音を置く（最初の子音は拍より前に出るため）。
 * ids（nonki_web5_ids / n_ids）と PCM の統計は文の合成だけのもので、歌の後は 0 */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_sing(const char *score, double slope, double icpt, int hold, int key) {
    static nk_sing_song song;
    static nk_sing_work work;
    static nk_sing_hist hist;
    static int32_t ids[NK_SING_MAX_IDS];
    const nk_sing_voice base = NK_SING_VOICE_FEMALE2PF;
    const nk_sing_voice sv = {(float)slope, (float)icpt, hold, 1, 1, key};
    char err[128] = "";

    msg_clear();
    g_n_samples = 0; g_arena_used = 0; g_n_ids = 0; g_route = "歌";
    g_pf_n = 0; g_pf_ok = 0; g_pitch_n = 0; g_pitch_ok = 0;
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    if (g_cur < 0 || !g_voice[g_cur].used) { msg_set("声が選ばれていない"); return W5_ERR_VOICE; }
    if (!score) { msg_set("曲が渡されていない"); return W5_ERR_ARG; }
    const voice_t *v = &g_voice[g_cur];
    if (nk_sing_parse(score, base.key, &song, err, sizeof err) != 0) { msg_set("曲が読めない: %s", err); return W5_ERR_SONG; }
    if (nk_sing_check_weights(&song, &v->w) != 0) { msg_set("曲と声の言語が違う"); return W5_ERR_SONG; }
    if (!(song.total_s > 0.0f && song.total_s <= (float)NONKI_WEB_SONG_MAX_S)) { msg_set("曲が長すぎる（%d 秒まで）", NONKI_WEB_SONG_MAX_S); return W5_ERR_SONG; }
    nk_sing_adapt_voice(&song, &sv);

    const long lead_in = NONKI_SR / 2;
    const size_t total = (size_t)((double)song.total_s * NONKI_SR) + NONKI_SR + (size_t)lead_in;
    if (total > g_pcm_cap) {
        float *p = (float *)nonki_web5_alloc((int)(total * sizeof(float)));
        if (!p) { msg_set("PCM バッファ %u sample を確保できない", (unsigned)total); return W5_ERR_OOM; }
        free(g_pcm);
        g_pcm = p;
        g_pcm_cap = total;
    }
    memset(g_pcm, 0, total * sizeof(float));

    hist.n = 0;
    nonki_pcm_set_gain(v->gain);
    nonki_mora_f0_set_shift(0.0f);
    for (int k = 0; k < song.n_phrases; ++k) {
        const char *kana = song.text + song.phrase[k].text_off;
        int32_t n_ids = 0;
        const int bad = song.lang == NK_SING_LANG_EN
            ? nk_sing_phrase_ids(&song, k, ids, NK_SING_MAX_IDS, &n_ids) != 0
            : nonki_g2p(kana, strlen(kana), ids, NK_SING_MAX_IDS, &n_ids, NULL) != NONKI_G2P_OK;
        if (bad) { msg_set("歌詞を読めない（%d 句目）", k + 1); return W5_ERR_SONG; }
        nonki_mora_f0_set_feats(NULL, 0);
        nonki_mora_f0_set_pitch(NULL, 0);
        nonki_pcm_reset();

        nonki_arena a;
        nonki_arena_init(&a, g_arena, NONKI_ARENA_BYTES);
        nonki_stream st;
        nk_sing_arm(&work, &song, k, &sv);
        nonki_status s = nonki_stream_init_sing(&st, &v->w, &a, ids, n_ids, (float)NONKI_S_V, NULL, &work.ctl);
        if (s != NONKI_OK || work.status != 0) {
            msg_set("%d 句目を歌えない: %s（計画 %d、%d ids）", k + 1, nonki_strerror(s), work.status, (int)n_ids);
            return W5_ERR_SYNTH;
        }
        if ((int32_t)a.used > g_arena_used) g_arena_used = (int32_t)a.used;

        const size_t cap = (size_t)st.n_frames * NONKI_HOP;
        int16_t *pcm = (int16_t *)malloc(cap * sizeof(int16_t));
        if (!pcm) { msg_set("句の PCM %u sample を確保できない", (unsigned)cap); return W5_ERR_OOM; }
        size_t np = 0;
        nk_sing_level_begin(&work);
        for (;;) {
            int32_t n = 0;
            s = nonki_stream_pull(&st, g_chunk, &n);
            if (s != NONKI_OK || n <= 0) break;
            const size_t m = (size_t)n * NONKI_HOP;
            if (np + m > cap) { s = NONKI_ERR_SHAPE; break; }
            for (size_t i = 0; i < m; ++i) pcm[np + i] = nonki_f32_to_i16(g_chunk[i]);
            np += m;
            (void)nk_sing_level_feed(&work, &hist, pcm, np, 0);
        }
        if (s != NONKI_OK) {
            free(pcm);
            msg_set("%d 句目の合成に失敗した: %s", k + 1, nonki_strerror(s));
            return W5_ERR_SYNTH;
        }
        (void)nk_sing_level_feed(&work, &hist, pcm, np, 1);
        const long at = lround(((double)work.u[0].t0 - (double)work.lead * NONKI_HOP / NONKI_SR) * NONKI_SR) + lead_in;
        for (size_t i = 0; i < np; ++i) {   /* 前の句の終わりと次の句の頭の子音は重なりうるので足す */
            const long j = at + (long)i;
            if (j < 0 || (size_t)j >= total) continue;
            const float y = g_pcm[j] + (float)pcm[i] / 32768.0f;
            g_pcm[j] = y > 1.0f ? 1.0f : (y < -1.0f ? -1.0f : y);
        }
        free(pcm);
    }
    nonki_pcm_reset();
    g_n_samples = (int32_t)total;
    return W5_OK;
}

/* 検査用: ids を直接入れて合成する（`ids` は int32 の配列を指す wasm のポインタ） */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_synth_ids(const int32_t *ids, int n) {
    msg_clear();
    g_n_samples = 0; g_arena_used = 0; g_n_ids = 0; g_route = "ids";
    g_pf_n = 0; g_pf_ok = 0;            /* ids を直接入れたときは列なし（前の文の列を使わない） */
    g_pitch_n = 0; g_pitch_ok = 0;
    if (!g_ready) { msg_set("nonki_web5_init() が済んでいない"); return W5_ERR_NOINIT; }
    if (g_cur < 0 || !g_voice[g_cur].used) { msg_set("声が選ばれていない"); return W5_ERR_VOICE; }
    if (!ids || n <= 0 || n > NONKI_MAX_IDS) { msg_set("ids の個数 %d が範囲外（1..%d）", n, (int)NONKI_MAX_IDS); return W5_ERR_ARG; }
    memcpy(g_ids, ids, (size_t)n * sizeof(int32_t));   /* 合成が arena を使っても入力が消えない所へ */
    g_n_ids = n;
    return synth_once(g_ids, n);
}

/* 検査用: 文 → ids だけ（合成しない）。戻り値 = ids の個数 / 負 = エラー。ids は `nonki_web5_ids()` */
EMSCRIPTEN_KEEPALIVE
int nonki_web5_ids_of(const char *text, int nbytes) {
    msg_clear();
    int rc = text_to_ids(text, nbytes);
    if (rc != W5_OK) return rc;
    return (int)g_n_ids;
}

/* --- 直前の結果 ------------------------------------------------------------ */
EMSCRIPTEN_KEEPALIVE const float   *nonki_web5_pcm(void)         { return g_pcm; }
EMSCRIPTEN_KEEPALIVE const int32_t *nonki_web5_ids(void)         { return g_ids; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_n_samples(void)   { return (int)g_n_samples; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_n_ids(void)       { return (int)g_n_ids; }
/* 検査用: 直前の文の列（[n_ids][NONKI_PF_NCOL]。pf_n = 0 なら列なし）と、列が付いたか */
EMSCRIPTEN_KEEPALIVE const uint8_t *nonki_web5_pf(void)          { return g_pf; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_pf_n(void)        { return (int)g_pf_n; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_pf_ok(void)       { return g_pf_ok; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_pf_ncol(void)     { return NONKI_PF_NCOL; }
/* 検査用: 直前の文の拍の高低の符号（[n_ids]。pitch_n = 0 なら列なし）と、当てた語の数（DLS-642） */
EMSCRIPTEN_KEEPALIVE const uint8_t *nonki_web5_pitch(void)       { return g_pitch; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_pitch_n(void)     { return (int)g_pitch_n; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_pitch_ok(void)    { return g_pitch_ok; }
EMSCRIPTEN_KEEPALIVE const char    *nonki_web5_route(void)       { return g_route; }
EMSCRIPTEN_KEEPALIVE const char    *nonki_web5_message(void)     { return g_msg; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_arena_used(void)  { return (int)g_arena_used; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_arena_bytes(void) { return (int)NONKI_ARENA_BYTES; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_sample_rate(void) { return NONKI_SR; }
EMSCRIPTEN_KEEPALIVE int            nonki_web5_n_voices(void) {
    int c = 0; for (int i = 0; i < NONKI_WEB_MAX_VOICES; ++i) c += g_voice[i].used; return c;
}
/* int16 化した PCM の統計（nonki_pcm.c。ネイティブの tail_synth と同じ関数が数えた値）。
 * sqsum は 2^53 未満（~1e5 sample × 1e9）なので double で正確 */
EMSCRIPTEN_KEEPALIVE int    nonki_web5_absmax(void)  { return (int)nonki_pcm_absmax(); }
EMSCRIPTEN_KEEPALIVE double nonki_web5_sqsum(void)   { return (double)nonki_pcm_sqsum(); }
EMSCRIPTEN_KEEPALIVE unsigned nonki_web5_fnv_hi(void) { return (unsigned)(nonki_pcm_checksum() >> 32); }
EMSCRIPTEN_KEEPALIVE unsigned nonki_web5_fnv_lo(void) { return (unsigned)(nonki_pcm_checksum() & 0xffffffffu); }
EMSCRIPTEN_KEEPALIVE unsigned nonki_web5_limited(void) { return (unsigned)nonki_pcm_limit_count(); }
EMSCRIPTEN_KEEPALIVE int    nonki_web5_lane(void)    { return 1; }   /* W8A8 */
EMSCRIPTEN_KEEPALIVE double nonki_web5_voice_gain(int i) {
    return (i >= 0 && i < NONKI_WEB_MAX_VOICES && g_voice[i].used) ? (double)g_voice[i].gain : -1.0;
}
