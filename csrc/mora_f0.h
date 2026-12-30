/* DLS-349: 案 c のモーラ F0（端末側）。
 *   (b) build_moras  — 生徒 ID 列 → モーラ表（トークン範囲 [a, b]、pos = b）
 *   (c) frame_input  — モーラ表 + 予測器の出力 + d̂ の累積から、任意のフレーム区間 [f0, f1) の 3 ch 入力
 *       ch0 = 折れ線（3 点 p=[0,.5,1] の線形補間）/ ch1 = 無声の印 0/1 / ch2 = 折れ線 − 始〜終の直線
 *
 * 参照は案 c の m0lib.build_moras と pred/V/vlib.frame_input（.workflows。git 管理外）。
 * 段 2 後半: コアの CORE に入れ、stream / 一括版の両方が下の (d)(e)(f) を通る（参照実装を 2 つ持たない）。
 * ゲートは `make -C csrc moras` / `frame-in`（.workflows の資産が要るので all-test の外）と `make -C csrc casec`。 */
#ifndef NONKI_MORA_F0_H
#define NONKI_MORA_F0_H

#include <stdint.h>
#include "nonkitts.h"
#include "pred_feats.h"

typedef struct { uint16_t a, b; } nonki_mora;       /* トークン範囲 [a, b]（b = 母音・撥音・促音の位置 = 予測器を引く pos） */

typedef struct {
    float v[3];        /* 始・中・終（正規化済みの値） */
    uint8_t unv;       /* 無声 0/1 */
} nonki_mora_f0;

/* 無声の判定は sigmoid(logit) > 0.8（DLS-348）。logit の閾値 = ln(0.8/0.2) = ln 4 */
#define NONKI_MORA_UNV_LOGIT_THR 1.3862943611198906f
int nonki_mora_unvoiced(float logit);

/* ids[n] → mo[cap]。モーラ数を返す（負 = 失敗: -1 範囲外の id / -2 cap 不足）。
 * anom は参照実装の anom（子音が母音に続かないまま次の区切りに来た回数）。NULL 可 */
int nonki_build_moras(const int32_t *ids, int n, nonki_mora *mo, int cap, int *anom);
/* 英語（語彙 85）の音節。区間の b は母音（予測器を引く pos）。DLS-520 */
int nonki_build_syllables_en(const int32_t *ids, int n, nonki_mora *mo, int cap, int *anom);

/* DLS-527（レシピの moraF0.qext）: フレームの区間の終わりのトークンを fe[n_mora] に書く（moralib.frame_moras と 1 対 1）。
 * 「？」系の記号の直前のモーラだけ、記号と直後の `_` まで延ばす。他のモーラは fe = b。 */
void nonki_mora_frame_ends(const int32_t *ids, int n, const nonki_mora *mo, int n_mora, uint16_t *fe);
/* blob に印の tensor mora.qext（DT_BYTES 1 B）があれば 1 */
int nonki_mora_qext(const nonki_weights *w);

/* フレーム区間 [f0, f1) の入力を out[3][f1 - f0]（行 c = out + c*(f1-f0)）に書く。
 * bnd[0..n_ids] は d̂ の累積（bnd[0] = 0, bnd[t+1] = bnd[t] + d[t]）。f1 <= bnd[n_ids] でなければ NONKI_ERR_RANGE。
 * 区間は他の区間に依存しない（モーラ外のフレームの「直前を保持」はモーラ表の逆引きで求める）。
 * fe は nonki_mora_frame_ends の出力（モーラ k の区間 = bnd[a]..bnd[fe[k]+1]）。NULL なら b（今までどおり）。 */
nonki_status nonki_mora_frame_input(const nonki_mora *mo, const uint16_t *fe, const nonki_mora_f0 *mf, int n_mora,
                                  const int32_t *bnd, int n_ids, int f0, int f1, float *out);

/* --- (d)(e)(f) stream / 一括版で共有する部分（DLS-349 段 2 後半）------------------------------ */

/* 案 c の blob か。bit0 = `pred.emb.weight`（fp32・幅 NONKI_PRED_W）が在る / bit1 = `acoustic.fp.weight`（fp32 (48,3,1)）が在る。
 * 0 = どちらも無い（v4・既存 female2 は 0）/ 3 = 案 c / 1 か 2 = **片方だけ在る壊れた blob**（呼び出し側がエラーにする）。
 * 在っても型・大きさが違うものはビットを立てない（= 3 にならず止まる）。 */
int nonki_mora_f0_state(const nonki_weights *w);
/* 予測器の重みが int8 か（`pred.head.weight` の型が fp32 でない）。arena の見積もりが act 作業領域を含めるかを決める */
int nonki_mora_f0_quant(const nonki_weights *w);

/* n ids のモーラ表の上限。canonical な ids は音素の間に `_` が入るので、母音・撥音・促音は 1 つおき以上に離れる。
 * これを超える ids（隣り合う母音など）は prepare が NONKI_ERR_SHAPE で止まる。 */
#define NONKI_MORA_CAP(n) (((n) + 1) / 2)

/* ids から予測器を 1 回通し（窓分割。`nonki_run_pred`）、モーラ表 mo[cap] と各モーラの (V 3 点, 無声) mf[cap] を埋める。
 * 一時領域は arena の現在位置から取って**呼び出しの前の位置に戻す**。*n_mora にモーラ数。
 * 失敗: NONKI_ERR_RANGE（語彙外の id）/ NONKI_ERR_SHAPE（cap 不足）/ NONKI_ERR_ARENA / NONKI_ERR_MISSING。 */
nonki_status nonki_mora_f0_prepare(const nonki_weights *w, nonki_arena *a, const int32_t *ids, int n,
                                 nonki_mora *mo, nonki_mora_f0 *mf, int cap, int *n_mora);
/* prepare と同じで、予測した値のうち先頭の min(モーラ数, ovr_n) 個を ovr[] で置き換える（歌の入口。DLS-580）。
 * 置き換えは予測の直後で、集計（nonki_mora_f0_last_stat）と声の高さのずらしより前。ovr == NULL（または ovr_n <= 0）なら prepare そのもの。
 * `nonki_mora_f0_prepare` はこれを ovr = NULL で呼ぶ薄いラッパ。 */
nonki_status nonki_mora_f0_prepare_ovr(const nonki_weights *w, nonki_arena *a, const int32_t *ids, int n,
                                     nonki_mora *mo, nonki_mora_f0 *mf, int cap, int *n_mora,
                                     const nonki_mora_f0 *ovr, int ovr_n);

/* 予測した F0 に全モーラ・全 3 点で一律に足すずらし（正規化値の単位。DLS-393 の声の高さ）。
 * 正規化値は (log2 F0 − 平均) / sd なので、n 半音 = n / (12·sd)。`nonki_pitch_shift(半音, sd)` がその換算。
 * 既定は 0（= 何も足さず、出力は今と bit 一致）。prepare が読む = `nonki_stream_init*` の**前**に設定する（init の中で予測器を走らせる）。
 * 設定は次に変えるまで残る（発話をまたぐ）。sd は声ごとの値（その声の mora-f0.npz の sd）。 */
void  nonki_mora_f0_set_shift(float shift);
float nonki_mora_f0_get_shift(void);
static inline float nonki_pitch_shift(float semitones, float sd) { return semitones / (12.0f * sd); }

/* prepare が arena の上に一時的に取る量（出力 [4][n] + 1 窓）。arena の見積もり用。
 * quant は bit0 = 予測器の重みが int8（nonki_mora_f0_quant）、bit1 = 採る形（nonki_mora_f0_gru。DLS-474）。 */
size_t nonki_mora_f0_prepare_bytes(int n, int quant);

/* DLS-477: 採る形の予測器の作業領域を arena の外に置く（16 B 境界の領域。端末では PSRAM）。n 記号の文に要る大きさは
 * `nonki_mora_f0_scratch_bytes(n, quant)`。置き場が足りる文では prepare は arena から取らず、`nonki_mora_f0_prepare_bytes` は 0 を返す
 * （= `nonki_stream_arena_peak_ex` の見積もりも今の形より増えない）。足りない文・渡していないときは今までどおり arena から取る。
 * 設定は次に変えるまで残る。NULL で外す。値は置き場によらない。 */
void nonki_mora_f0_set_scratch(void *buf, size_t nbytes);
size_t nonki_mora_f0_scratch_bytes(int n, int quant);

/* `-DNONKI_GRU_RECURRENT_SRAM=1` のコアだけが持つ（旗が無ければ関数も無い。nonkitts.c の冒頭を見る）。
 * 合成開始前に一度設定する。int8 GRU の実行中だけ、片方向分の重みを 16 B 境界の領域に借りる。
 * 確保関数が NULL を返したときは元の重みを使う。予測中には設定を変えない。 */
#if defined(NONKI_GRU_RECURRENT_SRAM) && NONKI_GRU_RECURRENT_SRAM
void nonki_mora_f0_set_recurrent_allocator(void *(*alloc)(size_t), void (*release)(void *));
#endif

/* DLS-474: 予測器が採る形（残差ブロック 3 段 + 両方向 GRU）か。blob に `pred.gru.f.wh` が在れば 1。 */
int nonki_mora_f0_gru(const nonki_weights *w);
/* 次の prepare（= 次の `nonki_stream_init*` / 一括版）の 1 回だけが使う、記号ごとの文の情報の列 [n_ids][NONKI_PF_NCOL]（pred_feats.h）。
 * prepare が使ったら外れる（発話をまたいで残らない）。渡さなければ全部 0（情報なし）で走る。n_ids が prepare の ids の数と
 * 違えば prepare が NONKI_ERR_SHAPE で止まる。採る形でない blob では使われない。pf は prepare が終わるまで生かしておくこと。 */
void nonki_mora_f0_set_feats(const uint8_t *pf, int n_ids);
/* DLS-642（want:28）: 次の prepare の 1 回だけが使う、記号ごとの拍の高低の符号 code[n_ids]（ユーザー辞書の行の 5 列目を
 * 端末の入口が広げたもの）。拍の値は b（母音・撥音・促音）の位置の符号で決める:
 *   0 予測のまま / 1 L = (L, L, L) / 2 H = (H, H, H) / 3 下がり = (H, (H+L)/2, L)。それ以外の値は 0 と同じ。
 *   H / L は、その文で予測した拍の 3 点の平均の 85 / 15 百分位（np.percentile の linear と同じ式。double で求めて float にする）。
 *   無声の印は予測のまま。置き換えは予測の直後で、歌の入口（ovr）・集計・声の高さのずらしより前。
 * 1〜3 の拍が 1 つも無ければ何もしない（= 渡さないときと bit 一致）。prepare が使ったら外れる。n_ids が prepare の ids の数と
 * 違えば prepare が NONKI_ERR_SHAPE で止まる。作業領域は取らない（arena の見積もりは変わらない）。 */
enum { NONKI_PITCH_KEEP = 0, NONKI_PITCH_L = 1, NONKI_PITCH_H = 2, NONKI_PITCH_FALL = 3,
/* DLS-719: 拍でなく、文の途中の間の記号 `_`（直前の音素の後ろの 0 に続く 0）の位置に置く印。
 *   4 短い間（読点・中黒）: 間の長さ（直前の 0 と合わせた 2 記号ぶん）を NONKI_PAUSE_SHORT_FR フレームまでにする。
 *   5 つなぐ間（1 句にまとめた中黒）: 4 と同じ長さで、高さの予測器にはこの記号を見せない（間の手前で高さが落ちないように）。 */
       NONKI_PITCH_PAUSE = 4, NONKI_PITCH_PAUSE_JOIN = 5 };
#ifndef NONKI_PAUSE_SHORT_FR
#define NONKI_PAUSE_SHORT_FR 9        /* 9 x 256 / 22050 = 104 ms */
#endif
/* 次の prepare に渡してある列の印 4・5 に従って d_hat を縮める（長さの予測の直後、prepare の前に呼ぶ）。-> 減ったフレームの数。
 * 列が無い・ids の数が違う・印が無いときは何もしない（= 今と bit 一致）。予測が元から短ければそのまま。 */
int32_t nonki_mora_short_pauses(const int32_t *ids, int32_t n_ids, int32_t *d_hat);
void nonki_mora_f0_set_pitch(const uint8_t *code, int n_ids);
/* 上の当て方そのもの（prepare が呼ぶ。試験から直接呼べるよう公開） */
void nonki_mora_pitch_apply(nonki_mora_f0 *mf, const nonki_mora *mo, int M, const uint8_t *code, int n_ids);
/* 直前の prepare が出した値の集計（突き合わせ用。声の高さのずらしを足す前）: モーラの数・無声の数・3 点の値の和・絶対値の和。 */
typedef struct { int n_mora, n_unv; double sum, sum_abs; } nonki_mora_f0_stat;
const nonki_mora_f0_stat *nonki_mora_f0_last_stat(void);
/* 文字列の列の語彙（blob の `pred.fv.pos` / `.cform` / `.chain`。dtype 3 = バイト列）を引く。在った列の数を返す。 */
int nonki_mora_f0_vocab(const nonki_weights *w, nonki_pf_vocab *v);

/* `acoustic.fp.weight`（fp32 [48][3]）。無ければ NULL */
const float *nonki_mora_fp_weight(const nonki_weights *w);

/* hf[c * stride + k] += Σ_j fpw[c*3 + j] · f[j * ncols + k]（c < 48, k < ncols）。
 * 参照は `h = h + fp(f0)`（Conv1d(3→48, k=1, bias 無し)。和は j 昇順）。音素内位置の加算の**直後**に呼ぶ。 */
void nonki_mora_fp_add(const float *fpw, float *hf, int stride, int ncols, const float *f);

#endif
