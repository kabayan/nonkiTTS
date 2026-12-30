/* K-7: 漢字かな交じり文 → 生徒インデックス列（端末側の全段）。
 *
 *   文 → jdict_analyze（K-2/K-3）→ jdict_entry_feature → mecab2njd
 *      → 8 段（K-4b）→ accent_apply（K-4）→ njd2jpcommon → make_label
 *      → label_ids_convert
 *
 * ⚠️ **ホスト（フル辞書）とは一致しない。** 枝刈りの分だけ必ず食い違う。
 *    **出荷構成（438,750 entries。D-044）では音素の 0.32%%／文の 14.77%%**（M-77）。
 *    **それは既知の代償**であって欠陥ではない。
 *    ⚠️ ここに書いていた **17.79%% は 370,863 entries のときの値**（M-74 / C-050）で、
 *    **今の構成の数ではない**。⚠️ **判断には音素単位（0.32%%）を使う** —
 *    文単位だと 1 音素の差も全崩れも同じ 1 件になる（C-058）。
 * ⚠️ **malloc を使う。** 取り込んだ Open JTalk が NJD / JPCommon を
 *    calloc で組むので避けられない。1 文あたりのピークは K-5 で実測（104,589 B）。
 */
#ifndef NONKI_KANJI_H
#define NONKI_KANJI_H

#include <stddef.h>
#include <stdint.h>
#include "jdict.h"
#include "accent.h"     /* accent_node_t（作業領域の大きさを静的に出すため） */
#include "label_ids.h" /* LABEL_IDS_SCRATCH_BYTES（T10(a) で arena へ移した分） */
#include "pred_feats.h" /* nonki_pf_vocab（DLS-474） */

/* 作業領域の寸法。⚠️ **nonki_kanji_workbytes() と 1:1**（関数はこの式をそのまま返す）。
 * マクロで持つのは、雛形（esp32/main/main.c）が `NONKI_ARENA_BYTES ≥ NONKI_KANJI_WORKBYTES`
 * （⚠️ **「+ 14,464」と書いてあったのは T10(a) の前の形。** その 14,464 B は
 *  WORKBYTES の中に入ったので、足すと二重計上になる = `NONKI_KANJI_T10_BSS_BYTES` は `0u`）
 * をコンパイル時に検査し、scripts/check_esp32_template.sh がホストで同じ式を評価するため（計画 T4）。
 *
 * ⚠️ **Viterbi の作業領域は 32 KB あれば held-out 298 文すべてで足りる**
 *    （16 KB だと 1 文落ちる。ホストで実測）。余裕を見て 48 KB 取る。
 * ⚠️ **トークン数の上限は 96。** ただしこれは**配列の寸法**であって
 *    入力の上限ではない（NJD 段はノードを増やすので下げられない）。
 *    **入力の上限は `NONKI_KANJI_MAX_INPUT_TOK`（44）**で、そちらが
 *    Open JTalk の一時ヒープを縛る（下の節。M-98）。 */
#define NONKI_KANJI_MAX_TOK    96
#define NONKI_KANJI_MAX_LABEL  512
#define NONKI_KANJI_KEY_MAX    1024
#define NONKI_KANJI_FEAT_MAX   320
#define NONKI_KANJI_VITERBI_N  (48u * 1024u)

/* --- Open JTalk の一時ヒープを縛る（M-98）---------------------------------
 *
 * ⚠️ **これは arena ではない。** `mecab2njd` 以降が calloc / strdup で取る分で、
 *    PSRAM がある板では PSRAM に落ちるが（oj_heap_psram.c）、
 *    **PSRAM の無い板では内部 DRAM から来る**。
 *
 * QEMU（PSRAM 無し）で文長を伸ばして低水位を測ると、**ids に比例する**:
 *
 *     OJ ヒープ = 197.6 B × ids + 924 B      （n=6 / R² = 0.99905。M-98）
 *
 * そして held-out 2,328 文で **ids ≤ 8 × 形態素 + 54** が例外なく成り立つ
 * （包絡。中央値は 8.07 ids/形態素）。この 2 つを繋ぐと、
 * **NJD 段に入る前に形態素数で縛れば OJ ヒープが縛れる**。
 *
 * ⚠️ **縛る場所はここしかない。** `jdict_analyze` は arena しか使わないので
 *    形態素数が分かった時点ではまだ 1 バイトも malloc していない。
 * ⚠️ **`NONKI_KANJI_MAX_TOK` を下げてはいけない。** あれは NJD 段の配列の寸法も
 *    兼ねていて、`njd_set_digit` などが**ノードを増やす**ので、下げると
 *    アクセント段が黙って切れる。入力トークンの上限は**別に持つ**。 */
#define NONKI_KANJI_IDS_PER_TOK   8      /* 包絡の傾き（実測 8.07 中央 / 8.84 最大） */
#define NONKI_KANJI_IDS_CONST     54     /* 包絡の切片（held-out 2,328 文で最小） */
#define NONKI_KANJI_OJ_B_PER_IDS  198    /* 197.6 を切り上げ */
#define NONKI_KANJI_OJ_B_CONST    1024   /* 924 を切り上げ */

/* 入力 1 文の形態素の上限。**44 で held-out の「喋れる文」を 6/2,314 = 0.26% 落とす**
 * （落ちるのは形態素 45/45/45/46/46/54 の 6 文。実測であって内挿ではない）。
 * ⚠️ 96 なら 0% だが、96 は OJ ヒープ 163,780 B を許してしまい、PSRAM 無しの
 *    実測空き 103,140 B を超える = **M-98 で踏んだ穴**。
 * ⚠️ 44 は `NONKI_KANJI_OJ_BUDGET_BYTES` 80 KB から逆算した上限でもある
 *    （45 にすると NONKI_KANJI_OJ_MAX_BYTES が予算を超え、下の _Static_assert で止まる）。 */
#ifndef NONKI_KANJI_MAX_INPUT_TOK
#define NONKI_KANJI_MAX_INPUT_TOK 44
#endif

/* その上限で OJ ヒープが最大いくつになるか（**上の包絡から算出**）。 */
#define NONKI_KANJI_OJ_MAX_BYTES \
    ((size_t)NONKI_KANJI_OJ_B_PER_IDS \
     * ((size_t)NONKI_KANJI_IDS_PER_TOK * NONKI_KANJI_MAX_INPUT_TOK \
        + NONKI_KANJI_IDS_CONST) \
     + NONKI_KANJI_OJ_B_CONST)

/* 内部 DRAM から OJ ヒープに回してよい予算。**PSRAM 無しの板向け。**
 * 既定 80 KB は QEMU 実測の空き 103,140 B（M-98）に 21 KB の余裕を残す値。 */
#ifndef NONKI_KANJI_OJ_BUDGET_BYTES
#define NONKI_KANJI_OJ_BUDGET_BYTES (80u * 1024u)
#endif

/* 16 B 境界への切り上げ（nonki_kanji.c の KJ_ALIGN16 と同じ）。 */
#define NONKI_KANJI_A16(x) ((((size_t)(x)) + 15u) & ~(size_t)15u)

/* K-7 のトークン表を arena から渡す構成（K-A / T10(a)）では、その分もここに入る。
 * ⚠️ **component の CMakeLists が LABEL_IDS_EXTERNAL_SCRATCH=1 を PUBLIC で定義する。**
 *    定義されていないビルドでは label_ids.c が自分の .bss を使うので 0。 */
#if defined(LABEL_IDS_EXTERNAL_SCRATCH) && LABEL_IDS_EXTERNAL_SCRATCH
#define NONKI_KANJI_K7_SCRATCH LABEL_IDS_SCRATCH_BYTES
#else
#define NONKI_KANJI_K7_SCRATCH ((size_t)0)
#endif

/* 素性文字列を並べる本数。⚠️ **`NONKI_KANJI_MAX_TOK`(96) ではなく
 * `NONKI_KANJI_MAX_INPUT_TOK`(44)。** `nonki_kanji_to_ids` は
 * `nt > NONKI_KANJI_MAX_INPUT_TOK` を**素性を作る前に**弾くので、
 * `nf ≤ nt ≤ 44` がコードで保証されている（96 本目は 1 度も書かれない）。
 * 96 × 320 = 30,720 B → 44 × 320 = **14,080 B**（−16,640。M-140）。
 * ⚠️ **NJD 段の `s_k4` は 96 のまま** — `njd_set_digit` がノードを増やすので、
 *    そちらは入力の形態素数では縛れない（[M-98](measurements.md#m-98) の注記と同じ理由）。 */
#define NONKI_KANJI_FEAT_TOK   NONKI_KANJI_MAX_INPUT_TOK

#define NONKI_KANJI_WORKBYTES \
    (NONKI_KANJI_A16((size_t)NONKI_KANJI_FEAT_TOK * NONKI_KANJI_FEAT_MAX) \
     + NONKI_KANJI_A16(sizeof(accent_node_t) * NONKI_KANJI_MAX_TOK) \
     + NONKI_KANJI_A16((size_t)NONKI_KANJI_KEY_MAX) \
     + NONKI_KANJI_A16(sizeof(jdict_token_t) * NONKI_KANJI_MAX_TOK) \
     + NONKI_KANJI_A16(sizeof(const char *) * NONKI_KANJI_MAX_LABEL) \
     + NONKI_KANJI_A16(NONKI_KANJI_K7_SCRATCH) \
     + NONKI_KANJI_VITERBI_N)

/* --- 高水位（M-141 の材料）------------------------------------------------
 *
 * `s_k4`（`accent_node_t` 524 B × 96 = **50,304 B**）は漢字経路の最大項だが、
 * **実際にいくつ使われるかを誰も測っていなかった**。寸法を決めているのは
 *   - ノード数 `NONKI_KANJI_MAX_TOK` 96（`njd_set_digit` がノードを増やすので
 *     入力の形態素数では縛れない = [M-98](measurements.md#m-98)）
 *   - 文字列幅 `ACCENT_STR_MAX` 64 / `ACCENT_PRON_MAX` 128
 * の 2 つで、**どちらも根拠が「余裕を見た値」**である。
 *
 * ⚠️ **これは測定用であって上限の代わりにはならない。** 見た入力での最大に
 *    すぎないので、寸法を下げる判断には「何文見たか」を必ず添えること。 */
typedef struct {
    int n_utt;          /* 見た発話数 */
    int nt;             /* 形態素（Viterbi の出力） */
    int nf;             /* 素性（≤ nt ≤ NONKI_KANJI_MAX_INPUT_TOK） */
    int nk;             /* **NJD ノード**（s_k4 の本数） */
    int nl;             /* ラベル（s_lab の本数） */
    int pos, ctype, cform, orig, pron, read;   /* 各フィールドの最長（バイト・NUL 除く） */
} nonki_kanji_hwm_t;

/* 累積の高水位。起動から今までの最大。NULL は返さない。 */
const nonki_kanji_hwm_t *nonki_kanji_hwm(void);

typedef enum {
    NONKI_KANJI_OK = 0,
    NONKI_KANJI_ERR_KEY      = -1,  /* 鍵に符号化できない */
    NONKI_KANJI_ERR_ANALYZE  = -2,  /* 経路が張れない */
    NONKI_KANJI_ERR_FEATURE  = -3,  /* 素性を復元できない */
    NONKI_KANJI_ERR_IDS      = -4,  /* ids の生成に失敗 */
    NONKI_KANJI_ERR_TOO_LONG = -5   /* 内部バッファを超えた */
} nonki_kanji_status;

/* 起動時に 1 回。作業領域を確保する（PSRAM 優先）。0 なら失敗。
 * ⚠️ **.bss には置けない**（DRAM が 419 KB 足りない。G19 で実測）。 */
int nonki_kanji_init(void);

/* 確保する作業領域のバイト数（**最低限これだけ要る**）。NONKI_KANJI_WORKBYTES と同じ値を返す
 * （マクロは静的検査用、関数は実行時のログ用。`make -C csrc label-ids` と check_esp32_template.sh §10 が両方を見る）。 */
size_t nonki_kanji_workbytes(void);

/* arena が `arena_n` バイトのとき、実際に Viterbi へ渡るバイト数（ログ用）。
 * ⚠️ **workbytes() と違って「余りも全部渡す」実際の値**。T10(a) で
 *    固定長の配列を arena へ移したぶんここが減るので、起動ログに出して
 *    「減りすぎていないか」を人が見られるようにしてある。 */
size_t nonki_kanji_vitbytes(size_t arena_n);

/* 桁区切りのカンマを NUL 終端の s の上で落とし、新しい長さを返す（辞書経路が text2mecab の前に呼ぶ）。
 * 対象: 「1〜3 桁の数字、その後にカンマ + 3 桁の数字の組が 1 つ以上、その後に数字も『カンマ + 数字』も続かない」並び。
 *       数の前が数字・「数字 + カンマ」・「数字 + 小数点」のときは対象にしない。数字・カンマ・小数点は半角と全角の両方。
 * 例: 3,000円 → 3000円、３，０００ → ３０００、3,000.5 → 3000.5。1,2,3 / 1,0000 / 1,000,00 / 1234,567 はそのまま。
 * ホストの写し: src/nonkitts/digit_comma.py（同じ規則。変えるときは両方）。 */
size_t nonki_kanji_strip_digit_commas(char *s);

/* 端末の切り方で解析する（ids を作る経路と bake_ids_tool の --seg が使う）。拗音の直前と ・ の前後で未知語を扱う旗を付ける。
 * 未知語を ・ で切ると形態素が増えるので、NONKI_KANJI_MAX_INPUT_TOK を超えた文だけは ・ で切らずに解析し直す（DLS-717）。
 * src は key にする前の文（・ の有無を、解析の前に見る。arena の上にあってよい）。戻り値は jdict_analyze_ex2 と同じ。 */
int nonki_kanji_analyze(const jdict_t *d, const jdict_t *user, const uint8_t *src, size_t src_n, const uint8_t *key, size_t key_n,
                        void *arena, size_t arena_n, jdict_token_t *out, int max_out);

/* 記号を読みのある語に替えて dst に書き、長さを返す（辞書経路が桁区切りのカンマの後・text2mecab の前に呼ぶ）。
 * dst に入らなければ (size_t)-1（1 B の記号が最大 12 B になる）。src と dst は重ねない。src は NUL 終端。
 * 式（数と演算子だけの並びに = + × ÷ * がある）の - → 引く、/ → ÷、* → ×。負の数の - → マイナス。1 つだけの = → イコール、# → シャープ。
 * 分数の 1/2 → 2分の1、24/365 → 24時間365日（分子 < 分母、約分できない、分母が 10 以下か 32 以上。DLS-687）。
 * 数の後ろの単位 1kg → 1キログラム、100mb → 100ミリバール、100MB → 100メガバイト、60km/h → 60キロメートル毎時、25℃ → 25度（DLS-725）。
 * 電話番号・郵便番号・日付・範囲（090-1234-5678、100-0001、2026-12-18、12/18、3-4人、10時-12時）と USB-C はそのまま。
 * ホストの写し: src/nonkitts/symbol_reading.py（規則の全文と例もそこ。変えるときは両方）。 */
size_t nonki_kanji_read_symbols(char *dst, size_t cap, const char *src);

/* 作業領域は呼び出し側が渡す（Viterbi 用。K-2 の arena）。 */
nonki_kanji_status nonki_kanji_to_ids(const jdict_t *d,
                                    const char *text, size_t nbytes,
                                    void *arena, size_t arena_n,
                                    int32_t *ids, int32_t ids_cap,
                                    int32_t *n_ids, int *n_tokens);

/* ユーザー辞書つき（DLS-308）。user == NULL なら nonki_kanji_to_ids と同じ。 */
nonki_kanji_status nonki_kanji_to_ids_ex(const jdict_t *d, const jdict_t *user,
                                       const char *text, size_t nbytes,
                                       void *arena, size_t arena_n,
                                       int32_t *ids, int32_t ids_cap,
                                       int32_t *n_ids, int *n_tokens);

/* --- オプション（DLS-347。案 c = 教師なしの生徒用。既定は 0 = 出荷の v4 と同じ）----------------------
 *
 * NONKI_KANJI_OPT_KEEP_FY: 「フュ」の fy を hy に置き換えず、語彙末尾の 58 番目（id 57）として出す。
 * NONKI_KANJI_OPT_KATA_R4: 辞書が複数のノードに切ったカタカナ語（表層がカタカナだけのノードの連続。
 *   フィラー 1 ノードも含む）を **1 つのアクセント句の 1 語**にして、**尾高**（核 = 最後のモーラ）にする。
 *   1 つの辞書語として引けたカタカナ語と、1 モーラの語は変えない。
 *
 * ⚠️ どちらも**案 c の重みで学習した ids の作り方**で、出荷の v4 には掛けない。
 *    `nonki_kanji_opts_for_weights()` が重みの語彙（埋め込みの行数）から決める: **58 行 → 両方 / 57 行 → 0**。 */
#define NONKI_KANJI_OPT_KEEP_FY 1u
#define NONKI_KANJI_OPT_KATA_R4 2u

/* 入力は nonki_kanji_to_ids_ex と同じ。opts は NONKI_KANJI_OPT_*。opts == 0 なら _ex と同じ結果（bit 一致）。 */
nonki_kanji_status nonki_kanji_to_ids_opt(const jdict_t *d, const jdict_t *user,
                                        const char *text, size_t nbytes,
                                        void *arena, size_t arena_n,
                                        int32_t *ids, int32_t ids_cap,
                                        int32_t *n_ids, int *n_tokens,
                                        unsigned opts);

/* DLS-474: ids と一緒に、高さを予測する部分の入力に足す文の情報の列も作る（csrc/pred_feats.h）。
 * pv = 文字列の列の語彙（声の重みの blob から `nonki_mora_f0_vocab` で引く。NULL なら文字列の列は全部 1）。
 * pf = 列の置き場 [ids_cap * NONKI_PF_NCOL]（NULL なら `nonki_kanji_to_ids_opt` と同じ）。arena の外に置くこと。
 * *pf_ok = 1 列が付いた / 0 辞書の語のモーラの数が ids のモーラの数と合わず全部 0。ids は `_opt` と同じ値。 */
nonki_kanji_status nonki_kanji_to_ids_pf(const jdict_t *d, const jdict_t *user,
                                       const char *text, size_t nbytes,
                                       void *arena, size_t arena_n,
                                       int32_t *ids, int32_t ids_cap,
                                       int32_t *n_ids, int *n_tokens,
                                       unsigned opts,
                                       const nonki_pf_vocab *pv, uint8_t *pf, int *pf_ok);

/* DLS-642: _pf に、ユーザー辞書の行の 5 列目（拍の高低、節 pitch）を記号ごとの符号の列にしたものを足す（csrc/mora_f0.h の NONKI_PITCH_*）。
 * pitch = 置き場 [ids_cap]（NULL なら `_pf` と同じ）。arena の外に置くこと。合成の前に `nonki_mora_f0_set_pitch` に渡す。
 * *pitch_ok = 高低を当てた語の数（> 0）/ 0 高低を持つ語が無い（列は全部 0）/ -1 高低を持つ語はあったが 1 語も当てられず全部 0
 * （語のモーラの数の合計が ids のモーラの数と合わない、語の高低の拍の数が語のモーラの数と違う、置き場が足りない）。
 * DLS-719: 読点・中黒の間の位置には NONKI_PITCH_PAUSE（つないだ中黒は _JOIN）を置く。*pitch_ok とは関係なく付くので、
 * 呼び出し側は *pitch_ok が 0・-1 でも pitch を合成に渡す（印も高低も無い列は渡しても音が変わらない）。ユーザー辞書が無くても付く。
 * 拍の数の違う語・置き場に入らない語だけは高低なし（予測のまま）にして、他の語には当てる。pf と pitch は互いに独立（片方だけでもよい）。 */
#define NONKI_KANJI_PITCH_POOL 256   /* 1 文で高低を持つ語の拍の合計の上限（超えた語は高低なし = 予測のまま、*pitch_ok = -1） */
nonki_kanji_status nonki_kanji_to_ids_pfp(const jdict_t *d, const jdict_t *user,
                                        const char *text, size_t nbytes,
                                        void *arena, size_t arena_n,
                                        int32_t *ids, int32_t ids_cap,
                                        int32_t *n_ids, int *n_tokens,
                                        unsigned opts,
                                        const nonki_pf_vocab *pv, uint8_t *pf, int *pf_ok,
                                        uint8_t *pitch, int *pitch_ok);

/* 重みの語彙の大きさ（nonki_weights_vocab の値）から opts を決める。57 以下 → 0、それより大きい → 両方。
 * ⚠️ 判定は「埋め込みの行数が 57 を超える」だけ。案 c で語彙を 58 にしたのは fy を足したからで、
 *    R4 は同じ学習データの作り方の一部。**fy 以外の理由で語彙を増やす重みを作るなら、ここを
 *    重みのヘッダのフラグに替えること**（今は予約フィールドを使っていない）。 */
unsigned nonki_kanji_opts_for_vocab(int vocab);

const char *nonki_kanji_strerror(nonki_kanji_status s);

#endif /* NONKI_KANJI_H */
