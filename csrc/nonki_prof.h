/* 段別プロファイラ（**既定は無効**。`-DNONKI_PROFILE=1` で有効になる）
 *
 * なぜ要るか: 実機（M5Stack CoreS3、第三者の報告）で W8A8 + PIE が **1.55× RT** と
 * 論文の 0.22× RT から 7 倍離れていた。1 チャンクの MAC 数（約 7.8 M）に対して
 * 34.6 M サイクルは **4.4 サイクル/MAC** で、PIE の理論値 1/16 サイクル/MAC とは
 * 70 倍離れている。**積和以外の何かが支配的**だと分かるが、どれかは測らないと分からない。
 *
 * 方式: 区間ごとに `nonki_prof_now()` の差を uint64 に足す。時計はプラットフォームが
 * 定義する（ESP32 = CCOUNT（サイクル）、ホスト = ns、QEMU = 仮想時間）。
 *
 * ⚠️ **QEMU で取った値はサイクルではない。** `-icount` なら命令数に比例した
 *    仮想時間になる。キャッシュミスも FPU の遅延も入らない。**実機の値と混ぜないこと。**
 * ⚠️ **計測自体のコスト**: 区間の出入りで `nonki_prof_now()` を 2 回呼ぶ
 *    （関数呼び出し + RSR CCOUNT）。`hout` は cout=1,539 なので出力チャネルごとの
 *    区間（WCOPY / MAC）は 1 チャンクに約 3,000 回入る。**細かい区間ほど過大に出る。**
 * ⚠️ **NONKI_PROFILE=0 ではマクロが `((void)0)` に展開され、コードは 1 バイトも変わらない。**
 *    `make -C csrc all-test` と `scripts/check_esp32_template.sh` はこの構成で回る。
 *
 * 区間は入れ子になっている（例: AC の中に QUANT / WCOPY / MAC / LN が入る）。
 * 段（STEP / HF / TOKEN / AC / DINP / DEC / HEAD / ISTFT）は互いに重ならず、
 * カーネル（LOOKUP / QUANT / WCOPY / MAC / DW / CONV32 / GELU / LN / RELU / PIPE）も
 * 互いに重ならない。**段の合計 ≒ STEP、カーネルの合計 ≒ STEP − その他** で読む。
 */
#ifndef NONKI_PROF_H
#define NONKI_PROF_H

#include <stddef.h>
#include <stdint.h>

#ifndef NONKI_PROFILE
#define NONKI_PROFILE 0
#endif

enum {
    /* --- 段（互いに重ならない。合計 ≒ STEP） --- */
    NONKI_PROF_STEP = 0,   /* step_chunk 全体（1 チャンク = CH フレーム） */
    NONKI_PROF_HF,         /* make_hf（TOKEN を含む） */
    NONKI_PROF_TOKEN,      /* tok_pipe_advance（token block 3 段のパイプ。S6 / T3 で「毎チャンク
                           * ±12 幅を再計算」から「TOK_K トークンずつ 1 回だけ」になった。
                           * 要素 = 新しく計算した出力トークン数） */
    NONKI_PROF_AC,         /* ac_step × 5 */
    NONKI_PROF_DINP,       /* dec_inp_step */
    NONKI_PROF_DEC,        /* dec_step × 5 */
    NONKI_PROF_HEAD,       /* hdown + gelu + hout */
    NONKI_PROF_ISTFT,      /* istft_push（irfft + OLA）と istft_pop */
    NONKI_PROF_F0H,        /* G_EXCITE: F0 ヘッド（Conv1d 76→32 k3 + GELU + Conv1d 32→2）。無効ビルドでは 0 回 */
    NONKI_PROF_EXC,        /* G_EXCITE: 励起の生成（e）+ 順 rFFT + 複素積。無効ビルドでは 0 回 */
    NONKI_PROF_EXG,        /* EXC の内訳: e の生成（ブロック）+ 窓の集め */
    NONKI_PROF_EXF,        /* EXC の内訳: 順 rFFT */
    NONKI_PROF_EXM,        /* EXC の内訳: Y との複素積 */
    /* --- カーネル（互いに重ならない。段の中に入る） --- */
    NONKI_PROF_LOOKUP,     /* nonki_tf / nonki_w（名前の組み立て + ヘッダの線形走査） */
    NONKI_PROF_QUANT,      /* nonki_quantize_act_i8p（W8A8 の活性化量子化） */
    NONKI_PROF_WCOPY,      /* nonki_conv1d_i8a の重みの転置/コピー（flash → wt） */
    NONKI_PROF_MAC,        /* nonki_conv1d_i8a の積和ループ（float の後処理込み） */
    NONKI_PROF_DW,         /* nonki_dwconv1d_i8a 全体（PIE に載らない 0.60%） */
    NONKI_PROF_CONV32,     /* nonki_conv1d / nonki_dwconv1d（fp32 / W8A32 経路） */
    NONKI_PROF_GELU,
    NONKI_PROF_LN,
    NONKI_PROF_RELU,
    NONKI_PROF_PIPE,       /* pipe_push / pipe_center（memmove / memcpy） */
    /* --- 発話ごとに 1 回 --- */
    NONKI_PROF_INIT,       /* nonki_stream_init（duration net 込み） */
    NONKI_PROF_N
};

#if NONKI_PROFILE
extern uint64_t nonki_prof_acc[NONKI_PROF_N];   /* 時計の差の合計 */
extern uint32_t nonki_prof_cnt[NONKI_PROF_N];   /* 区間に入った回数 */
extern uint64_t nonki_prof_n[NONKI_PROF_N];     /* 処理した要素数（QUANT / GELU / MAC など） */

/* --- 2 コア分割（DLS-205）--------------------------------------------------------
 * hout を別コアで計算すると、区間の出入りが 2 つの実行者から同時に起きる。非アトミックな
 * `+=` を共有すると加算が壊れる。そこで**実行者ごとにカウンタを分ける**:
 * 上の 3 本 = スロット 0（合成タスク）、下の `_w` 3 本 = スロット 1（hout の後半を担当する側）。
 * スロットは `nonki_prof_slot()`（0 か 1）が決める。**各配列は 1 つの実行者しか書かない**ので
 * 同期は要らない。合算は読む側がやる（⚠️ 区間は時間が重なるので、スロット 1 の時間を
 * スロット 0 に足すと壁時計を二重に数える。別の表として読むこと）。
 * ⚠️ 分割を使わないビルドでは `nonki_prof_slot()` は常に 0 を返せばよい。 */
extern uint64_t nonki_prof_acc_w[NONKI_PROF_N];
extern uint32_t nonki_prof_cnt_w[NONKI_PROF_N];
extern uint64_t nonki_prof_n_w[NONKI_PROF_N];
uint32_t nonki_prof_slot(void);   /* ⚠️ プラットフォームが定義する */

/* ⚠️ **プラットフォームが定義する。** コアは呼ぶだけ（依存を増やさない）。
 *    ESP32: esp_cpu_get_cycle_count() / ホスト: clock_gettime の ns */
uint32_t nonki_prof_now(void);

const char *nonki_prof_name(int id);
void nonki_prof_reset(void);

#define NONKI_PROF_BEGIN(id) const uint32_t nonki_prof_t_##id = nonki_prof_now()
#define NONKI_PROF_END(id) \
    do { const uint32_t d_ = (uint32_t)(nonki_prof_now() - nonki_prof_t_##id); \
         if (nonki_prof_slot()) { nonki_prof_acc_w[id] += d_; ++nonki_prof_cnt_w[id]; } \
         else { nonki_prof_acc[id] += d_; ++nonki_prof_cnt[id]; } } while (0)
#define NONKI_PROF_ADD(id, n) \
    do { if (nonki_prof_slot()) nonki_prof_n_w[id] += (uint64_t)(n); \
         else nonki_prof_n[id] += (uint64_t)(n); } while (0)
#else
#define NONKI_PROF_BEGIN(id) ((void)0)
#define NONKI_PROF_END(id)   ((void)0)
#define NONKI_PROF_ADD(id, n) ((void)0)
#endif

#endif /* NONKI_PROF_H */
