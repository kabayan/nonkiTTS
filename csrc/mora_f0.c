/* DLS-349: 案 c のモーラ F0（端末側）。説明は mora_f0.h */
#ifdef NONKI_MORA_OVR   /* ホストの測定用のビルド（make tail_synth_ovr）だけ。実機と他のホストの道具には入らない */
#include <stdio.h>
#include <stdlib.h>
#endif
#include <string.h>
#include "mora_f0.h"
#include "mora_table.h"
#include "pred_feats.h"
#include "nonkitts_internal.h"

int nonki_mora_unvoiced(float logit) { return logit > NONKI_MORA_UNV_LOGIT_THR; }

/* m0lib.build_moras と 1 対 1:
 *   `_` は飛ばす / 母音 → (pend があれば pend、無ければ p, p) を出して pend を消す /
 *   撥音・促音 → (p, p)（pend があれば anom++）/ 記号 → pend を消す（pend があれば anom++）/
 *   それ以外（子音）→ pend = p（pend があれば anom++）。最後に pend が残れば anom++ */
int nonki_build_moras(const int32_t *ids, int n, nonki_mora *mo, int cap, int *anom) {
    int m = 0, an = 0, pend = -1;
    for (int p = 0; p < n; ++p) {
        if (ids[p] < 0 || ids[p] >= NONKI_MORA_VOCAB) return -1;
        const uint8_t c = kNonkiMoraCls[ids[p]];
        if (c == NONKI_MORA_PAD) continue;
        if (c == NONKI_MORA_VOW || c == NONKI_MORA_STAND) {
            if (c == NONKI_MORA_STAND && pend >= 0) ++an;
            if (m >= cap) return -2;
#ifdef NONKI_MORA_TEST_NO_PEND   /* 陽性対照: 子音の保持を捨てる（本番では定義しない） */
            mo[m].a = (uint16_t)p;
#else
            mo[m].a = (uint16_t)((c == NONKI_MORA_VOW && pend >= 0) ? pend : p);
#endif
            mo[m].b = (uint16_t)p;
            ++m; pend = -1;
        } else if (c == NONKI_MORA_MARK || c == NONKI_MORA_QMARK) {
            if (pend >= 0) ++an;
            pend = -1;
        } else {
            if (pend >= 0) ++an;
            pend = p;
        }
    }
    if (pend >= 0) ++an;
    if (anom) *anom = an;
    return m;
}

/* DLS-527: フレームの区間の終わりのトークン fe[M]。moralib.frame_moras と 1 対 1:
 *   モーラ k の b の後ろを `_` を飛ばして見て、次が「？」系の記号なら、その記号と直後に続く `_` までを区間に含める。
 *   モーラ表 (a, b) は変えない（b は予測器を引く位置・文の情報の列の範囲）。英語の重みには使わない（呼び出し元が止める）。 */
void nonki_mora_frame_ends(const int32_t *ids, int n, const nonki_mora *mo, int n_mora, uint16_t *fe) {
    for (int k = 0; k < n_mora; ++k) {
        int p = mo[k].b + 1;
        while (p < n && kNonkiMoraCls[ids[p]] == NONKI_MORA_PAD) ++p;
        if (p < n && kNonkiMoraCls[ids[p]] == NONKI_MORA_QMARK) {
            ++p;
            while (p < n && kNonkiMoraCls[ids[p]] == NONKI_MORA_PAD) ++p;
            fe[k] = (uint16_t)(p - 1);
        } else {
            fe[k] = mo[k].b;
        }
    }
}

int nonki_mora_qext(const nonki_weights *w) {
    uint32_t dt = 0; uint64_t nb = 0;
    return nonki_tensor(w, "mora.qext", &dt, NULL, &nb) != NULL && dt == 3u && nb == 1u;
}

/* 英語の音節（DLS-517・520）。scripts/v5/moralib.py の build_syllables_en と 1 対 1:
 *   語彙 85 の id で分ける: 0 = PAD（2 つ続けば休止 `_` = 語の境目）/ 1 2 3 84 = 境目（^ $ ? |）/ 67..81 = 母音 /
 *   82 83 = 強勢 / それ以外 = 子音。音節 = (頭, 母音)。頭 = 直前の母音の後の最初の子音か強勢（無ければ母音）。
 *   語の末尾の子音はどの音節にも入れない。母音の無い語（子音だけ）を anom に数える。 */
int nonki_build_syllables_en(const int32_t *ids, int n, nonki_mora *mo, int cap, int *anom) {
    int m = 0, an = 0, start = -1, has_v = 0, has_c = 0, prev_pad = 0;
    for (int p = 0; p <= n; ++p) {
        int32_t v = p < n ? ids[p] : 2;   /* 末尾で境目を 1 回 */
        if (v < 0 || v >= 85) return -1;
        if (v == 0) {
            if (!prev_pad) { prev_pad = 1; continue; }
            v = 84;                        /* PAD の 2 つ目 = 休止 = 語の境目 */
        }
        prev_pad = 0;
        if (v >= 67 && v <= 81) {
            if (m >= cap) return -2;
            mo[m].a = (uint16_t)(start >= 0 ? start : p);
            mo[m].b = (uint16_t)p;
            ++m; start = -1; has_v = 1;
        } else if (v == 1 || v == 2 || v == 3 || v == 84) {
            if (has_c && !has_v) ++an;
            start = -1; has_v = 0; has_c = 0;
        } else {
            if (start < 0) start = p;
            if (v != 82 && v != 83) has_c = 1;
        }
    }
    if (anom) *anom = an;
    return m;
}

/* モーラ m の (折れ線, 無声, 残差) を、そのモーラの i 番目のフレーム（全 L フレーム）で求める。
 * u = (i + 0.5) / L。ch0 = np.interp(u, [0,.5,1], V)、ch2 = ch0 − (V0 + (V2 − V0)·u)。
 * np.interp は区間 [xp[j], xp[j+1]) の slope·(x − xp[j]) + fp[j]（x = 0.5 は j = 1）。 */
static void mora_value(const nonki_mora_f0 *f, int i, int L, float *ch0, float *ch1, float *ch2) {
    const float u = ((float)i + 0.5f) / (float)L;
    float pw;
    if (u < 0.5f) pw = (f->v[1] - f->v[0]) / 0.5f * u + f->v[0];
    else          pw = (f->v[2] - f->v[1]) / 0.5f * (u - 0.5f) + f->v[1];
    const float lin = f->v[0] + (f->v[2] - f->v[0]) * u;
    *ch0 = pw; *ch1 = (float)f->unv; *ch2 = pw - lin;
}

nonki_status nonki_mora_frame_input(const nonki_mora *mo, const uint16_t *fe, const nonki_mora_f0 *mf, int n_mora,
                                  const int32_t *bnd, int n_ids, int f0, int f1, float *out) {
#define MO_END(k) (fe ? fe[k] : mo[k].b)                 /* フレームの区間の終わりのトークン（fe = NULL は今までどおり b） */
    if (f0 < 0 || f1 < f0 || f1 > bnd[n_ids]) return NONKI_ERR_RANGE;
    const int N = f1 - f0;
    float *o0 = out, *o1 = out + N, *o2 = out + 2 * N;
    if (n_mora == 0) {                                   /* 参照: 全フレーム (0, 1, 0) */
        for (int j = 0; j < N; ++j) { o0[j] = 0.0f; o1[j] = 1.0f; o2[j] = 0.0f; }
        return NONKI_OK;
    }
    /* f0 を含む、または f0 の直前までで最後の（長さ > 0 の）モーラを二分探索: 開始フレーム <= f0 の最後 */
    int lo = 0, hi = n_mora;                             /* 開始 <= f0 を満たす最大の添字 + 1 */
    while (lo < hi) {
        const int mid = (lo + hi) / 2;
        if (bnd[mo[mid].a] <= f0) lo = mid + 1; else hi = mid;
    }
    int m = lo - 1;                                      /* -1 = f0 が先頭モーラより前 */
    for (int j = 0; j < N; ++j) {
        const int t = f0 + j;
        /* 次のモーラの開始に達したら進める（長さ 0 のモーラは参照が飛ばすのでここでも飛ばす） */
        while (m + 1 < n_mora && bnd[mo[m + 1].a] <= t) ++m;
        /* t を覆う最後のモーラ、無ければ「直前を保持」する対象（長さ > 0 のうち最後） */
        int k = m;
        while (k >= 0 && bnd[MO_END(k) + 1] - bnd[mo[k].a] <= 0) --k;
        if (k < 0) {                                     /* 先頭モーラより前: (V0[0], unv0, 0) */
            o0[j] = mf[0].v[0]; o1[j] = (float)mf[0].unv; o2[j] = 0.0f;
            continue;
        }
        const int s = bnd[mo[k].a], e = bnd[MO_END(k) + 1], L = e - s;
        const int i = (t < e) ? (t - s) : (L - 1);       /* 覆われていなければ最後のフレームの値を保持 */
        mora_value(&mf[k], i, L, &o0[j], &o1[j], &o2[j]);
    }
#undef MO_END
    return NONKI_OK;
}

/* --- stream / 一括版で共有する部分 ------------------------------------------------------- */

int nonki_mora_f0_state(const nonki_weights *w) {
    uint32_t dt = 0, d[4] = {0, 0, 0, 0};
    uint64_t nb = 0;
    int st = 0;
    const void *e = nonki_tensor(w, "pred.emb.weight", &dt, d, &nb);
    if (e && dt == 0u && d[1] == (uint32_t)NONKI_PRED_W && d[0] > 0u && nb == (uint64_t)d[0] * d[1] * 4u) st |= 1;
    if (nonki_mora_fp_weight(w)) st |= 2;
    return st;
}

const float *nonki_mora_fp_weight(const nonki_weights *w) {
    uint32_t dt = 0; uint64_t nb = 0;
    const void *f = nonki_tensor(w, "acoustic.fp.weight", &dt, NULL, &nb);
    return (f && dt == 0u && nb == (uint64_t)NONKI_AC_W * 3u * 4u) ? (const float *)f : NULL;
}

int nonki_mora_f0_quant(const nonki_weights *w) {
    uint32_t dt = 0; uint64_t nb = 0;
    const void *p = nonki_tensor(w, "pred.head.weight", &dt, NULL, &nb);
    return p && dt != 0u;
}

static float g_mora_shift = 0.0f;
void  nonki_mora_f0_set_shift(float shift) { g_mora_shift = shift; }
float nonki_mora_f0_get_shift(void) { return g_mora_shift; }

int nonki_mora_f0_gru(const nonki_weights *w) { return nonki_pred_is_gru(w); }

static nonki_mora_f0_stat g_mora_stat;
const nonki_mora_f0_stat *nonki_mora_f0_last_stat(void) { return &g_mora_stat; }

/* DLS-474: 次の prepare の 1 回だけが使う、記号ごとの文の情報の列（使ったら外す。発話をまたいで残さない） */
static const uint8_t *g_mora_pf = NULL;
static int g_mora_pf_n = 0;
void nonki_mora_f0_set_feats(const uint8_t *pf, int n_ids) { g_mora_pf = pf; g_mora_pf_n = pf ? n_ids : 0; }

int nonki_mora_f0_vocab(const nonki_weights *w, nonki_pf_vocab *v) {
    static const char *const name[NONKI_PF_NSTR] = { "pred.fv.pos", "pred.fv.cform", "pred.fv.chain" };
    int n = 0;
    for (int i = 0; i < NONKI_PF_NSTR; ++i) {
        uint32_t dt = 0; uint64_t nb = 0;
        const void *p = nonki_tensor(w, name[i], &dt, NULL, &nb);
        v->s[i] = NULL; v->nb[i] = 0;
        if (!p || dt != 3u) continue;
        v->s[i] = (const char *)p; v->nb[i] = (size_t)nb;
        ++n;
    }
    return n;
}

/* DLS-642（want:28）: 次の prepare の 1 回だけが使う、記号ごとの拍の高低の符号（使ったら外す。発話をまたいで残さない） */
static const uint8_t *g_mora_pitch = NULL;
static int g_mora_pitch_n = 0;
void nonki_mora_f0_set_pitch(const uint8_t *code, int n_ids) { g_mora_pitch = code; g_mora_pitch_n = code ? n_ids : 0; }

/* 位置 i が文の途中の間 `_` で、印 4・5 が付いているか（0 の 2 つ組の後ろ側） */
static int mora_pause_code(const int32_t *ids, const uint8_t *code, int32_t i) {
    return i > 0 && ids[i] == 0 && ids[i - 1] == 0 && (code[i] == NONKI_PITCH_PAUSE || code[i] == NONKI_PITCH_PAUSE_JOIN) ? code[i] : 0;
}
int32_t nonki_mora_short_pauses(const int32_t *ids, int32_t n_ids, int32_t *d_hat) {
    int32_t cut = 0;
    if (!g_mora_pitch || g_mora_pitch_n != n_ids) return 0;
    for (int32_t i = 1; i < n_ids; ++i) {
        const int32_t tot = d_hat[i - 1] + d_hat[i];
        if (!mora_pause_code(ids, g_mora_pitch, i) || tot <= NONKI_PAUSE_SHORT_FR) continue;
        d_hat[i - 1] = NONKI_PAUSE_SHORT_FR / 2;
        d_hat[i] = NONKI_PAUSE_SHORT_FR - NONKI_PAUSE_SHORT_FR / 2;
        cut += tot - NONKI_PAUSE_SHORT_FR;
    }
    return cut;
}

/* 拍 m の 3 点の平均（double。raw/20261215_script_kansai-auto2-fix.py の np.mean と同じ順で足す） */
static double mora_mean(const nonki_mora_f0 *f) { return ((double)f->v[0] + (double)f->v[1] + (double)f->v[2]) / 3.0; }

/* 平均の小さい方から k 番目（0 始まり）。作業領域を取らないよう数えて選ぶ（拍の数は数百まで、M^2 回の比較） */
static double mora_kth(const nonki_mora_f0 *mf, int M, int k) {
    for (int i = 0; i < M; ++i) {
        const double x = mora_mean(&mf[i]);
        int lt = 0, le = 0;
        for (int j = 0; j < M; ++j) { const double y = mora_mean(&mf[j]); lt += y < x; le += y <= x; }
        if (lt <= k && k < le) return x;
    }
    return mora_mean(&mf[0]);                     /* 来ない */
}

/* np.percentile(x, q)（既定の linear）: 位置 q/100·(M−1) の前後を線形補間 */
static double mora_percentile(const nonki_mora_f0 *mf, int M, double q) {
    const double pos = q / 100.0 * (double)(M - 1);
    const int lo = (int)pos;
    const double a = mora_kth(mf, M, lo);
    if (lo + 1 >= M) return a;
    const double b = mora_kth(mf, M, lo + 1);
    return a + (b - a) * (pos - (double)lo);
}

void nonki_mora_pitch_apply(nonki_mora_f0 *mf, const nonki_mora *mo, int M, const uint8_t *code, int n_ids) {
    int any = 0;
    for (int m = 0; m < M; ++m) if (mo[m].b < n_ids && code[mo[m].b] >= 1 && code[mo[m].b] <= 3) { any = 1; break; }
    if (!any) return;                             /* 当てる拍が無ければ値を読むことも無い（= 今と bit 一致） */
    const float H = (float)mora_percentile(mf, M, 85.0), L = (float)mora_percentile(mf, M, 15.0);
    const float mid = (float)(((double)H + (double)L) / 2.0);
    for (int m = 0; m < M; ++m) {
        if (mo[m].b >= n_ids) continue;
        switch (code[mo[m].b]) {
        case NONKI_PITCH_L:    mf[m].v[0] = L; mf[m].v[1] = L;   mf[m].v[2] = L; break;
        case NONKI_PITCH_H:    mf[m].v[0] = H; mf[m].v[1] = H;   mf[m].v[2] = H; break;
        case NONKI_PITCH_FALL: mf[m].v[0] = H; mf[m].v[1] = mid; mf[m].v[2] = L; break;
        default: break;                           /* 0 = 予測のまま。無声の印はどの符号でも予測のまま */
        }
    }
}

/* DLS-719: つなぐ間（印 5）のある文で、その記号を抜いた ids と文の情報の列を置く所 */
static size_t join_bytes(int n) { return NONKI_ALIGN16(sizeof(int32_t) * (size_t)n) + NONKI_ALIGN16((size_t)n * NONKI_PF_NCOL); }

static size_t prepare_bytes_full(int n, int quant) {
    const size_t out = NONKI_ALIGN16(sizeof(float) * (size_t)NONKI_PRED_OUT * (size_t)n) + join_bytes(n);
    if (quant & 2) return out + nonki_pred_gru_bytes(n, quant & 1);
    return out + nonki_pred_window_bytes_ex(n, quant & 1);
}

/* DLS-477: 採る形の予測器の作業領域を arena の外（端末では PSRAM）に置く。予測器は文の頭で 1 回走るだけなので、
 * 合成の本体が使う arena（内部 DRAM）を大きくせずに済む。置き場が足りる文では arena から 1 バイトも取らない。 */
static void *g_mora_scratch = NULL;
static size_t g_mora_scratch_n = 0;
void nonki_mora_f0_set_scratch(void *buf, size_t nbytes) { g_mora_scratch = buf; g_mora_scratch_n = buf ? nbytes : 0; }
size_t nonki_mora_f0_scratch_bytes(int n, int quant) { return prepare_bytes_full(n, quant | 2) + 64; }

size_t nonki_mora_f0_prepare_bytes(int n, int quant) {
    if ((quant & 2) && g_mora_scratch && g_mora_scratch_n >= nonki_mora_f0_scratch_bytes(n, quant)) return 0;
    return prepare_bytes_full(n, quant);
}

nonki_status nonki_mora_f0_prepare(const nonki_weights *w, nonki_arena *a, const int32_t *ids, int n,
                                 nonki_mora *mo, nonki_mora_f0 *mf, int cap, int *n_mora) {
    return nonki_mora_f0_prepare_ovr(w, a, ids, n, mo, mf, cap, n_mora, NULL, 0);
}

nonki_status nonki_mora_f0_prepare_ovr(const nonki_weights *w, nonki_arena *a, const int32_t *ids, int n,
                                     nonki_mora *mo, nonki_mora_f0 *mf, int cap, int *n_mora,
                                     const nonki_mora_f0 *ovr, int ovr_n) {
    /* DLS-642: 拍の高低の符号は入口で受け取って外す（どの経路で戻っても次の発話に残さない）。長さは一時領域を取る前に確かめる */
    const uint8_t *pc = g_mora_pitch;
    const int pcn = g_mora_pitch_n;
    g_mora_pitch = NULL; g_mora_pitch_n = 0;
    if (pc && pcn != n) return NONKI_ERR_SHAPE;   /* 別の発話の列を黙って使わない */
    /* 英語の重み（語彙 85）は英語の音節（DLS-520）、それ以外は日本語のモーラ */
    const int M = nonki_weights_vocab(w) == NONKI_VOCAB_EN ? nonki_build_syllables_en(ids, n, mo, cap, NULL)
                                                           : nonki_build_moras(ids, n, mo, cap, NULL);
    if (M == -1) return NONKI_ERR_RANGE;
    if (M < 0) return NONKI_ERR_SHAPE;
    const size_t mark = a->used;
    const int gru = nonki_pred_is_gru(w);
    nonki_arena aux, *pa = a;                     /* 採る形で外の置き場が足りるときは、そこで走らせる（見積もり nonki_mora_f0_prepare_bytes と同じ条件） */
    if (gru && nonki_mora_f0_prepare_bytes(n, 2 | (nonki_mora_f0_quant(w) ? 1 : 0)) == 0) {
        nonki_arena_init(&aux, g_mora_scratch, g_mora_scratch_n);
        pa = &aux;
    }
    const uint8_t *pf = NULL;
    if (gru) {
        const int pfn = g_mora_pf_n;
        pf = g_mora_pf;
        g_mora_pf = NULL; g_mora_pf_n = 0;
        if (pf && pfn != n) return NONKI_ERR_SHAPE;     /* 別の発話の列を黙って使わない */
    }
    /* DLS-719: つなぐ間は予測器に見せない（ids と列から抜いて走らせる。モーラの数は変わらない） */
    int np = n;
    const int32_t *pids = ids;
    if (pc) for (int i = 0; i < n; ++i) np -= mora_pause_code(ids, pc, i) == NONKI_PITCH_PAUSE_JOIN;
    if (np < n) {
        int32_t *ci = (int32_t *)nonki_alloc(pa, sizeof(int32_t) * (size_t)n);
        uint8_t *cf = (uint8_t *)nonki_alloc(pa, (size_t)n * NONKI_PF_NCOL);
        if (!ci || !cf) return NONKI_ERR_ARENA;
        for (int i = 0, k = 0; i < n; ++i) {
            if (mora_pause_code(ids, pc, i) == NONKI_PITCH_PAUSE_JOIN) continue;
            ci[k] = ids[i];
            if (pf) memcpy(cf + (size_t)k * NONKI_PF_NCOL, pf + (size_t)i * NONKI_PF_NCOL, NONKI_PF_NCOL);
            ++k;
        }
        pids = ci;
        if (pf) pf = cf;
    }
    float *out = (float *)nonki_alloc(pa, sizeof(float) * (size_t)NONKI_PRED_OUT * (size_t)np);
    if (!out) return NONKI_ERR_ARENA;
    if (gru) NONKI_TRY(nonki_run_pred_gru(w, pa, pids, pf, np, out));
    else     NONKI_TRY(nonki_run_pred(w, a, pids, np, out));
    for (int m = 0, i = 0, skip = 0; m < M; ++m) {
        if (np < n) for (; i < mo[m].b; ++i) skip += mora_pause_code(ids, pc, i) == NONKI_PITCH_PAUSE_JOIN;
        const int p = mo[m].b - skip;             /* 予測器を引く位置 = 母音・撥音・促音 */
        for (int j = 0; j < 3; ++j) mf[m].v[j] = out[(size_t)j * (size_t)np + (size_t)p];
        mf[m].unv = (uint8_t)nonki_mora_unvoiced(out[(size_t)3 * (size_t)np + (size_t)p]);
    }
    if (pc) nonki_mora_pitch_apply(mf, mo, M, pc, n);   /* DLS-642: 拍の高低の符号。予測の直後・測定用の書き換えと歌の入口より前 */
#ifdef NONKI_MORA_OVR
    {   /* 測定用（DLS-471#a1）: 予測器の値を書き出す（環境変数 NONKI_MORA_DUMP）/ 外から渡した値に置き換える（NONKI_MORA_OVERRIDE）。
         * 1 行 = 1 モーラ `v0 v1 v2 unv`。行の数がモーラの数と合わなければ SHAPE */
        const char *dp = getenv("NONKI_MORA_DUMP"), *op = getenv("NONKI_MORA_OVERRIDE");
        if (dp) { FILE *f = fopen(dp, "w"); if (!f) return NONKI_ERR_MISSING;
                  for (int m = 0; m < M; ++m) fprintf(f, "%.9g %.9g %.9g %d\n", mf[m].v[0], mf[m].v[1], mf[m].v[2], (int)mf[m].unv);
                  fclose(f); }
        if (op) { FILE *f = fopen(op, "r"); if (!f) return NONKI_ERR_MISSING;
                  for (int m = 0; m < M; ++m) { int u; float x;
                      if (fscanf(f, "%f %f %f %d", &mf[m].v[0], &mf[m].v[1], &mf[m].v[2], &u) != 4) { fclose(f); return NONKI_ERR_SHAPE; }
                      mf[m].unv = (uint8_t)(u != 0);
                      if (m == M - 1 && fscanf(f, "%f", &x) == 1) { fclose(f); return NONKI_ERR_SHAPE; } }
                  fclose(f); }
    }
#endif
    if (ovr) {   /* 歌の入口（DLS-580。nonki_sing_ctl の mora）: モーラごとの高さの入力を外から与える。集計・ずらしより前 */
        for (int m = 0; m < M && m < ovr_n; ++m) mf[m] = ovr[m];
    }
    {   /* 突き合わせ用の集計（ずらしを足す前の値。端末のログとホストの値を比べる。DLS-474） */
        double s = 0.0, sa = 0.0; int nu = 0;
        for (int m = 0; m < M; ++m) { nu += mf[m].unv; for (int j = 0; j < 3; ++j) { s += mf[m].v[j]; sa += mf[m].v[j] < 0.0f ? -(double)mf[m].v[j] : (double)mf[m].v[j]; } }
        g_mora_stat.n_mora = M; g_mora_stat.n_unv = nu; g_mora_stat.sum = s; g_mora_stat.sum_abs = sa;
    }
    if (g_mora_shift != 0.0f)                     /* 声の高さ（半音）。0 のときは触らない = 従来と bit 一致 */
        for (int m = 0; m < M; ++m) for (int j = 0; j < 3; ++j) mf[m].v[j] += g_mora_shift;
    a->used = mark;
    *n_mora = M;
    return NONKI_OK;
}

void nonki_mora_fp_add(const float *fpw, float *hf, int stride, int ncols, const float *f) {
    for (int c = 0; c < NONKI_AC_W; ++c) {
        const float w0 = fpw[c * 3 + 0], w1 = fpw[c * 3 + 1], w2 = fpw[c * 3 + 2];
        float *row = hf + (size_t)c * (size_t)stride;
        for (int k = 0; k < ncols; ++k) {
            float acc = w0 * f[k];
            acc += w1 * f[(size_t)ncols + k];
            acc += w2 * f[(size_t)2 * ncols + k];
            row[k] += acc;
        }
    }
}
