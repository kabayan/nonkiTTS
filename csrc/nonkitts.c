/* nonkiTTS 推論コア（C99 / 依存は libm のみ） */
#include "nonkitts.h"

#include "nonkitts_internal.h"
#include "mora_f0.h"
#include "pred_feats.h"
#include "nonki_prof.h"

#include "fft.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* 予測器の GRU の再帰重みを呼び出し側の領域（内部 SRAM）に借りる（`-DNONKI_GRU_RECURRENT_SRAM=1`。既定 0 = 借りない）。
 * 借りるのは int8 の重み（NONKI_INT8_ACT）のときだけ。確保関数は nonki_mora_f0_set_recurrent_allocator（mora_f0.h）で渡す。
 * ⚠️ 旗はコア（このファイル）と、setter を呼ぶ側（ESP32 の nk_tts.c など）の両方に渡すこと。コアだけに渡すと確保関数が
 *    渡されず従来のまま（PCM は同じ）、呼ぶ側だけに渡すと setter が無くリンクで止まる。
 * 旗が無ければこのファイルは今までと同じ（setter も無い）。 */
#if defined(NONKI_GRU_RECURRENT_SRAM) && NONKI_GRU_RECURRENT_SRAM
#define NONKI_GRU_SRAM 1                 /* setter を持つ */
#else
#define NONKI_GRU_SRAM 0
#endif
#if NONKI_GRU_SRAM && NONKI_INT8_ACT
#define NONKI_GRU_SRAM_USE 1             /* int8 の重みのとき、実際に借りる */
#include "nonkitts_int8.h"               /* NONKI_W_STRIDE（片方向の再帰重みの大きさ） */
#else
#define NONKI_GRU_SRAM_USE 0
#endif

/* ⚠️ **移植性。** `M_PI` は C99 の <math.h> に無い（POSIX の拡張）。
 * macOS では既定で見えるが、**Linux + glibc の厳密 `-std=c99` では見えない**。
 * `bench.c` と同じ形で自前に持つ（C-033 / CI が Linux で見つけた）。 */
#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define NAME_LEN 64
#define HDR_ENT  (NAME_LEN + 4 + 4 + 16 + 8 + 8)
#define ALIGN16(x) (((x) + 15u) & ~(size_t)15u)

/* --- 重みブロブ ---------------------------------------------------------- */

static uint32_t rd_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8)
         | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t rd_u64(const uint8_t *p) {
    return (uint64_t)rd_u32(p) | ((uint64_t)rd_u32(p + 4) << 32);
}

nonki_status nonki_weights_open(nonki_weights *w, const void *blob, size_t size) {
    const uint8_t *b = (const uint8_t *)blob;
    if (size < 16 || memcmp(b, "SAAN", 4) != 0) return NONKI_ERR_MAGIC;
    const uint32_t ver = rd_u32(b + 4);
    if (ver != 1u && ver != 2u) return NONKI_ERR_VERSION;
    w->base = b;
    w->size = size;
    w->version = ver;
    w->n_tensors = rd_u32(b + 8);
    w->alt = NULL;
    w->alt_off = 0;
    if (16u + (size_t)w->n_tensors * HDR_ENT > size) return NONKI_ERR_SHAPE;
    /* ⚠️ **v1 で int8（dtype 1）を持つ blob は拒む。** v1 の int8 conv 重みは [cout][cin][k]
     *    で、v2 のカーネルが [cout][k][cinp] として読むと**黙って別物の音**が出る
     *    （例外も NaN も出ない）。名前は同じなので nonki_w では区別できない。ここで止める。
     *    fp32 だけの v1（golden.bin / ids_heldout.bin）はレイアウトが変わっていないので通す。 */
    if (ver == 1u) {
        for (uint32_t i = 0; i < w->n_tensors; ++i) {
            const uint8_t *e = w->base + 16 + (size_t)i * HDR_ENT + NAME_LEN;
            if (rd_u32(e) == 1u) return NONKI_ERR_VERSION;
        }
    }
    return NONKI_OK;
}

const void *nonki_tensor(const nonki_weights *w, const char *name,
                        uint32_t *dtype, uint32_t dims[4], uint64_t *nbytes) {
    for (uint32_t i = 0; i < w->n_tensors; ++i) {
        const uint8_t *e = w->base + 16 + (size_t)i * HDR_ENT;
        if (strncmp((const char *)e, name, NAME_LEN) != 0) continue;
        /* 走査したヘッダのエントリ数（× HDR_ENT B が flash から読む量）。プロファイラ用 */
        NONKI_PROF_ADD(NONKI_PROF_LOOKUP, i + 1);
        const uint8_t *p = e + NAME_LEN;
        if (dtype) *dtype = rd_u32(p);
        if (dims) for (int k = 0; k < 4; ++k) dims[k] = rd_u32(p + 8 + 4 * k);
        uint64_t off = rd_u64(p + 24), nb = rd_u64(p + 32);
        if (off + nb > w->size) return NULL;
        if (nbytes) *nbytes = nb;
        if (w->alt && off >= w->alt_off) return w->alt + (off - w->alt_off);
        return w->base + off;
    }
    NONKI_PROF_ADD(NONKI_PROF_LOOKUP, w->n_tensors);
    return NULL;
}

nonki_status nonki_weights_set_alt(nonki_weights *w, const void *alt, uint64_t alt_off) {
    if (!alt) { w->alt = NULL; w->alt_off = 0; return NONKI_OK; }
    if (((uintptr_t)alt & 15u) != 0u || (alt_off & 15u) != 0u || alt_off > w->size)
        return NONKI_ERR_SHAPE;
    w->alt = (const uint8_t *)alt;
    w->alt_off = alt_off;
    return NONKI_OK;
}

int nonki_weights_vocab(const nonki_weights *w) {
    static const char *const names[2] = { "duration.emb.weight", "acoustic.emb.weight" };
    int v = NONKI_VOCAB_CAP + 1;
    for (int i = 0; i < 2; ++i) {
        uint32_t dt = 0, d[4] = {0, 0, 0, 0};
        uint64_t nb = 0;
        const void *p = nonki_tensor(w, names[i], &dt, d, &nb);
        if (!p || dt != 0u || d[0] < (uint32_t)NONKI_VOCAB || d[0] > (uint32_t)NONKI_VOCAB_CAP
            || d[1] == 0u || nb != (uint64_t)d[0] * d[1] * 4u) return NONKI_VOCAB;
        if ((int)d[0] < v) v = (int)d[0];
    }
    return v;
}

/* 名前を組み立てて fp32 テンソルを引く。**見つからなければ NULL** */
const float *nonki_tf(const nonki_weights *w, const char *fmt, ...) {
    char buf[NAME_LEN];
    va_list ap;
    NONKI_PROF_BEGIN(NONKI_PROF_LOOKUP);
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    {
        uint32_t dt;
        const void *p = nonki_tensor(w, buf, &dt, NULL, NULL);
        const float *r = (p && dt == 0) ? (const float *)p : NULL;
        NONKI_PROF_END(NONKI_PROF_LOOKUP);
        return r;
    }
}

/* --- arena --------------------------------------------------------------- */

void nonki_arena_init(nonki_arena *a, void *buf, size_t size) {
    a->buf = (uint8_t *)buf; a->size = size; a->used = 0; a->peak = 0;
    a->failed = 0;
}
/* ⚠️ `peak` は**戻さない**（発話をまたいだ高水位を測るため）。0 に戻すのは init。
 * `failed` は**戻す** — 次の発話は小さいかもしれない */
void nonki_arena_reset(nonki_arena *a) { a->used = 0; a->failed = 0; }

void *nonki_alloc(nonki_arena *a, size_t n) {
    size_t need = ALIGN16(n);
    /* ⚠️ **一度失敗したら以降すべて NULL を返す（粘着）。**
     * これが無いと「大きい確保だけ失敗して後続の小さい確保は成功する」ため、
     * 最後の 1 個しか NULL 検査していない呼び出し側で
     * **init が成功を返したまま NULL を抱える**（arena 175〜191 KB の 15 サイズで実測）。 */
    if (a->failed) return NULL;
    if (a->used + need > a->size) { a->failed = 1; return NULL; }
    void *p = a->buf + a->used;
    a->used += need;
    if (a->used > a->peak) a->peak = a->used;
    return p;
}

size_t nonki_arena_needed(int32_t n_ids) {
    /* 最悪ケース: 全トークンが上限 80 フレームまで伸びる */
    size_t T = (size_t)n_ids * NONKI_CLIP_HI;
    size_t S = T * NONKI_HOP;
    size_t s = 0;
    s += ALIGN16(sizeof(float) * (size_t)n_ids);            /* log_d */
    s += ALIGN16(sizeof(int32_t) * (size_t)n_ids);          /* d_hat */
    s += 2 * ALIGN16(sizeof(float) * NONKI_DUR_W * (size_t)n_ids);
    s += 2 * ALIGN16(sizeof(float) * NONKI_AC_W * (size_t)n_ids);
    s += 2 * ALIGN16(sizeof(float) * NONKI_AC_W * T);
    s += ALIGN16(sizeof(float) * NONKI_CDIM * T);            /* c */
    s += 2 * ALIGN16(sizeof(float) * NONKI_DEC_W * T);
    s += ALIGN16(sizeof(float) * NONKI_DEC_E * T);
    s += 3 * ALIGN16(sizeof(float) * NONKI_NBINS * T);       /* mag/cos/sin */
    s += ALIGN16(sizeof(float) * S);                        /* pcm */
    s += ALIGN16(sizeof(float) * NONKI_NFFT * 4);            /* iSTFT の作業 */
    /* W8A8（`-DNONKI_INT8_ACT=1`）のとき conv 1 本ぶんの activation 作業領域。
     * 使い終わりに arena へ返すので**同時に 1 本ぶんだけ**。最大は
     * `decoder.pw2`（cin=304）。W8A32（既定）では 0 が返る */
    s += nonki_act_scratch_needed(NONKI_DEC_E > NONKI_DEC_HEAD ? NONKI_DEC_E : NONKI_DEC_HEAD, (int)T);
#if NONKI_DEC_HEAD > 48
    /* G87（幅512）: hdown の出力 hr が 48 を超えた分。幅48の見積りは変えない */
    s += ALIGN16(sizeof(float) * (size_t)(NONKI_DEC_HEAD - 48) * T);
#endif
    return s + 4096;
}

/* --- 基本カーネル -------------------------------------------------------- */

/* y[o,t] = b[o] + Σ_i Σ_k W[o,i,k] · x[i, t + k - pad]  （ゼロパディング）
 *
 * S9（T2）: 出力の時刻 [t0, t1) だけを計算し、y は圧縮した [cout][t1 - t0] に書く。
 * ⚠️ **ループの順序（o / t を bias で初期化 / i 外側 / k 内側 / t 最内）と、各タップの
 *    有効範囲の取り方は [0, T) 版から 1 文字も変えていない。** 範囲は最内ループの上下限を
 *    [t0, t1) と交わすだけなので、出力要素ごとの積和順序は同じ = bit 同一
 *    （stream G2 多文が一括版との memcmp で守る。nonkitts_internal.h の説明）。 */
NONKI_INLINE void conv1d_r_impl(float *y, const float *x, const float *W, const float *b,
                               int cin, int cout, int ksz, int dil, int T, int t0, int t1) {
    const int pad = ksz / 2;
    const int Ty = t1 - t0;
    NONKI_PROF_BEGIN(NONKI_PROF_CONV32);
    for (int o = 0; o < cout; ++o) {
        float *yo = y + (size_t)o * Ty;
        const float bias = b ? b[o] : 0.0f;
        for (int t = 0; t < Ty; ++t) yo[t] = bias;
        for (int i = 0; i < cin; ++i) {
            const float *xi = x + (size_t)i * T;
            const float *wk = W + ((size_t)o * cin + i) * ksz;
            for (int k = 0; k < ksz; ++k) {
                const float wv = wk[k];
                if (wv == 0.0f) continue;
                const int sh = (k - pad) * dil;   /* dil = 1 は従来どおり。膨張畳み込み（GD）は tap 間隔 dil */
                int ta = sh < 0 ? -sh : 0;      /* このタップが [0, T) の中で有効な t */
                int tb = sh > 0 ? T - sh : T;
                if (ta < t0) ta = t0;           /* 出力範囲 [t0, t1) と交わす */
                if (tb > t1) tb = t1;
                for (int t = ta; t < tb; ++t) yo[t - t0] += wv * xi[t + sh];
            }
        }
    }
    NONKI_PROF_END(NONKI_PROF_CONV32);
    NONKI_PROF_ADD(NONKI_PROF_CONV32, (size_t)cout * cin * ksz * Ty);
}

void nonki_conv1d_r(float *y, const float *x, const float *W, const float *b,
                   int cin, int cout, int ksz, int T, int t0, int t1) {
    conv1d_r_impl(y, x, W, b, cin, cout, ksz, 1, T, t0, t1);
}

/* 膨張（dilation）つき。tap k は x[t + (k − pad)·dil] を読む（両端ゼロパディング。量は pad·dil）。
 * dil = 1 は `nonki_conv1d_r` と同じ関数・同じ引数。 */
void nonki_conv1d_rd(float *y, const float *x, const float *W, const float *b,
                    int cin, int cout, int ksz, int dil, int T, int t0, int t1) {
    conv1d_r_impl(y, x, W, b, cin, cout, ksz, dil, T, t0, t1);
}

void nonki_conv1d(float *y, const float *x, const float *W, const float *b,
                   int cin, int cout, int ksz, int T) {
    nonki_conv1d_r(y, x, W, b, cin, cout, ksz, T, 0, T);
}

/* depthwise: 出力チャネル o は入力チャネル o だけを見る（範囲の規則は nonki_conv1d_r と同じ） */
void nonki_dwconv1d_r(float *y, const float *x, const float *W,
                     int ch, int ksz, int T, int t0, int t1) {
    const int pad = ksz / 2;
    const int Ty = t1 - t0;
    NONKI_PROF_BEGIN(NONKI_PROF_CONV32);
    for (int o = 0; o < ch; ++o) {
        float *yo = y + (size_t)o * Ty;
        const float *xi = x + (size_t)o * T;
        const float *wk = W + (size_t)o * ksz;
        for (int t = 0; t < Ty; ++t) yo[t] = 0.0f;
        for (int k = 0; k < ksz; ++k) {
            const float wv = wk[k];
            const int sh = k - pad;
            int ta = sh < 0 ? -sh : 0;
            int tb = sh > 0 ? T - sh : T;
            if (ta < t0) ta = t0;
            if (tb > t1) tb = t1;
            for (int t = ta; t < tb; ++t) yo[t - t0] += wv * xi[t + sh];
        }
    }
    NONKI_PROF_END(NONKI_PROF_CONV32);
    NONKI_PROF_ADD(NONKI_PROF_CONV32, (size_t)ch * ksz * Ty);
}

void nonki_dwconv1d(float *y, const float *x, const float *W,
                     int ch, int ksz, int T) {
    nonki_dwconv1d_r(y, x, W, ch, ksz, T, 0, T);
}

/* PyTorch の LayerNorm は **チャネル方向**に正規化する（[B,T,C] の C）。
 * ここは [C,T] レイアウトなので、時刻ごとに C 本を見る。**軸を間違えると
 * 数値は出るが別物になる**（参照実装は h.transpose(1,2) して LayerNorm）
 *
 * ⚠️ **列を連続メモリに写してから計算する（T2 / S9 で入れた）。** 理由は「結果が T に
 *    依存してはいけない」から。以前は x[c*T + t] をストライド T で直接舐めていたが、
 *    clang（macOS / -O2）はこの c ループを **T == 1 のときだけ**ベクトル化し、その経路では
 *    `var += d*d` が fmul.4s + fadd（融合なし）、ストライド経路（T > 1）では fmadd（融合あり）
 *    になる。つまり**同じ列でも T=1 と T>1 で最終ビットが違った**（実測: 500 試行中 71 で 1 ulp）。
 *    S9 で token block の最終段が n2 = 1 列（1 チャンクが 1 トークンに収まるとき）になり、
 *    held-out 24 文中 2 文（#11 / #18。トークン長 13〜18 フレーム）だけ stream G2 が落ちた。
 *    連続の局所配列 `col` に写せばループの形が C だけで決まり、T（一括 n_frames / stream CH /
 *    token 1〜24）に依らず同じコード経路 = 同じ丸めになる。
 *    Xtensa（gcc、ベクトル化なし）では算術の並びが変わらないので QEMU の checksum は不変。
 *    `make -C csrc range` の G-LN がこの T 非依存を陽性対照つきで守る。
 * ⚠️ C は NONKI_LN_MAXC 以下（呼び出し側は NONKI_DUR_W = 32 / NONKI_AC_W = 48。下で静的に検査） */
#define NONKI_LN_MAXC 64
typedef char nonki_ln_maxc_check[(NONKI_DUR_W <= NONKI_LN_MAXC && NONKI_AC_W <= NONKI_LN_MAXC && NONKI_PRED_W <= NONKI_LN_MAXC) ? 1 : -1];

void nonki_layernorm_c(float *x, const float *g, const float *b, int C, int T) {
    const float eps = 1e-5f;
    float col[NONKI_LN_MAXC];
    NONKI_PROF_BEGIN(NONKI_PROF_LN);
    if (C > NONKI_LN_MAXC) C = NONKI_LN_MAXC;   /* 上の静的検査で到達しない。黙って越えないための保険 */
    for (int t = 0; t < T; ++t) {
        for (int c = 0; c < C; ++c) col[c] = x[(size_t)c * T + t];
        float mean = 0.0f;
        for (int c = 0; c < C; ++c) mean += col[c];
        mean /= (float)C;
        float var = 0.0f;
        for (int c = 0; c < C; ++c) {
            const float d = col[c] - mean;
            var += d * d;
        }
        var /= (float)C;
        const float inv = 1.0f / sqrtf(var + eps);
        for (int c = 0; c < C; ++c)
            x[(size_t)c * T + t] = (col[c] - mean) * inv * g[c] + b[c];
    }
    NONKI_PROF_END(NONKI_PROF_LN);
    NONKI_PROF_ADD(NONKI_PROF_LN, (size_t)C * T);
}

void nonki_relu(float *x, size_t n) {
    NONKI_PROF_BEGIN(NONKI_PROF_RELU);
    for (size_t i = 0; i < n; ++i) if (x[i] < 0.0f) x[i] = 0.0f;
    NONKI_PROF_END(NONKI_PROF_RELU);
    NONKI_PROF_ADD(NONKI_PROF_RELU, n);
}

/* --- erf の近似（S3）-------------------------------------------------------
 *
 * なぜ: GELU は要素ごとに `erff()` を呼び、1 step に 21,664 回（M-80）。newlib の erff は
 * 多項式 + `expf` の関数呼び出しで、QEMU の命令数比で 1 step の 14〜25% を使っていた。
 *
 * 方式: x ∈ [0, 4] を h = 1/32 の 128 区間に割り、節点の erf と erf'·h を表に持ち（erf_table.h。
 * 導関数は T5-G4 で h を掛けた値で持つ）、区間内は 3 次 Hermite。奇関数なので |x| で計算して符号を戻す。|x| ≥ 4 は ±1
 * （erf(4) = 1 − 1.5e-8 は float で 1.0）。理論誤差 h⁴/384 · max|erf⁗| ≈ 1.1e-8 で、
 * float 演算の丸めの方が大きい。**libm の erff との max|Δ| ≤ 2e-7** を `make -C csrc erf` が守る。
 *
 * ⚠️ **陽性対照のためのフック。** `-DNONKI_ERF_TEST_LINEAR=1` は区間内を線形補間にする
 *    （誤差 ~1e-4）。これが erf ゲートで**落ちること**で、しきい値が効いていると言える。
 *    本番では定義しない（nonkitts_internal.h に無い = 既定 0）。 */
#include "erf_table.h"

#ifndef NONKI_ERF_TEST_LINEAR
#define NONKI_ERF_TEST_LINEAR 0
#endif

/* ⚠️ **陽性対照のためのフック（2 つ目。T5-G3）。** `-DNONKI_ERF_TEST_CLAMP=3.9f` はクランプの
 *    上限をずらす。erf_test の「S3 実装との全格子 bit 一致」がこれで**落ちること**で、
 *    その比較が効いていると言える。本番では定義しない（既定 = NONKI_ERF_XMAX）。 */
#ifndef NONKI_ERF_TEST_CLAMP
#define NONKI_ERF_TEST_CLAMP NONKI_ERF_XMAX
#endif

NONKI_INLINE float nonki_erf_approx_inl(float x) {
    /* T5-G3: FP の分岐を 2 つ消した（Xtensa は分岐予測を持たない）。**Hermite の式は S3 と
     * 1 文字も変えていない。** S3 実装との bit 一致は erf_test.c の全格子チェックが守る。
     *  (1) `|x| ≥ 4 なら ±1 を return` → ax を 4.0 にクランプして表を引く。u = 128.0 → i = 127,
     *      t = 1.0 で Hermite 基底は (0, 0, 1, 0) を float で正確に出し、y = kNonkiErfV[128]
     *      （0.999999985 は float で 1.0f）。±1e30 も同じ経路で ±1.0f になる
     *  (2) ~~`x < 0 ? -y : y` → 符号ビットの OR~~ **撤回**（M-87: 実機で 2 倍遅くなった。下の注記）。
     *      分岐を消したのは (1) だけ */
    float ax = fabsf(x);
    ax = (ax < (float)NONKI_ERF_TEST_CLAMP) ? ax : (float)NONKI_ERF_TEST_CLAMP;
    const float u = ax * (float)NONKI_ERF_H_INV;    /* 区間座標。整数部が区間番号 */
    int i = (int)u;                                /* 0 .. N（ax == XMAX のとき N） */
    if (i >= NONKI_ERF_N) i = NONKI_ERF_N - 1;       /* 整数の min。ax == XMAX なら i = N−1, t = 1 */
    const float t = u - (float)i;                  /* [0, 1] */
    const float f0 = kNonkiErfV[i], f1 = kNonkiErfV[i + 1];
#if NONKI_ERF_TEST_LINEAR
    const float y = f0 + t * (f1 - f0);
#else
    /* 導関数 × h。T5-G4 で表に事前に掛けてある（2^-5 倍は float で正確なので旧 kNonkiErfD[i] * h と
     * bit 一致。erf_test.c §3 が全 129 節点で検査する）。要素あたり乗算 2 回と定数 1 個の l32r が消える */
    const float d0 = kNonkiErfDh[i], d1 = kNonkiErfDh[i + 1];
    const float t2 = t * t, t3 = t2 * t;
    /* Hermite 基底: h00 = 2t³−3t²+1, h10 = t³−2t²+t, h01 = −2t³+3t², h11 = t³−t² */
    const float y = f0 * (2.0f * t3 - 3.0f * t2 + 1.0f)
                  + d0 * (t3 - 2.0f * t2 + t)
                  + f1 * (-2.0f * t3 + 3.0f * t2)
                  + d1 * (t3 - t2);
#endif
    /* 奇関数: 符号を x から戻す。⚠️ **符号ビットの OR（memcpy 経由）にしてはいけない。** GCC 14.2 for Xtensa は
     * FP → 整数 → FP の往復をレジスタ（rfr / wfr）ではなく**スタック経由の store → load**に落とし、
     * 実機の GELU が 118 → 211 cyc/要素に**倍増**した（M-87。QEMU / ホストでは見えない）。
     * 三項演算子なら neg.s + movt.s（分岐なしの条件付き代入）か短い分岐で、pie_probe E3 の 74.5 cyc/要素はこの形 */
    return x < 0.0f ? -y : y;
}

/* erf_test.c 向けの外部ラッパ（T5-G1）。ゲートはこれを呼び、本番の GELU は上のインライン版を展開する。
 * ⚠️ ホストではこのラッパとインライン展開が同じ bit になるかは「同じコンパイラなら」の話で、
 *    Xtensa 側の縮約は QEMU の checksum でしか判定できない */
float nonki_erf_approx(float x) { return nonki_erf_approx_inl(x); }

/* PyTorch の既定は tanh 近似ではなく erf 版。erf は nonki_erf_approx_inl（S3。丸め水準で erff と一致。
 * T5-G1 でループにインライン展開 — call8 / entry / retw と wfr / rfr、定数の再ロードが消える） */
void nonki_gelu(float *x, size_t n) {
    NONKI_PROF_BEGIN(NONKI_PROF_GELU);
    for (size_t i = 0; i < n; ++i)
        x[i] = 0.5f * x[i] * (1.0f + nonki_erf_approx_inl(x[i] * 0.70710678f));
    NONKI_PROF_END(NONKI_PROF_GELU);
    NONKI_PROF_ADD(NONKI_PROF_GELU, n);
}

/* --- Duration Dα --------------------------------------------------------- */

/* 絶対列 [lo, lo+Tw) のうち **発話 [0, n) の外**をゼロにする（MEM-7）。
 *
 * ⚠️ **これが無いと合わない。** 一括版は配列を [0, n) しか持たないので、conv が
 *    その外を参照すると 0 になる。窓分割は発話外の列も**計算してしまう**ので、
 *    conv の bias 由来の非ゼロがそこに残り、次の段の積和に混ざる。
 *    ストリーミング側の `acblk_step` が同じ穴を踏んでいる（`zero_outside_n`）。 */
static void dur_zero_outside(float *x, int W, int Tw, int lo, int n) {
    for (int j = 0; j < Tw; ++j) {
        const int t = lo + j;
        if (t >= 0 && t < n) continue;
        for (int c = 0; c < W; ++c) x[(size_t)c * Tw + j] = 0.0f;
    }
}

/* MEM-7: **窓分割して回す。** 以前は h / t1 / t2 を 3 本 [32][T] で取っていて、
 * 350 ids で 134,400 B = arena のピークの 89.7% を占めていた（[M-142](../docs/measurements.md#m-142) §6）。
 *
 * **出力は一括版と bit 一致する。** 根拠は 3 つとも実装の性質で、
 * [M-143](../docs/measurements.md#m-143) が陽性対照 3 本つきで実測した:
 *   - `nonki_layernorm_c` は**列ごと**（時刻 t ごとに C 方向で mean/var）
 *   - W8A8 の活性化量子化は**フレームごと**（`nonki_quantize_act_i8pr` の amax が per-t）
 *   - 発話外のゼロクリア（上の `dur_zero_outside`）で一括版の暗黙のゼロ padding を再現する
 * ⚠️ **窓の端の zero padding は触らない。** 窓幅 Tw のうち中央 kk 列だけを採り、
 *    ハローは `NONKI_DUR_HALO` = 受容野なので、中央の列は窓自身の padding を 1 度も見ない。
 *
 * DLS-349: **DurBlock の積み重ねの窓分割は `dstack_run` に括り出した。** Duration（W=32・3 段・出力 1・ハロー 12）と
 * モーラ F0 予測器（W=40・6 段・出力 4・ハロー 24）が**同じこの関数**を通る。
 * 予測器専用の別関数を書くと、上の窓分割とゼロクリアの落とし穴（M-143 の P1〜P3）を陽性対照ごと守り直す再発明になる。
 * テンソル名: `<pfx>.emb.weight` / `<pfx>.blocks.<i>.{c1,c2,norm}.*` / `<pfx>.blocks.<i>.gamma` /
 *             `<pfx>.<head>.{weight,bias}`（head は Duration が "proj"、予測器が "head"）。
 * 出力 `out` は**全体の [cout][T]**（行 c は out + c*T）。cout == 1 は窓の結果を直接 out + s に書く（従来と同じ）。
 * cout > 1 は conv の出力が圧縮 [cout][kk] なので、窓ごとに一時領域へ受けて行ごとに写す。
 * ⚠️ その一時領域は t2（ブロックの終わりに返す）の跡に入るので、窓のピークは 3 本 + act 作業領域のまま増えない
 *    （`dstack_window_bytes`。cout·kk ≤ W·Tw）。 */
typedef struct {
    const char *pfx, *head;                 /* head = NULL: 頭を通さず、残差ブロックの出力 [W][T] をそのまま out に書く（cout = W） */
    int W, nblk, cout;
} nonki_dstack;

/* DLS-474: 記号の埋め込みに足す、文の情報の列の埋め込み（`pred.fe.<列>.weight` [行][W] fp32。blob に在る列だけ）。
 * pf = 記号ごとの列の値 [T][NONKI_PF_NCOL]（NULL = 全部 0 = 情報なしの行を足す）。 */
typedef struct {
    const float *tab[NONKI_PF_NCOL];
    uint32_t rows[NONKI_PF_NCOL];
    const uint8_t *pf;
} nonki_dfe;

/* quant = 0 なら W8A8 の act 作業領域を足さない（重みが fp32 のテンソルは conv が作業領域を確保しない）。
 * Duration は int8 なので 1、予測器は blob の `pred.head.weight` の型で決まる（nonki_pred_window_bytes_ex） */
static size_t dstack_window_bytes(int W, int n_ids, int K, int halo, int quant) {
    const int kk = (n_ids < K) ? n_ids : K;
    const int Tw = kk + 2 * halo;
    return NONKI_ALIGN16(sizeof(float) * (size_t)W * (size_t)Tw) * 3
         + (quant ? nonki_act_scratch_needed(W, Tw) : 0);
}

static nonki_status dstack_run(const nonki_weights *w, nonki_arena *a, const nonki_dstack *ds,
                              int vocab, const int32_t *ids, int T, float *out,
                              int K, int halo, int zero_c1, int zero_h, const nonki_dfe *fe) {
    const int W = ds->W;
    const float *emb = nonki_tf(w, "%s.emb.weight", ds->pfx);   /* 表引きは fp32 */
    nonki_wref pw = {NULL, NULL, NULL, 0};
    const float *pb = NULL;
    if (ds->head) {
        pw = nonki_w(w, "%s.%s.weight", ds->pfx, ds->head);
        pb = nonki_tf(w, "%s.%s.bias", ds->pfx, ds->head);
        if (!NONKI_W_OK(pw) || !pb) return NONKI_ERR_MISSING;
    } else if (ds->cout != W) return NONKI_ERR_SHAPE;
    if (!emb) return NONKI_ERR_MISSING;
    if (T <= 0 || K <= 0) return NONKI_ERR_SHAPE;
    if (W > NONKI_LN_MAXC) return NONKI_ERR_SHAPE;

    for (int s = 0; s < T; s += K) {
        const int kk = (T - s < K) ? (T - s) : K;   /* この窓で確定させる列数 */
        const int lo = s - halo;                    /* 窓の先頭の絶対列（負になりうる） */
        const int Tw = kk + 2 * halo;
        const size_t mark = a->used;

        float *h  = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * Tw);
        float *t1 = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * Tw);
        if (!h || !t1) return NONKI_ERR_ARENA;

        /* 埋め込みは [V, W] 行優先。ここは [W, Tw] に置き換える。発話外はゼロ */
        for (int j = 0; j < Tw; ++j) {
            const int t = lo + j;
            if (t < 0 || t >= T) {
                for (int c = 0; c < W; ++c) h[(size_t)c * Tw + j] = 0.0f;
                continue;
            }
            if (ids[t] < 0 || ids[t] >= vocab) return NONKI_ERR_RANGE;
            for (int c = 0; c < W; ++c) h[(size_t)c * Tw + j] = emb[(size_t)ids[t] * W + c];
            if (fe) {                               /* 参照は h = emb(id); h = h + fe_k(列 k)（列の並びの順に足す） */
                for (int k = 0; k < NONKI_PF_NCOL; ++k) {
                    if (!fe->tab[k]) continue;
                    const uint32_t r = fe->pf ? fe->pf[(size_t)t * NONKI_PF_NCOL + k] : 0u;
                    if (r >= fe->rows[k]) return NONKI_ERR_RANGE;
                    const float *row = fe->tab[k] + (size_t)r * W;
                    for (int c = 0; c < W; ++c) h[(size_t)c * Tw + j] += row[c];
                }
            }
        }

        for (int bi = 0; bi < ds->nblk; ++bi) {
            const nonki_wref c1w = nonki_w(w, "%s.blocks.%d.c1.weight", ds->pfx, bi);
            const float *c1b = nonki_tf(w, "%s.blocks.%d.c1.bias", ds->pfx, bi);
            const nonki_wref c2w = nonki_w(w, "%s.blocks.%d.c2.weight", ds->pfx, bi);
            const float *c2b = nonki_tf(w, "%s.blocks.%d.c2.bias", ds->pfx, bi);
            const float *ng = nonki_tf(w, "%s.blocks.%d.norm.weight", ds->pfx, bi);
            const float *nb = nonki_tf(w, "%s.blocks.%d.norm.bias", ds->pfx, bi);
            const float *gm = nonki_tf(w, "%s.blocks.%d.gamma", ds->pfx, bi);
            if (!NONKI_W_OK(c1w) || !NONKI_W_OK(c2w) || !ng || !gm) return NONKI_ERR_MISSING;

            NONKI_TRY(nonki_conv1d_w(t1, h, c1w, c1b, W, W, 5, Tw, a));
            nonki_relu(t1, (size_t)W * Tw);
            if (zero_c1) dur_zero_outside(t1, W, Tw, lo, T);   /* c1 の出力にも要る（bias 由来） */
            float *t2 = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * Tw);
            if (!t2) return NONKI_ERR_ARENA;
            NONKI_TRY(nonki_conv1d_w(t2, t1, c2w, c2b, W, W, 5, Tw, a));
            nonki_layernorm_c(t2, ng, nb, W, Tw);
            /* LayerScale 付き残差: x + γ·f(x) */
            for (size_t i = 0; i < (size_t)W * Tw; ++i) h[i] += gm[0] * t2[i];
            /* ⚠️ LN は全ゼロの列に bias を書く（var=0 → 0·inv·g + b = b）ので、
             *    残差の**後**に消す。ここを外すと発話の先頭 / 末尾が変わる（M-143 の P3） */
            if (zero_h) dur_zero_outside(h, W, Tw, lo, T);
            a->used -= ALIGN16(sizeof(float) * (size_t)W * Tw);   /* t2 を返す */
        }

        /* head は nn.Conv1d(W, cout, 1)（Duration は cout=1 の proj）。**インライン内積で書かない** —
         * 書くと 52 個の int8 テンソルのうちこれだけが量子化経路に載らない
         * （D-3c の照合で発覚。c'-1）。積和の順序は cin 昇順で同一なので
         * fp32 では bit 一致する。出力は圧縮 [cout][kk]。cout=1 は out + s にそのまま書ける */
        if (!ds->head) {
            for (int c = 0; c < W; ++c)
                memcpy(out + (size_t)c * (size_t)T + s, h + (size_t)c * Tw + halo, sizeof(float) * (size_t)kk);
        } else if (ds->cout == 1) {
            NONKI_TRY(nonki_conv1d_wr(out + s, h, pw, pb, W, 1, 1, Tw, halo, halo + kk, a));
        } else {
            float *tmp = (float *)nonki_alloc(a, sizeof(float) * (size_t)ds->cout * (size_t)kk);
            if (!tmp) return NONKI_ERR_ARENA;
            NONKI_TRY(nonki_conv1d_wr(tmp, h, pw, pb, W, ds->cout, 1, Tw, halo, halo + kk, a));
            for (int c = 0; c < ds->cout; ++c)
                memcpy(out + (size_t)c * (size_t)T + s, tmp + (size_t)c * (size_t)kk,
                       sizeof(float) * (size_t)kk);
        }
        a->used = mark;
    }
    return NONKI_OK;
}

nonki_status nonki_run_duration_ex(const nonki_weights *w, nonki_arena *a,
                                 const int32_t *ids, int T, float *log_d,
                                 int K, int halo, int zero_c1, int zero_h) {
    static const nonki_dstack ds = { "duration", "proj", NONKI_DUR_W, 3, 1 };
    /* 語彙は埋め込みの行数: 57（v4）/ 58（fy を足した案 c） */
    return dstack_run(w, a, &ds, nonki_weights_vocab(w), ids, T, log_d, K, halo, zero_c1, zero_h, NULL);
}

/* DLS-349: モーラ F0 予測器（案 c。W=40・6 段・出力 4 = 始・中・終の 3 点 + 無声の logit）。
 * 出力は**生の値** [4][T]（Duration のように exp しない）。語彙は `pred.emb.weight` の行数で決める。 */
nonki_status nonki_run_pred_ex(const nonki_weights *w, nonki_arena *a,
                            const int32_t *ids, int T, float *out,
                            int K, int halo, int zero_c1, int zero_h) {
    static const nonki_dstack ds = { "pred", "head", NONKI_PRED_W, NONKI_PRED_BLOCKS, NONKI_PRED_OUT };
    uint32_t dt = 0, d[4] = {0, 0, 0, 0};
    uint64_t nbytes = 0;
    const void *e = nonki_tensor(w, "pred.emb.weight", &dt, d, &nbytes);
    if (!e || dt != 0u || d[1] != (uint32_t)NONKI_PRED_W || d[0] == 0u
        || nbytes != (uint64_t)d[0] * d[1] * 4u) return NONKI_ERR_MISSING;
    return dstack_run(w, a, &ds, (int)d[0], ids, T, out, K, halo, zero_c1, zero_h, NULL);
}

/* --- DLS-474: 採る形（残差ブロック 3 段 + 両方向 GRU 幅 96 + 頭）---------------------------------------------
 * 参照は scripts/v5/predlib.py の make_net("cgru")。blob の名前:
 *   pred.emb.weight [V][40] / pred.fe.<列>.weight [行][40]（在る列だけ）/ pred.blocks.{0,1,2}.*（今の形と同じ）
 *   pred.gru.{f,b}.wi (3H,40,1) / .wh (3H,H,1) / .bi [3H] / .bh [3H]（f = 前から、b = 後ろから。門の並びは r, z, n）
 *   pred.head.weight (4,2H,1) / pred.head.bias [4]
 * GRU の 1 歩:  r = σ(Wir x + bir + Whr h + bhr)   z = σ(Wiz x + biz + Whz h + bhz)
 *               n = tanh(Win x + bin + r·(Whn h + bhn))   h' = (1 − z)·n + z·h
 * 行列の積は nonki_conv1d_w（k = 1、T = 1）に通すので、重みが int8 なら他の層と同じ量子化の経路に載る。
 * 前からの h は [T][H] を残し、後ろからの歩で頭まで通す（後ろからの h は 1 歩ぶんしか持たない）。 */
static const char *const kPfName[NONKI_PF_NCOL] = { "wb", "pos", "cform", "chain", "acc" };
#if NONKI_GRU_SRAM
static void *(*g_mora_recurrent_alloc)(size_t);
static void (*g_mora_recurrent_release)(void *);

void nonki_mora_f0_set_recurrent_allocator(void *(*alloc)(size_t), void (*release)(void *)) {
    g_mora_recurrent_alloc = alloc && release ? alloc : NULL;
    g_mora_recurrent_release = release;
}
#endif

int nonki_pred_is_gru(const nonki_weights *w) {
    uint32_t dt = 0, d[4] = {0, 0, 0, 0};
    uint64_t nb = 0;
    return nonki_tensor(w, "pred.gru.f.wh", &dt, d, &nb) != NULL;
}

static float gru_sigmoid(float x) { return 1.0f / (1.0f + expf(-x)); }

/* h[H] を 1 歩進める。x[W] はその時刻の入力、gi / gh は [3H] の作業領域 */
static nonki_status gru_step(float *h, const float *x, nonki_wref wi, nonki_wref wh, const float *bi, const float *bh,
                           int W, int H, float *gi, float *gh, nonki_arena *a) {
    NONKI_TRY(nonki_conv1d_w(gi, x, wi, bi, W, 3 * H, 1, 1, a));
    NONKI_TRY(nonki_conv1d_w(gh, h, wh, bh, H, 3 * H, 1, 1, a));
    for (int c = 0; c < H; ++c) {
        const float r = gru_sigmoid(gi[c] + gh[c]);
        const float z = gru_sigmoid(gi[H + c] + gh[H + c]);
        const float n = tanhf(gi[2 * H + c] + r * gh[2 * H + c]);
        h[c] = (1.0f - z) * n + z * h[c];
    }
    return NONKI_OK;
}

size_t nonki_pred_gru_bytes(int n_ids, int quant) {
    const int W = NONKI_PRED_W, H = NONKI_PRED_GRU_H;
    size_t s = NONKI_ALIGN16(sizeof(float) * (size_t)W * (size_t)n_ids)        /* 残差ブロックの出力 */
             + NONKI_ALIGN16(sizeof(float) * (size_t)H * (size_t)n_ids)        /* 前からの h */
             + NONKI_ALIGN16(sizeof(float) * (size_t)W) + 2 * NONKI_ALIGN16(sizeof(float) * 3 * (size_t)H)
             + NONKI_ALIGN16(sizeof(float) * (size_t)H) + NONKI_ALIGN16(sizeof(float) * 2 * (size_t)H)
             + NONKI_ALIGN16(sizeof(float) * NONKI_PRED_OUT);
    const size_t win = dstack_window_bytes(W, n_ids, NONKI_PRED_K, NONKI_PRED_GRU_HALO, quant);
    const size_t act = quant ? nonki_act_scratch_needed(2 * H, 1) : 0;
    return s + (win > act ? win : act);
}

nonki_status nonki_run_pred_gru(const nonki_weights *w, nonki_arena *a, const int32_t *ids, const uint8_t *pf, int T, float *out) {
    static const nonki_dstack ds = { "pred", NULL, NONKI_PRED_W, NONKI_PRED_GRU_BLOCKS, NONKI_PRED_W };
    const int W = NONKI_PRED_W, H = NONKI_PRED_GRU_H;
    uint32_t dt = 0, d[4] = {0, 0, 0, 0};
    uint64_t nbytes = 0;
    const void *e = nonki_tensor(w, "pred.emb.weight", &dt, d, &nbytes);
    if (!e || dt != 0u || d[1] != (uint32_t)W || d[0] == 0u || nbytes != (uint64_t)d[0] * d[1] * 4u) return NONKI_ERR_MISSING;
    const int vocab = (int)d[0];
    nonki_dfe fe;
    int nfe = 0;
    for (int k = 0; k < NONKI_PF_NCOL; ++k) {
        char name[64];
        uint32_t fd[4] = {0, 0, 0, 0}, fdt = 0;
        uint64_t fnb = 0;
        snprintf(name, sizeof name, "pred.fe.%s.weight", kPfName[k]);
        const void *t = nonki_tensor(w, name, &fdt, fd, &fnb);
        fe.tab[k] = NULL;
        fe.rows[k] = 0;
        if (!t) continue;
        if (fdt != 0u || fd[1] != (uint32_t)W || fd[0] == 0u || fnb != (uint64_t)fd[0] * fd[1] * 4u) return NONKI_ERR_SHAPE;
        fe.tab[k] = (const float *)t;
        fe.rows[k] = fd[0];
        ++nfe;
    }
    fe.pf = pf;
    nonki_wref wi[2], wh[2];
    const float *bi[2], *bh[2];
    for (int dir = 0; dir < 2; ++dir) {
        const char *dn = dir ? "b" : "f";
        wi[dir] = nonki_w(w, "pred.gru.%s.wi", dn);
        wh[dir] = nonki_w(w, "pred.gru.%s.wh", dn);
        bi[dir] = nonki_tf(w, "pred.gru.%s.bi", dn);
        bh[dir] = nonki_tf(w, "pred.gru.%s.bh", dn);
        if (!NONKI_W_OK(wi[dir]) || !NONKI_W_OK(wh[dir]) || !bi[dir] || !bh[dir]) return NONKI_ERR_MISSING;
    }
    const nonki_wref hw = nonki_w(w, "pred.head.weight");
    const float *hb = nonki_tf(w, "pred.head.bias");
    if (!NONKI_W_OK(hw) || !hb) return NONKI_ERR_MISSING;
    if (T <= 0) return NONKI_ERR_SHAPE;

    const size_t mark = a->used;
    float *x  = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * (size_t)T);
    float *hf = (float *)nonki_alloc(a, sizeof(float) * (size_t)H * (size_t)T);
    float *xc = (float *)nonki_alloc(a, sizeof(float) * (size_t)W);
    float *gi = (float *)nonki_alloc(a, sizeof(float) * 3 * (size_t)H);
    float *gh = (float *)nonki_alloc(a, sizeof(float) * 3 * (size_t)H);
    float *h  = (float *)nonki_alloc(a, sizeof(float) * (size_t)H);
    float *cat = (float *)nonki_alloc(a, sizeof(float) * 2 * (size_t)H);
    float *o4 = (float *)nonki_alloc(a, sizeof(float) * NONKI_PRED_OUT);
    if (!x || !hf || !xc || !gi || !gh || !h || !cat || !o4) return NONKI_ERR_ARENA;
    NONKI_TRY(dstack_run(w, a, &ds, vocab, ids, T, x, NONKI_PRED_K, NONKI_PRED_GRU_HALO, 1, 1, (nfe || pf) ? &fe : NULL));

#if NONKI_GRU_SRAM_USE
    /* 片方向の再帰重みだけ内蔵 SRAM に置く（確保できなければ元の重みを使う）。予測の間だけ借りる。
     * 失敗で抜けるときも借りた領域を返すので、NONKI_TRY ではなく done に飛ぶ */
    nonki_status status = NONKI_OK;
    const size_t recurrent_bytes = (size_t)(3 * H) * NONKI_W_STRIDE(H);
    int8_t *recurrent = NULL;
    const uint32_t recurrent_shape = NONKI_SHP(3 * H, H, 1);
    if (g_mora_recurrent_alloc && wh[0].q && wh[1].q &&
        wh[0].shp == recurrent_shape && wh[1].shp == recurrent_shape) {
        recurrent = g_mora_recurrent_alloc(recurrent_bytes);
    }
    if (recurrent) {
        memcpy(recurrent, wh[0].q, recurrent_bytes);
        wh[0].q = recurrent;
    }
#define NONKI_GRU_TRY(expr) do { status = (expr); if (status != NONKI_OK) goto done; } while (0)
#else
#define NONKI_GRU_TRY(expr) NONKI_TRY(expr)
#endif
    memset(h, 0, sizeof(float) * (size_t)H);
    for (int t = 0; t < T; ++t) {
        for (int c = 0; c < W; ++c) xc[c] = x[(size_t)c * (size_t)T + (size_t)t];
        NONKI_GRU_TRY(gru_step(h, xc, wi[0], wh[0], bi[0], bh[0], W, H, gi, gh, a));
        memcpy(hf + (size_t)t * (size_t)H, h, sizeof(float) * (size_t)H);
    }
#if NONKI_GRU_SRAM_USE
    if (recurrent) {                     /* 後ろからの重みは、同じ領域に上書きして使い回す */
        memcpy(recurrent, wh[1].q, recurrent_bytes);
        wh[1].q = recurrent;
    }
#endif
    memset(h, 0, sizeof(float) * (size_t)H);
    for (int t = T - 1; t >= 0; --t) {
        for (int c = 0; c < W; ++c) xc[c] = x[(size_t)c * (size_t)T + (size_t)t];
        NONKI_GRU_TRY(gru_step(h, xc, wi[1], wh[1], bi[1], bh[1], W, H, gi, gh, a));
        memcpy(cat, hf + (size_t)t * (size_t)H, sizeof(float) * (size_t)H);
        memcpy(cat + H, h, sizeof(float) * (size_t)H);
        NONKI_GRU_TRY(nonki_conv1d_w(o4, cat, hw, hb, 2 * H, NONKI_PRED_OUT, 1, 1, a));
        for (int c = 0; c < NONKI_PRED_OUT; ++c) out[(size_t)c * (size_t)T + (size_t)t] = o4[c];
    }
#undef NONKI_GRU_TRY
#if NONKI_GRU_SRAM_USE
done:
    if (recurrent) g_mora_recurrent_release(recurrent);
    a->used = mark;
    return status;
#else
    a->used = mark;
    return NONKI_OK;
#endif
}

nonki_status nonki_run_pred(const nonki_weights *w, nonki_arena *a,
                         const int32_t *ids, int T, float *out) {
    return nonki_run_pred_ex(w, a, ids, T, out, NONKI_PRED_K, NONKI_PRED_HALO, 1, 1);
}

/* 予測器の 1 窓ぶんの作業量（h / t1 / t2 の 3 本 + W8A8 の act 作業領域）。stream.c の `dur_window_bytes` の相方。
 * 最大になるのは kk = min(n_ids, NONKI_PRED_K) の窓。head の一時領域は t2 の跡に入るので足さない。 */
size_t nonki_pred_window_bytes(int n_ids) {
    return dstack_window_bytes(NONKI_PRED_W, n_ids, NONKI_PRED_K, NONKI_PRED_HALO, 1);
}

/* quant = 予測器の重みが int8 か（`nonki_mora_f0_state` の bit2）。fp32 の予測器は act 作業領域を取らない。 */
size_t nonki_pred_window_bytes_ex(int n_ids, int quant) {
    return dstack_window_bytes(NONKI_PRED_W, n_ids, NONKI_PRED_K, NONKI_PRED_HALO, quant);
}

/* 本番の入口。**既定値で上を呼ぶだけ。**
 *
 * ⚠️ **参照実装を 2 つ持たない**（`nonkitts_internal.h` の「2 回書かない」）。
 *    ゲート（`make -C csrc dur`）は上の `_ex` を**壊した設定で**呼んで陽性対照にする。
 * ⚠️ **テストの中に一括版の写しを置く形では検証にならない。** 実際に踏んだ:
 *    `h[i] += gm[0] * t2[i]` を**コンパイラが FMA に契約するかが翻訳単位で違う**ので、
 *    写しと本番が **1 ulp** ずれ、「窓分割で値が変わった」と読めた（[C-103](../docs/decisions.md#c-103)）。
 *    比べるのは**同じ関数を違う引数で呼んだ結果**でなければならない。 */
nonki_status nonki_run_duration(const nonki_weights *w, nonki_arena *a,
                              const int32_t *ids, int T, float *log_d) {
    return nonki_run_duration_ex(w, a, ids, T, log_d,
                                NONKI_DUR_K, NONKI_DUR_HALO, 1, 1);
}

/* --- Acoustic Aβ --------------------------------------------------------- */

static nonki_status ac_block(const nonki_weights *w, nonki_arena *a, float *h,
                            const char *kind, int bi, int T) {
    const int W = NONKI_AC_W;
    const nonki_wref c1w = nonki_w(w, "acoustic.%s.%d.c1.weight", kind, bi);
    const float *c1b = nonki_tf(w, "acoustic.%s.%d.c1.bias", kind, bi);
    const nonki_wref c2w = nonki_w(w, "acoustic.%s.%d.c2.weight", kind, bi);
    const float *c2b = nonki_tf(w, "acoustic.%s.%d.c2.bias", kind, bi);
    const float *ng = nonki_tf(w, "acoustic.%s.%d.norm.weight", kind, bi);
    const float *nb = nonki_tf(w, "acoustic.%s.%d.norm.bias", kind, bi);
    if (!NONKI_W_OK(c1w) || !NONKI_W_OK(c2w) || !ng) return NONKI_ERR_MISSING;

    const size_t sz = sizeof(float) * (size_t)W * T;
    float *t1 = (float *)nonki_alloc(a, sz);
    float *t2 = (float *)nonki_alloc(a, sz);
    if (!t1 || !t2) return NONKI_ERR_ARENA;
    NONKI_TRY(nonki_conv1d_w(t1, h, c1w, c1b, W, W, 5, T, a));
    nonki_relu(t1, (size_t)W * T);
    NONKI_TRY(nonki_conv1d_w(t2, t1, c2w, c2b, W, W, 5, T, a));
    nonki_layernorm_c(t2, ng, nb, W, T);
    /* acoustic 側は LayerScale 無しの素の残差（参照実装 AcBlock と同じ） */
    for (size_t i = 0; i < (size_t)W * T; ++i) h[i] += t2[i];
    a->used -= ALIGN16(sz) * 2;
    return NONKI_OK;
}

/* --- GD: 音素段の膨張畳み込み（bmodel2.py の DilatedRes）----------------------- */

int nonki_has_gd(const nonki_weights *w) {
    const nonki_wref r = nonki_w(w, "acoustic.g.convs.0.weight");
    return NONKI_W_OK(r);
}

/* 膨張の表。⚠️ `NONKI_TEST_GD_BATCH_DIL16_AS_8` は**ゲートの陽性対照専用**（最後の層だけ 8 にする。
 * 本番では定義しない）。`make -C csrc gd-real` が「これを定義すると PyTorch との一致が落ちる」ことを見る */
static int gd_dil(int i) {
    static const int d[NONKI_GD_N] = {1, 2, 4, 8, 16};
#ifdef NONKI_TEST_GD_BATCH_DIL16_AS_8
    if (i == NONKI_GD_N - 1) return 8;
#endif
    return d[i];
}

/* ht [AC_W][L] に in-place で h + y を足す。一括版。ストリーミング版（nonkitts_stream.c の
 * tok_pipe_advance）が bit 一致で守る相手はこの関数 */
static nonki_status run_gd(const nonki_weights *w, nonki_arena *a, float *ht, int L) {
    const int W = NONKI_AC_W;
    nonki_wref cw[NONKI_GD_N];
    const float *cb[NONKI_GD_N];
    for (int i = 0; i < NONKI_GD_N; ++i) {
        cw[i] = nonki_w(w, "acoustic.g.convs.%d.weight", i);
        cb[i] = nonki_tf(w, "acoustic.g.convs.%d.bias", i);
        if (!NONKI_W_OK(cw[i]) || !cb[i]) return NONKI_ERR_MISSING;   /* 一部だけ在る blob は壊れている */
    }
    const size_t sz = sizeof(float) * (size_t)W * L;
    float *y = (float *)nonki_alloc(a, sz);
    float *z = (float *)nonki_alloc(a, sz);
    if (!y || !z) return NONKI_ERR_ARENA;
    /* 1 層目は relu 無し（PyTorch: y = convs[0](h)）。2 層目以降は relu(y) を入れる */
    NONKI_TRY(nonki_conv1d_wrd(y, ht, cw[0], cb[0], W, W, 3, gd_dil(0), L, 0, L, a));
    for (int i = 1; i < NONKI_GD_N; ++i) {
        nonki_relu(y, (size_t)W * L);
        NONKI_TRY(nonki_conv1d_wrd(z, y, cw[i], cb[i], W, W, 3, gd_dil(i), L, 0, L, a));
        float *tmp = y; y = z; z = tmp;
    }
    for (size_t i = 0; i < (size_t)W * L; ++i) ht[i] += y[i];
    a->used -= ALIGN16(sz) * 2;
    return NONKI_OK;
}

/* token レートの部分だけ。（音素数ぶんなので小さい）
 * `bf` は音素ごとの 48 次元の加算ベクトル [L][AC_W]（NULL なら加算しない）。学習では
 * `bup(bf)` = Conv1d(192→48, k=1)（bias 込み）の出力で、**端末ではホストで前もって計算して渡す**。
 * トークン埋め込みの直後に足す（bmodel2.py: h = emb(x) + bup(bf)）。 */
nonki_status nonki_run_acoustic_tokens(const nonki_weights *w, nonki_arena *a,
                                     const int32_t *ids, int L, const float *bf,
                                     float *ht) {
    const int W = NONKI_AC_W;
    const float *emb = nonki_tf(w, "acoustic.emb.weight");
    if (!emb) return NONKI_ERR_MISSING;
    const int vocab = nonki_weights_vocab(w);
    for (int t = 0; t < L; ++t) {
        if (ids[t] < 0 || ids[t] >= vocab) return NONKI_ERR_RANGE;
        for (int ch = 0; ch < W; ++ch) {
            float v = emb[(size_t)ids[t] * W + ch];
            if (bf) v += bf[(size_t)t * W + ch];
            ht[(size_t)ch * L + t] = v;
        }
    }
    for (int bi = 0; bi < 3; ++bi) {
        nonki_status s = ac_block(w, a, ht, "token", bi, L);
        if (s != NONKI_OK) return s;
    }
    if (nonki_has_gd(w)) NONKI_TRY(run_gd(w, a, ht, L));
    return NONKI_OK;
}

static nonki_status run_acoustic(const nonki_weights *w, nonki_arena *a,
                                const int32_t *ids, int L, const float *bf,
                                const int32_t *d, int T, float *c_out) {
    const int W = NONKI_AC_W;
    const float *pos = nonki_tf(w, "acoustic.pos.weight");    /* 表引きは fp32 */
    const nonki_wref ow = nonki_w(w, "acoustic.out.weight");   /* bias 無し */
    if (!pos || !NONKI_W_OK(ow)) return NONKI_ERR_MISSING;

    float *ht = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * L);
    if (!ht) return NONKI_ERR_ARENA;
    nonki_status s0 = nonki_run_acoustic_tokens(w, a, ids, L, bf, ht);
    if (s0 != NONKI_OK) return s0;

    /* length regulator: 各トークンを d[i] フレームに複製し、音素内位置を足す */
    float *hf = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * T);
    if (!hf) return NONKI_ERR_ARENA;
    int f = 0;
    for (int i = 0; i < L; ++i) {
        for (int k = 0; k < d[i]; ++k, ++f) {
            const int pi = k < NONKI_POS_MAX ? k : NONKI_POS_MAX - 1;  /* clamp */
            for (int ch = 0; ch < W; ++ch)
                hf[(size_t)ch * T + f] = ht[(size_t)ch * L + i]
                                       + pos[(size_t)pi * W + ch];
        }
    }
    if (f != T) return NONKI_ERR_SHAPE;

    /* DLS-349 案 c: モーラ F0 の 3 ch を fp（Conv1d(3→48, k=1)）で 48 ch にして、音素内位置の加算の直後に足す。
     * stream（make_hf_body）と同じ nonki_mora_* を通る。blob に pred.* / acoustic.fp が無ければ何もしない。 */
    const int mst = nonki_mora_f0_state(w);
    if (mst != 0) {
        if (mst != 3) return NONKI_ERR_MISSING;            /* 片方だけ在る blob は壊れている */
        const int cap = NONKI_MORA_CAP(L);
        nonki_mora *mo = (nonki_mora *)nonki_alloc(a, sizeof(nonki_mora) * (size_t)cap);
        nonki_mora_f0 *mf = (nonki_mora_f0 *)nonki_alloc(a, sizeof(nonki_mora_f0) * (size_t)cap);
        int32_t *bnd = (int32_t *)nonki_alloc(a, sizeof(int32_t) * ((size_t)L + 1));
        float *fin = (float *)nonki_alloc(a, sizeof(float) * 3 * (size_t)T);
        if (!mo || !mf || !bnd || !fin) return NONKI_ERR_ARENA;
        uint16_t *fe = NULL;                               /* DLS-527: mora.qext の blob だけ（無い blob は arena が変わらない） */
        if (nonki_mora_qext(w)) {
            if (nonki_weights_vocab(w) == NONKI_VOCAB_EN) return NONKI_ERR_SHAPE;
            fe = (uint16_t *)nonki_alloc(a, sizeof(uint16_t) * (size_t)cap);
            if (!fe) return NONKI_ERR_ARENA;
        }
        int M = 0;
        NONKI_TRY(nonki_mora_f0_prepare(w, a, ids, L, mo, mf, cap, &M));
        if (fe) nonki_mora_frame_ends(ids, L, mo, M, fe);
        bnd[0] = 0;
        for (int i = 0; i < L; ++i) bnd[i + 1] = bnd[i] + d[i];
        NONKI_TRY(nonki_mora_frame_input(mo, fe, mf, M, bnd, L, 0, T, fin));
        nonki_mora_fp_add(nonki_mora_fp_weight(w), hf, T, T, fin);
    }

    for (int bi = 0; bi < 5; ++bi) {
        nonki_status s = ac_block(w, a, hf, "frame", bi, T);
        if (s != NONKI_OK) return s;
    }
    /* out: 1x1 conv, bias 無し */
    NONKI_TRY(nonki_conv1d_w(c_out, hf, ow, NULL, W, NONKI_CDIM, 1, T, a));
    return NONKI_OK;
}

/* --- Decoder Gγ + iSTFT -------------------------------------------------- */

static nonki_status run_decoder(const nonki_weights *w, nonki_arena *a,
                               const float *c, int T,
                               float *mag, float *cosv, float *sinv) {
    const int W = NONKI_DEC_W, E = NONKI_DEC_E, R = NONKI_DEC_R;
    const nonki_wref iw = nonki_w(w, "decoder.inp.weight");
    const float *ib = nonki_tf(w, "decoder.inp.bias");
    const nonki_wref hdw = nonki_w(w, "decoder.hdown.weight");
    const float *hdb = nonki_tf(w, "decoder.hdown.bias");
    const nonki_wref how = nonki_w(w, "decoder.hout.weight");
    const float *hob = nonki_tf(w, "decoder.hout.bias");
    if (!NONKI_W_OK(iw) || !NONKI_W_OK(hdw) || !NONKI_W_OK(how)) return NONKI_ERR_MISSING;

    float *h = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * T);
    float *tw = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * T);
    float *te = (float *)nonki_alloc(a, sizeof(float) * (size_t)E * T);
    float *tr = (float *)nonki_alloc(a, sizeof(float) * (size_t)R * T);
    float *tg = (float *)nonki_alloc(a, sizeof(float) * (size_t)W * T);
    if (!h || !tw || !te || !tr || !tg) return NONKI_ERR_ARENA;

    NONKI_TRY(nonki_conv1d_w(h, c, iw, ib, NONKI_CDIM, W, 3, T, a));

    for (int i = 0; i < 5; ++i) {
        const nonki_wref dw = nonki_w(w, "decoder.dw.%d.weight", i);      /* bias 無し */
        const nonki_wref p1w = nonki_w(w, "decoder.pw1.%d.weight", i);
        const float *p1b = nonki_tf(w, "decoder.pw1.%d.bias", i);
        const nonki_wref p2w = nonki_w(w, "decoder.pw2.%d.weight", i);
        const float *p2b = nonki_tf(w, "decoder.pw2.%d.bias", i);
        const nonki_wref cdw = nonki_w(w, "decoder.cdown.%d.weight", i);
        const float *cdb = nonki_tf(w, "decoder.cdown.%d.bias", i);
        const nonki_wref cuw = nonki_w(w, "decoder.cup.%d.weight", i);
        const float *cub = nonki_tf(w, "decoder.cup.%d.bias", i);
        const float *gm = nonki_tf(w, "decoder.gamma.%d", i);
        if (!NONKI_W_OK(dw) || !NONKI_W_OK(p1w) || !NONKI_W_OK(p2w)
            || !NONKI_W_OK(cdw) || !NONKI_W_OK(cuw) || !gm) return NONKI_ERR_MISSING;

        /* rank-12 の条件付け: g = cup(cdown(c))。**c は毎段の元の入力**を使う
         * （h ではない。参照実装 Decoder.forward と同じ） */
        NONKI_TRY(nonki_conv1d_w(tr, c, cdw, cdb, NONKI_CDIM, R, 1, T, a));
        NONKI_TRY(nonki_conv1d_w(tg, tr, cuw, cub, R, W, 1, T, a));

        NONKI_TRY(nonki_dwconv1d_w(tw, h, dw, W, 7, T, a));
        for (size_t k = 0; k < (size_t)W * T; ++k) tw[k] += tg[k];
        NONKI_TRY(nonki_conv1d_w(te, tw, p1w, p1b, W, E, 1, T, a));
        nonki_gelu(te, (size_t)E * T);
        NONKI_TRY(nonki_conv1d_w(tw, te, p2w, p2b, E, W, 1, T, a));
        for (size_t k = 0; k < (size_t)W * T; ++k) h[k] += gm[0] * tw[k];
    }

    float *hr = (float *)nonki_alloc(a, sizeof(float) * (size_t)NONKI_DEC_HEAD * T);
    float *o = (float *)nonki_alloc(a, sizeof(float) * (size_t)1539 * T);
    if (!hr || !o) return NONKI_ERR_ARENA;
    NONKI_TRY(nonki_conv1d_w(hr, h, hdw, hdb, W, NONKI_DEC_HEAD, 1, T, a));
    nonki_gelu(hr, (size_t)NONKI_DEC_HEAD * T);
    NONKI_TRY(nonki_conv1d_w(o, hr, how, hob, NONKI_DEC_HEAD, 1539, 1, T, a));

    memcpy(mag,  o,                                sizeof(float) * (size_t)513 * T);
    memcpy(cosv, o + (size_t)513 * T,              sizeof(float) * (size_t)513 * T);
    memcpy(sinv, o + (size_t)1026 * T,             sizeof(float) * (size_t)513 * T);
    return NONKI_OK;
}

/* 逆実 FFT。既定は radix-2（`csrc/fft.c`、naive の 1,470 倍）。
 *
 * ⚠️ **naive DFT は消さない。** FFT の検証基準として残す。
 * `-DNONKI_USE_NAIVE_DFT` でこちらに切り替わる。
 * 両者は **bit 一致しない**（積和の順序が違う）。実測 SNR 138.7 dB（D-3a）。
 *
 * 実部だけ要るので Σ_k [Re·cos(2πkn/N) − Im·sin(2πkn/N)] を直に計算する。 */
static void irfft_naive_1024(const float *re, const float *im, float *out) {
    const int N = NONKI_NFFT;
    for (int n = 0; n < N; ++n) {
        double acc = (double)re[0];                       /* k=0 は実数 */
        for (int k = 1; k < N / 2; ++k) {
            const double ang = 2.0 * M_PI * (double)k * (double)n / (double)N;
            acc += 2.0 * ((double)re[k] * cos(ang) - (double)im[k] * sin(ang));
        }
        /* k=N/2 (Nyquist) も実数。係数は 1（2 倍しない） */
        acc += (double)re[N / 2] * cos(M_PI * (double)n);
        out[n] = (float)(acc / (double)N);
    }
}

static void irfft_1024(const float *re, const float *im, float *out) {
#ifdef NONKI_USE_NAIVE_DFT
    irfft_naive_1024(re, im, out);
#else
    nonki_irfft_1024(re, im, out);
    (void)irfft_naive_1024;
#endif
}

/* torch.istft(center=True, length=T*256) と同じ結果を出す。
 * **length を渡した場合の切り出し**（n_fft/2 から T*hop サンプル）を再現する。 */
static nonki_status istft(nonki_arena *a, const float *mag, const float *cosv,
                         const float *sinv, int T, float *pcm) {
    const int N = NONKI_NFFT, H = NONKI_HOP;
    const size_t full = (size_t)N + (size_t)H * (T - 1);
    float *acc = (float *)nonki_alloc(a, sizeof(float) * full);
    float *wsq = (float *)nonki_alloc(a, sizeof(float) * full);
    float *frame = (float *)nonki_alloc(a, sizeof(float) * N);
    float *re = (float *)nonki_alloc(a, sizeof(float) * NONKI_NBINS);
    float *im = (float *)nonki_alloc(a, sizeof(float) * NONKI_NBINS);
    float *win = (float *)nonki_alloc(a, sizeof(float) * N);
    if (!acc || !wsq || !frame || !re || !im || !win) return NONKI_ERR_ARENA;

    for (int i = 0; i < N; ++i)                          /* periodic Hann */
        win[i] = 0.5f - 0.5f * cosf(2.0f * (float)M_PI * (float)i / (float)N);
    memset(acc, 0, sizeof(float) * full);
    memset(wsq, 0, sizeof(float) * full);

    for (int t = 0; t < T; ++t) {
        for (int k = 0; k < NONKI_NBINS; ++k) {
            const float m = mag[(size_t)k * T + t];
            re[k] = m * cosv[(size_t)k * T + t];
            im[k] = m * sinv[(size_t)k * T + t];
        }
        irfft_1024(re, im, frame);
        const size_t base = (size_t)H * t;
        for (int i = 0; i < N; ++i) {
            acc[base + i] += frame[i] * win[i];
            wsq[base + i] += win[i] * win[i];
        }
    }
    /* window squared で割る（torch.istft と同じ正規化） */
    const size_t start = (size_t)N / 2;
    for (int i = 0; i < T * H; ++i) {
        const size_t j = start + (size_t)i;
        pcm[i] = (j < full && wsq[j] > 1e-11f) ? acc[j] / wsq[j] : 0.0f;
    }
    return NONKI_OK;
}

/* --- 公開 API ------------------------------------------------------------ */

nonki_status nonki_synthesize(const nonki_weights *w, nonki_arena *a,
                            const int32_t *ids, int32_t n_ids,
                            float s_v, nonki_output *out) {
    return nonki_synthesize_d(w, a, ids, n_ids, s_v, NULL, out);
}

nonki_status nonki_synthesize_d(const nonki_weights *w, nonki_arena *a,
                              const int32_t *ids, int32_t n_ids, float s_v,
                              const int32_t *d_fixed, nonki_output *out) {
    return nonki_synthesize_dbf(w, a, ids, n_ids, s_v, d_fixed, NULL, out);
}

nonki_status nonki_synthesize_bf(const nonki_weights *w, nonki_arena *a,
                               const int32_t *ids, int32_t n_ids, float s_v,
                               const float *bf, nonki_output *out) {
    return nonki_synthesize_dbf(w, a, ids, n_ids, s_v, NULL, bf, out);
}

nonki_status nonki_synthesize_dbf(const nonki_weights *w, nonki_arena *a,
                                const int32_t *ids, int32_t n_ids, float s_v,
                                const int32_t *d_fixed, const float *bf,
                                nonki_output *out) {
    if (n_ids <= 0) return NONKI_ERR_SHAPE;
    memset(out, 0, sizeof *out);
    out->n_ids = n_ids;

    out->log_d = (float *)nonki_alloc(a, sizeof(float) * (size_t)n_ids);
    out->d_hat = (int32_t *)nonki_alloc(a, sizeof(int32_t) * (size_t)n_ids);
    if (!out->log_d || !out->d_hat) return NONKI_ERR_ARENA;

    const size_t mark = a->used;
    nonki_status s = nonki_run_duration(w, a, ids, n_ids, out->log_d);
    if (s != NONKI_OK) return s;
    a->used = mark;                        /* duration の作業領域を返す */

    int32_t T = 0;
    for (int i = 0; i < n_ids; ++i) {
        if (d_fixed) {                       /* 測定用に外から d̂ を固定する */
            if (d_fixed[i] < NONKI_CLIP_LO || d_fixed[i] > NONKI_CLIP_HI)
                return NONKI_ERR_RANGE;
            out->d_hat[i] = d_fixed[i];
            T += out->d_hat[i];
            continue;
        }
        /* d̂ = clip[1,80](round(s_v · exp(log_d)))。**round は half-away-from-zero**
         * （C の roundf）。PyTorch の torch.round は half-to-even なので、
         * ちょうど .5 のときだけ結果が割れる。golden test で検出する */
        float v = roundf(s_v * expf(out->log_d[i]));
        if (v < NONKI_CLIP_LO) v = NONKI_CLIP_LO;
        if (v > NONKI_CLIP_HI) v = NONKI_CLIP_HI;
        out->d_hat[i] = (int32_t)v;
        T += out->d_hat[i];
    }
    if (!d_fixed) T -= nonki_mora_short_pauses(ids, n_ids, out->d_hat);   /* DLS-719: 逐次版と同じ */
    out->n_frames = T;
    out->n_samples = T * NONKI_HOP;

    out->c = (float *)nonki_alloc(a, sizeof(float) * NONKI_CDIM * (size_t)T);
    out->pcm = (float *)nonki_alloc(a, sizeof(float) * (size_t)out->n_samples);
    if (!out->c || !out->pcm) return NONKI_ERR_ARENA;

    const size_t mark2 = a->used;
    s = run_acoustic(w, a, ids, n_ids, bf, out->d_hat, T, out->c);
    if (s != NONKI_OK) return s;
    a->used = mark2;

    float *mag = (float *)nonki_alloc(a, sizeof(float) * NONKI_NBINS * (size_t)T);
    float *cv = (float *)nonki_alloc(a, sizeof(float) * NONKI_NBINS * (size_t)T);
    float *sv = (float *)nonki_alloc(a, sizeof(float) * NONKI_NBINS * (size_t)T);
    if (!mag || !cv || !sv) return NONKI_ERR_ARENA;
    const size_t mark3 = a->used;
    s = run_decoder(w, a, out->c, T, mag, cv, sv);
    if (s != NONKI_OK) return s;
    a->used = mark3;

    return istft(a, mag, cv, sv, T, out->pcm);
}

const char *nonki_strerror(nonki_status s) {
    switch (s) {
    case NONKI_OK: return "ok";
    case NONKI_ERR_MAGIC: return "SAAN ヘッダでない";
    case NONKI_ERR_VERSION: return "blob のバージョンが違う（int8 blob は v2 が要る。v1 = v0.2.0 以前のリリース。"
                                  "scripts/export_c_weights.py で作り直すこと）";
    case NONKI_ERR_MISSING: return "必要なテンソルが無い";
    case NONKI_ERR_SHAPE: return "shape が想定と違う";
    case NONKI_ERR_ARENA: return "arena が足りない";
    case NONKI_ERR_RANGE: return "音素ID が語彙外";
    }
    return "不明";
}

/* --- コンテキスト付きカーネル（ストリーミング用） -------------------------
 *
 * ⚠️ **積和の順序を一括版と揃える。** float の加算は非結合なので、
 * 順序が変わると bit 一致（D-029 の G2）が崩れる。そこで
 * 「x を [pad + T + pad] に展開してから既存カーネルを T+2pad 幅で呼び、
 * 中央 T フレームを取る」のではなく、**既存カーネルと同じループを、
 * 境界だけ left/right から読むように書く**。
 */

void nonki_conv1d_ctx(float *y, const float *x, const float *left,
                     const float *right, const float *W, const float *b,
                     int cin, int cout, int ksz, int T, float *scratch) {
    const int pad = ksz / 2;
    const int W2 = pad + T + pad;
    /* [cin][pad + T + pad] に展開する。**一括版が見るのと同じ値の並び**にした上で
     * 同一のループを回すので、積和の順序が一致する */
    for (int i = 0; i < cin; ++i) {
        float *dst = scratch + (size_t)i * W2;
        const float *src = x + (size_t)i * T;
        for (int k = 0; k < pad; ++k)
            dst[k] = left ? left[(size_t)i * pad + k] : 0.0f;
        memcpy(dst + pad, src, sizeof(float) * (size_t)T);
        for (int k = 0; k < pad; ++k)
            dst[pad + T + k] = right ? right[(size_t)i * pad + k] : 0.0f;
    }
    for (int o = 0; o < cout; ++o) {
        float *yo = y + (size_t)o * T;
        const float bias = b ? b[o] : 0.0f;
        for (int t = 0; t < T; ++t) yo[t] = bias;
        for (int i = 0; i < cin; ++i) {
            const float *xi = scratch + (size_t)i * W2;
            const float *wk = W + ((size_t)o * cin + i) * ksz;
            for (int k = 0; k < ksz; ++k) {
                const float wv = wk[k];
                if (wv == 0.0f) continue;
                for (int t = 0; t < T; ++t) yo[t] += wv * xi[t + k];
            }
        }
    }
}

void nonki_dwconv1d_ctx(float *y, const float *x, const float *left,
                       const float *right, const float *W,
                       int ch, int ksz, int T, float *scratch) {
    const int pad = ksz / 2;
    const int W2 = pad + T + pad;
    for (int i = 0; i < ch; ++i) {
        float *dst = scratch + (size_t)i * W2;
        const float *src = x + (size_t)i * T;
        for (int k = 0; k < pad; ++k)
            dst[k] = left ? left[(size_t)i * pad + k] : 0.0f;
        memcpy(dst + pad, src, sizeof(float) * (size_t)T);
        for (int k = 0; k < pad; ++k)
            dst[pad + T + k] = right ? right[(size_t)i * pad + k] : 0.0f;
    }
    for (int o = 0; o < ch; ++o) {
        float *yo = y + (size_t)o * T;
        const float *xi = scratch + (size_t)o * W2;
        const float *wk = W + (size_t)o * ksz;
        for (int t = 0; t < T; ++t) yo[t] = 0.0f;
        for (int k = 0; k < ksz; ++k) {
            const float wv = wk[k];
            for (int t = 0; t < T; ++t) yo[t] += wv * xi[t + k];
        }
    }
}

/* --- 段別プロファイラの実体（nonki_prof.h。NONKI_PROFILE=1 のときだけ） ------- */
#if NONKI_PROFILE
uint64_t nonki_prof_acc[NONKI_PROF_N];
uint32_t nonki_prof_cnt[NONKI_PROF_N];
uint64_t nonki_prof_n[NONKI_PROF_N];
uint64_t nonki_prof_acc_w[NONKI_PROF_N];
uint32_t nonki_prof_cnt_w[NONKI_PROF_N];
uint64_t nonki_prof_n_w[NONKI_PROF_N];

const char *nonki_prof_name(int id) {
    /* ⚠️ nonki_prof.h の enum と同じ順序。ずれると表の行名が入れ替わる */
    static const char *const names[NONKI_PROF_N] = {
        "STEP", "HF", "TOKEN", "AC", "DINP", "DEC", "HEAD", "ISTFT", "F0H", "EXC", "EXG", "EXF", "EXM",
        "LOOKUP", "QUANT", "WCOPY", "MAC", "DW", "CONV32", "GELU", "LN", "RELU",
        "PIPE", "INIT",
    };
    return (id >= 0 && id < NONKI_PROF_N) ? names[id] : "?";
}

void nonki_prof_reset(void) {
    memset(nonki_prof_acc, 0, sizeof nonki_prof_acc);
    memset(nonki_prof_cnt, 0, sizeof nonki_prof_cnt);
    memset(nonki_prof_n, 0, sizeof nonki_prof_n);
    memset(nonki_prof_acc_w, 0, sizeof nonki_prof_acc_w);
    memset(nonki_prof_cnt_w, 0, sizeof nonki_prof_cnt_w);
    memset(nonki_prof_n_w, 0, sizeof nonki_prof_n_w);
}
#endif
