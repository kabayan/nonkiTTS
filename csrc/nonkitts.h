/* nonkiTTS 推論コア（C99 / 依存なし）
 *
 * 論文 arXiv:2608.21378 の 3 段構成をそのまま実装する:
 *
 *   音素ID → Duration Dα → d̂ = clip[1,80](round(s_v·r))
 *          → Acoustic Aβ → c[40,T]
 *          → iSTFT Decoder Gγ → 22.05 kHz PCM
 *
 * 設計方針:
 *   - **malloc をコアで呼ばない。** 呼び出し側が arena を渡す（ESP32 で断片化させない）
 *   - 重みは SAAN 形式のバイナリを mmap / flash から読む（コピーしない）
 *   - fp32 でまず正しさを出す。int8 カーネルは golden test が通ってから
 *
 * ⚠️ **参照実装（`src/nonkitts/_param_reference.py`）と 1:1 で対応させること。**
 *   片方だけ直すと golden test が落ちる。それが検出手段。
 */
#ifndef NONKITTS_H
#define NONKITTS_H

#include <stddef.h>
#include <stdint.h>

#define NONKI_SR        22050
#define NONKI_HOP       256
#define NONKI_NFFT      1024
#define NONKI_NBINS     513      /* NFFT/2 + 1 */
#define NONKI_CDIM      40       /* c-line */
#define NONKI_DUR_W     32

/* MEM-7: duration net を窓分割するときの 1 窓で確定させるトークン数と、片側のハロー。
 *
 * ⚠️ **ハロー 12 は duration net の受容野そのもの**で、選べる値ではない。
 *    3 ブロック × (c1 k=5 + c2 k=5) = ブロックあたり ±4、proj は 1×1 で ±0 → ±12。
 *    `nonkitts_stream.c` の `TOK_HALO`（= 3·`TOK_PAD`）と同じ値である。
 * ⚠️ **1 足りないと「ほぼ合う」** — `log_d` は exp → round → clip[1,80] を通るので、
 *    ハロー 11 でも多くの文では `d_hat` が変わらず PCM も変わらない
 *    （[M-143](../docs/measurements.md#m-143) の陽性対照 P1: 350 ids で違う列 20/350 / max|Δ| 0.0133）。
 *    **判定は PCM の checksum ではなく `log_d` の memcmp で行うこと。**
 * K は arena と再計算のつり合いで選ぶ。**値を変えても出力は bit 一致する**:
 *    K=128 で 350 ids のピーク 63,840 B / 再計算 1.21×（`make -C csrc dur` が測る）。 */
#define NONKI_DUR_HALO  12
#ifndef NONKI_DUR_K
#define NONKI_DUR_K     128
#endif
/* DLS-349: モーラ F0 予測器（案 c。Duration と同じ DurBlock の積み重ね。`pred.*` のテンソル）。
 * 幅 40・6 段・出力 4（始・中・終の 3 点 + 無声の logit）。ハローは受容野そのもの: 6 ブロック × ±4 = ±24。
 * ⚠️ 1 足りない（23）と「ほぼ合う」ので、判定は `make -C csrc pred` が出力の memcmp で行う。 */
#define NONKI_PRED_W       40
#define NONKI_PRED_BLOCKS  6
#define NONKI_PRED_OUT     4
#define NONKI_PRED_HALO    24
/* DLS-474: 採る形（残差ブロック 3 段 + 両方向 GRU 幅 96）。blob に `pred.gru.f.wh` が在ればこの形で走る。
 * 残差ブロック 3 段の片側の受容野は 3 × 2 × 2 = 12。GRU は文の全体を通すので窓に分けない。 */
#define NONKI_PRED_GRU_BLOCKS 3
#define NONKI_PRED_GRU_HALO   12
#define NONKI_PRED_GRU_H      96
#ifndef NONKI_PRED_K
#define NONKI_PRED_K       128
#endif
#define NONKI_AC_W      48
/* GD（female1 の Acoustic。[D-247](../docs/decisions.md) / 設計の根拠は bmodel2.py の `DilatedRes`）:
 * トークンブロック 3 段の後・長さ展開の前に入る**音素段の膨張畳み込み**。
 *   y = conv_d1(h);  y = conv_dk(relu(y)) (k = 2..5);  h' = h + y
 * k=3・幅 48・bias あり。膨張は 1, 2, 4, 8, 16。**片側の受容野 = 1+2+4+8+16 = 31 音素**
 * （bmodel2.py の docstring の「±62」は誤り）。トークン段全体では 12 + 31 = 43。
 * blob に `acoustic.g.convs.{0..4}.weight / .bias` が在れば有効、無ければ従来どおり（後方互換）。 */
#define NONKI_GD_N      5
#define NONKI_GD_RF     31
/* decoder の幹の幅 W と pw1 の出力幅 E。出荷は 76 / 304。幅を変えた G（例 W228 / E912）は
 * `-DNONKI_DEC_W=228 -DNONKI_DEC_E=912` でビルドする（arena・作業領域がこの定数で決まる）。
 * ⚠️ blob と食い違うと nonki_conv1d_w が NONKI_ERR_SHAPE で止める。 */
#ifndef NONKI_DEC_W
#define NONKI_DEC_W     76
#endif
#ifndef NONKI_DEC_E
#define NONKI_DEC_E     304
#endif
#define NONKI_DEC_R     12       /* 条件付けのランク */
/* hdown の出力幅 = hout の入力幅。出荷（v4）は 48。G87（幅512の hdown/hout）は
 * `-DNONKI_DEC_HEAD=512` でビルドする。arena・hr の確保・stream の見積りがこの定数で決まるので
 * 実行時には変えられない。⚠️ blob と食い違うと nonki_conv1d_w が NONKI_ERR_SHAPE で止める。 */
#ifndef NONKI_DEC_HEAD
#define NONKI_DEC_HEAD  48
#endif
#define NONKI_POS_MAX   88       /* 音素内位置埋め込み */
#define NONKI_VOCAB     57       /* 日本語のデプロイ語彙（D-016）。出荷の v4 の埋め込みの行数 */
/* DLS-347: 語彙に `fy` を足した重み（案 c）は埋め込みが 58 行。**実際の行数は重みから読む**
 * （`nonki_weights_vocab`）。この上限は「読んでよい行数の天井」で、これを超える重みは 57 として扱う。 */
#define NONKI_VOCAB_CAP 96       /* 英語を足した語彙 85（DLS-517）が入る天井 */
#define NONKI_VOCAB_EN  85       /* 英語の重み（日本語の 58 + 英語 27）。モーラの区切りが英語の音節になる（DLS-520） */
#define NONKI_CLIP_LO   1
#define NONKI_CLIP_HI   80
/* 長さのスケール s_v。既定は D-019 の 1.2187f。`-DNONKI_S_V=1.0f` でビルドから差し替えられる
 * （G87/man1 は PC の採用経路が s_v=1.0。ESP-IDF は nonkitts_core の CMake が中継する）。 */
#ifndef NONKI_S_V
#define NONKI_S_V       1.2187f  /* D-019 */
#endif

typedef enum {
    NONKI_OK = 0,
    NONKI_ERR_MAGIC = -1,        /* SAAN ヘッダでない */
    NONKI_ERR_VERSION = -2,
    NONKI_ERR_MISSING = -3,      /* 必要なテンソルが無い */
    NONKI_ERR_SHAPE = -4,        /* shape が想定と違う */
    NONKI_ERR_ARENA = -5,        /* arena が足りない */
    NONKI_ERR_RANGE = -6         /* 音素ID が語彙外 */
} nonki_status;

/* 重みブロブ（読み取り専用。コアは書き換えない）
 *
 * version: 1 = 旧レイアウト（int8 conv 重みが [cout][cin][k]）/ **2 = S4 以降**
 *   （int8 conv 重みが [cout][k][align16(cin)] で 0 埋め。転置コピー無しで PIE に渡せる）。
 * ⚠️ **v1 の int8 blob は開けない**（NONKI_ERR_VERSION）。fp32 だけの v1（golden / ids）は開ける。 */
typedef struct {
    const uint8_t *base;
    size_t size;
    uint32_t n_tensors;
    uint32_t version;
    /* payload の別置き（`nonki_weights_set_alt`）。NULL なら全部 base から読む（既定） */
    const uint8_t *alt;
    uint64_t alt_off;
} nonki_weights;

/* 作業領域。**コアは malloc しない** */
typedef struct {
    uint8_t *buf;
    size_t size;
    size_t used;
    /* 高水位。`used` は mark/rollback で戻るので、**一時確保を見落とさない**
     * ためにこちらで測る（W8A8 の activation 作業領域がそれ）。init で 0 に戻る */
    size_t peak;
    /* **粘着する失敗フラグ。** 一度でも確保に失敗したら以降の `nonki_alloc` は
     * 必ず NULL を返す。これが無いと「大きい確保だけ失敗して、後続の小さい
     * 確保は成功する」ため、**呼び出し側が最後の 1 個しか NULL 検査していないと
     * init が成功を返したまま NULL を抱える**（実際に踏んだ。arena 175〜191 KB の
     * 15 サイズで再現）。ESP32 では「ログ無しで再起動」に化ける */
    int failed;
} nonki_arena;

/* 1 発話の中間結果へのポインタ（すべて arena 上） */
typedef struct {
    int32_t n_ids;
    int32_t n_frames;
    int32_t n_samples;
    float *log_d;       /* [n_ids] */
    int32_t *d_hat;     /* [n_ids] */
    float *c;           /* [NONKI_CDIM * n_frames] */
    float *pcm;         /* [n_samples] */
} nonki_output;

/* --- API ---------------------------------------------------------------- */

nonki_status nonki_weights_open(nonki_weights *w, const void *blob, size_t size);

/* blob 先頭からのオフセット `alt_off` 以降の payload を、`alt`（**同じバイト列 [alt_off, size) の写し**）
 * から読むようにする。ヘッダと `alt_off` より前のテンソルは base のまま。`alt = NULL` で元に戻す。
 * 用途: ESP32 で、毎チャンク読む大きな重み（hout など。blob の末尾にある）だけを速いメモリ（PSRAM）に置く。
 * ⚠️ `alt` は 16 B 境界、`alt_off` は 16 の倍数であること（int8 の重みを PIE が 16 B 単位で読む）。
 *    満たさなければ何もせず NONKI_ERR_SHAPE を返す。
 * ⚠️ 写しの中身はコアが検査しない（呼び出し側が memcmp などで確かめる）。 */
nonki_status nonki_weights_set_alt(nonki_weights *w, const void *alt, uint64_t alt_off);

/* 重みの語彙の大きさ（埋め込みの行数）。duration と acoustic の**小さい方**。
 * 出荷の v4 は 57（= NONKI_VOCAB）。語彙に `fy` を足した案 c の重みは 58。
 * ⚠️ 埋め込みが無い / fp32 でない / 行数が [NONKI_VOCAB, NONKI_VOCAB_CAP] の外 / バイト数が
 *    行数 × 幅 × 4 と合わない、のどれかなら **NONKI_VOCAB を返す**（今までと同じ範囲検査になる）。
 * ⚠️ テンソル検索を 2 回する。**1 発話に 1 回**（init / run）で呼び、pull の中では呼ばない。 */
int nonki_weights_vocab(const nonki_weights *w);

/* 名前でテンソルを引く。見つからなければ NULL。`dims` は 4 要素書かれる */
const void *nonki_tensor(const nonki_weights *w, const char *name,
                        uint32_t *dtype, uint32_t dims[4], uint64_t *nbytes);

void nonki_arena_init(nonki_arena *a, void *buf, size_t size);
void nonki_arena_reset(nonki_arena *a);

/* n_ids トークンを合成するのに必要な arena バイト数（上限）。
 * **実際に走らせる前にこれで足りるか確かめる**（ESP32 で OOM しないため） */
size_t nonki_arena_needed(int32_t n_ids);

/* 合成。`ids` は**生徒の埋め込みインデックス**（教師IDではない。D-016） */
nonki_status nonki_synthesize(const nonki_weights *w, nonki_arena *a,
                            const int32_t *ids, int32_t n_ids,
                            float s_v, nonki_output *out);

/* `d_fixed` に [n_ids] の d̂ を渡すと duration の推定を**上書き**する（NULL なら内部計算）。
 *
 * ⚠️ **測定専用の入口**。fp32 と int8 で d̂ が 1 トークンでもずれるとフレーム数が
 * 変わり、波形 SNR が定義できなくなる（held-out 24 文中 15 文でずれる）。
 * 「SNR が出ない = 実装バグ」と誤読しないため、比較時は fp32 側の d̂ に固定する。
 * `log_d` は上書きしても計算する（どれだけずれたかを見るため）。
 * 本番は `nonki_synthesize`（= これに NULL を渡す薄いラッパ）を使う。 */
nonki_status nonki_synthesize_d(const nonki_weights *w, nonki_arena *a,
                              const int32_t *ids, int32_t n_ids, float s_v,
                              const int32_t *d_fixed, nonki_output *out);

/* GD（音素段の膨張畳み込み。上の NONKI_GD_N の注記）が blob に在るか。 */
int nonki_has_gd(const nonki_weights *w);

/* 音素ごとの 48 次元の加算ベクトル `bf` [n_ids][NONKI_AC_W]（NULL なら加算しない）つきの合成。
 * 学習では bup(bf) = Conv1d(192→48, k=1)（bias 込み）の出力で、**端末ではホストで前もって計算して渡す**。
 * トークン埋め込みの直後に足す。`ids` と同じ長さ（intersperse の PAD も 1 行ずつ持つ）。
 * GD0 版（BERT なし）は NULL。`nonki_synthesize` / `nonki_synthesize_d` は NULL を渡す薄いラッパ。 */
nonki_status nonki_synthesize_bf(const nonki_weights *w, nonki_arena *a,
                               const int32_t *ids, int32_t n_ids, float s_v,
                               const float *bf, nonki_output *out);
nonki_status nonki_synthesize_dbf(const nonki_weights *w, nonki_arena *a,
                                const int32_t *ids, int32_t n_ids, float s_v,
                                const int32_t *d_fixed, const float *bf,
                                nonki_output *out);

const char *nonki_strerror(nonki_status s);

#endif /* NONKITTS_H */
