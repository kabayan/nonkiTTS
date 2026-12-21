/* nonkiTTS に歌わせるための、曲のテキストの解釈・長さと高さの計画・音量の補正。
 *
 * ESP-IDF にも OS にも依存しない C99。ブラウザ版（js/nonki_web5.c）が使う。端末でも同じ実装で歌える。
 * 静的な領域は持たない。作業領域は呼び出し側が確保して渡す（端末では PSRAM）。グローバル変数も持たない。
 *
 * 流れ:
 *   nk_sing_parse()        曲のテキスト（かな:音名:拍）を、句（休符で区切る）と単位（1 かな = 1 モーラ）にする
 *   nk_sing_adapt_voice()  曲の移調と止める位置を、歌う声に合わせる（基準の声以外で歌うとき）
 *   nk_sing_arm()          1 句ぶんの計画を、作業領域の中の nonkiTTS のコアの歌の入口 w->ctl（nonki_sing_ctl、csrc/nonkitts_stream.h）に仕掛ける
 *     → nonki_stream_init_sing(..., &w->ctl) の中で、長さの予測の直後に計画が走る（音符に合わせた長さ・高さ・モーラの高さの入力）
 *     ⚠️ ふつうの nonki_stream_init* に w->ctl を渡さなければ歌の設定は効かない（外す手続きは要らない）
 *   nk_sing_level()        1 句の PCM の、小さい音を持ち上げる
 *
 * 曲のテキストの書式は、bpm= / transpose= / 歌詞:音名:拍 / -:R:拍 / # 以降はコメント と、次の行:
 *   key=<半音>   全体の移調（声の高さに合わせる）。書けば、呼び出し側が渡す既定の移調の代わりに使う。音符より前に書く
 *   hold=<N>     音の中の位置を止めるフレーム（1〜32）。書けば、声の既定値の代わりに使う
 *   title=<曲名>  曲の名前（行の終わりまで。歌には使わない）
 *   lang=en      英語の曲。無いか lang=ja なら日本語。音符より前に書く
 *
 * 英語の曲（lang=en）の歌詞は音素の譜で、1 音符 = 1 音節:
 *   D.AE1:G3:1 SH.IH0.NG.|:E4:1      記号を . でつなぐ。記号は ARPA の音素（母音は強勢の数字 0〜2 つき、子音は数字なし）と
 *                                    | （語の境目）・_ （休止）・? （疑問の終わり）。1 つの音符に母音はちょうど 1 つ
 * 端末は歌詞を音素にしない。nk_sing_phrase_ids が記号を ids（英語の前処理 en_text_to_ids と同じ並び）に戻す。
 * 記号の表は csrc/en_front.c の 1 つ（en_symbol_ids）。日本語の曲は今までと同じ（呼び出し側が nonki_g2p で句のかなを ids にする）。
 *
 * 声ごとの歌い方の値（nk_sing_voice）は、声の重みを測って決めた値で、js/voices.json の sing にある。
 * 曲の key= の行と、呼び出し側が nk_sing_parse に渡す既定の移調（ジングルベルは key=5、どんぐりころころ・春よ来い は key=0、既定は 5）、曲の hold= の行（3 曲とも 3）は、
 * 「基準の声 female2pf（既定の移調 5・止める位置 3）で歌うときの値」と読む。別の声で歌うときは nk_sing_adapt_voice() が声に合わせて直す。
 * 基準の声と、値の無い声では曲の移調と止める位置をそのまま使う。
 */
#ifndef NK_SING_H
#define NK_SING_H

#include <stddef.h>
#include <stdint.h>
#include "nonkitts.h"
#include "nonkitts_stream.h"     /* nonki_sing_ctl（歌の入口） */
#include "mora_f0.h"

#ifdef __cplusplus
extern "C" {
#endif

#define NK_SING_MAX_UNITS   640      /* 1 曲の単位（モーラ）の上限 */
#define NK_SING_MAX_PHRASES 96       /* 1 曲の句の上限 */
#define NK_SING_TEXT_BYTES  4096     /* 句ごとのかな（NUL 終端）を並べる領域 */
#define NK_SING_MAX_FRAMES  4096     /* 1 句のフレームの上限（約 47 秒） */
#define NK_SING_MAX_MORAS   128      /* 1 句のモーラの上限 */
#define NK_SING_MAX_IDS     600      /* 1 句の記号の上限 */

typedef struct { float hz, t0, dur; } nk_sing_unit;           /* 高さ（Hz。移調込み）・始まり（曲の頭から秒）・長さ（秒） */
typedef struct { uint16_t first, count, text_off; } nk_sing_phrase;

#define NK_SING_LANG_JA 0
#define NK_SING_LANG_EN 1

typedef struct {
    float bpm, total_s;
    int transpose, n_units, n_phrases, text_used;
    int lang;                /* NK_SING_LANG_JA / NK_SING_LANG_EN（lang= の行） */
    int key;                 /* 実際に使った移調（key= の行があればその値、無ければ渡された既定） */
    int hold;                /* hold= の行の値。無ければ -1（声の既定を使う） */
    nk_sing_unit unit[NK_SING_MAX_UNITS];
    nk_sing_phrase phrase[NK_SING_MAX_PHRASES];
    char text[NK_SING_TEXT_BYTES];
} nk_sing_song;

/* 声ごとの値と歌い方。v_slope / v_icpt は、その声の話し声で求めた「モーラの高さの入力 v = v_slope·ln(Hz) + v_icpt」 */
typedef struct {
    float v_slope, v_icpt;
    int pos_hold;            /* 音の中の位置をこのフレームで止める（0 = 止めない） */
    int vibrato;             /* 0 / 1 */
    int level;               /* 小さい音の持ち上げ 0 / 1 */
    int key;                 /* 既定の移調（半音）。曲の真ん中を声のふだんの高さに寄せる値 */
} nk_sing_voice;

/* 声ごとの値の求め方（日本語の声は js/songs/ の日本語の 3 曲の歌詞を使う）:
 *   v_slope / v_icpt  話し声（曲の歌詞を読ませた句）の、母音の有声のフレームの ln Hz の平均 x と、予測されたモーラの高さ v の中の点 y に直線を当てる
 *   key               曲の真ん中（S01 の音符の中央値 329.6 Hz）を、話し声の中央の高さに寄せる半音（12·log2(話し声の中央 / 329.6)）。耳で選んだ値があればそれ
 *   pos_hold          位置 1〜8 で全曲を歌わせ、補正前に句の中央の 0.14 倍を下回る音（n_quiet）が最少のもの（3 曲では、曲ごとの数の最大が最少のもの）
 * 下の値は幅 512 の重みを S01・S02・S03 の 3 曲で測ったもの。 */

/* 女性の声 female2pf-v5 の 3 曲の測定値。2 つの役目がある:
 *   - 記録に値が無い声の既定
 *   - 基準の声: 曲の key と hold はこの声で歌うときの値。nk_sing_adapt_voice が別の声の値との差を反映する */
#define NK_SING_VOICE_FEMALE2PF { 3.964873f, -23.717542f, 3, 1, 1, 5 }
/* man2pf-v5 の 3 曲の測定値。移調 -7 は耳で選んだ値 */
#define NK_SING_VOICE_MAN2PF    { 6.316722f, -32.927394f, 2, 1, 1, -7 }

/* 1 句ぶんの作業領域。呼び出し側が確保する（約 40 KB） */
typedef struct {
    /* nonkiTTS のコアの歌の入口。nk_sing_arm が作り直して plan_cb / plan_ctx を入れる。plan_cb（nonki_stream_init_sing の中で走る）が
     * f0 / f0_n / mora / mora_n / pos_hold を、この作業領域の f0[] / mf[] を指して埋める。呼び出し側は &w->ctl を init に渡すだけ */
    nonki_sing_ctl ctl;
    const nk_sing_unit *u; int n;                 /* この句の単位 */
    nk_sing_voice voice;
    int lang;                                     /* 曲の言語。英語は音節を nonki_build_syllables_en で数える（コアの歌の高さの入力と同じ数え方） */
    int status;                                   /* 計画の結果: 0 = 成功 / 負 = 失敗（NK_SING_ERR_*） */
    int n_ids, n_mora, n_frames, lead;            /* lead = 句の頭の拍より前に出るフレーム数 */
    int n_quiet;                                  /* nk_sing_level が数えた、持ち上げても足りない音（句の中央の 0.14 倍未満）の数 */
    nonki_mora mo[NK_SING_MAX_MORAS];
    nonki_mora_f0 mf[NK_SING_MAX_MORAS];
    int32_t d[NK_SING_MAX_IDS];                   /* 計画した長さ（音量の補正が使う） */
    float f0[NK_SING_MAX_FRAMES];                 /* フレームごとの高さ（Hz） */
    float rms[NK_SING_MAX_FRAMES];                /* 音量の補正の作業用 */
    float gx[NK_SING_MAX_MORAS], gg[NK_SING_MAX_MORAS];
    int lv_k, lv_np, lv_ng, lv_seg;               /* nk_sing_level_feed の進み: 次に測るモーラ / 測った数 / 倍率を決めた数 / 補間の区間 */
    size_t lv_done;                               /* 倍率を掛け終えた標本の数 */
} nk_sing_work;

/* 曲の頭からここまでの母音の大きさ（小さい順）。nk_sing_level_feed が、小さい音の基準（中央の値）に使う。曲の頭で n = 0 にする */
#define NK_SING_HIST 640
typedef struct { float v[NK_SING_HIST]; int n; } nk_sing_hist;

#define NK_SING_ERR_SYNTAX   -1   /* 曲のテキストが読めない */
#define NK_SING_ERR_TOO_BIG  -2   /* 上限を超えた */
#define NK_SING_ERR_MORA     -3   /* 句のかなの数と、TTS が数えたモーラの数が合わない（英語は音符の数と音節の数） */
#define NK_SING_ERR_LANG     -4   /* 曲の言語と重みの言語が違う */

/* 曲のテキストを解釈する。key は全体に足す半音（声の高さに合わせる移調）。失敗したら負を返し、err に理由を書く */
int nk_sing_parse(const char *score, int key, nk_sing_song *song, char *err, size_t err_n);

/* 曲のテキストの title= の行の値を out に写す（前後の空白は除く）。無ければ空にして 0 を返す */
int nk_sing_title(const char *score, char *out, size_t out_n);

/* nk_sing_parse の後・歌う前に 1 回呼ぶ。曲の移調と止める位置は基準の声（NK_SING_VOICE_FEMALE2PF）で歌うときの値なので、別の声 voice で歌うときに直す:
 *   移調: song->key（key= の行の値、無ければ nk_sing_parse に渡した既定）に、voice->key と基準の差を足す。全音符の高さ（unit[].hz）と song->key を同じだけ動かす。
 *         足した後の移調は、key= の範囲（-24〜24）に収める
 *   止める位置: song->hold が基準の止める位置（3）のときは、声の既定（voice->pos_hold）に替える（song->hold = -1）。3 以外は曲が選んだ値としてそのまま使う
 * 基準の声では曲の移調と止める位置をそのまま使う。 */
void nk_sing_adapt_voice(nk_sing_song *song, const nk_sing_voice *voice);

/* 曲の言語と重みの言語（語彙 85 = 英語）が合えば 0、違えば NK_SING_ERR_LANG。歌う前に 1 回呼ぶ */
int nk_sing_check_weights(const nk_sing_song *song, const nonki_weights *w);

/* 英語の曲の句 p の ids を作る（^ PAD … $。en_text_to_ids と同じ並び）。日本語の曲では NK_SING_ERR_LANG。
 * 記号は nk_sing_parse が確かめてあるので、失敗するのは受け皿 cap が足りないとき（NK_SING_ERR_TOO_BIG）だけ */
int nk_sing_phrase_ids(const nk_sing_song *song, int p, int32_t *ids, int32_t cap, int32_t *n_ids);

/* 句 p を歌わせる準備をする（w->ctl を作り直す）。この後 nonki_g2p(song->text + phrase.text_off)（英語の曲は nk_sing_phrase_ids）で作った ids で
 *   nonki_stream_init_sing(&st, w_weights, &arena, ids, n_ids, s_v, NULL, &w->ctl)
 * を呼ぶ。計画は init の中（長さの予測の直後）で走り、結果は w->status（0 = 成功）に出る。w はその句を合成し終えるまで保つこと。
 * 次の句は、もう一度 nk_sing_arm してから新しい stream を init する（ふつうの発話は w->ctl を渡さずに init する）。 */
void nk_sing_arm(nk_sing_work *w, const nk_sing_song *song, int p, const nk_sing_voice *voice);

/* 1 句の PCM（nk_sing_arm で作った句。n 標本）の小さい音を持ち上げる。voice.level が 0 なら数えるだけ（w->n_quiet）で、音は変えない */
void nk_sing_level(nk_sing_work *w, int16_t *pcm, size_t n);

/* 合成しながら鳴らすための、同じ補正の前から順に決める版。
 *   nk_sing_level_begin()  句の合成を始める前（nonki_stream_init の後）に呼ぶ
 *   nk_sing_level_feed()   句の PCM の先頭から n 標本までできたら呼ぶ（final = 句の最後まで来た）。返す値は、倍率を掛け終えて
 *                          もう変わらない標本の数（先頭から）。そこまでは鳴らしてよい
 * 小さい音の基準は、句の中央ではなく「曲の頭から、その音の次の音までの母音の大きさの中央」。ある音の倍率は次の音を測った時に決まるので、
 * 結果は PCM をどう区切って渡しても同じ（PC と端末で同じ音になる）。 */
void nk_sing_level_begin(nk_sing_work *w);
size_t nk_sing_level_feed(nk_sing_work *w, nk_sing_hist *h, int16_t *pcm, size_t n, int final);

#ifdef __cplusplus
}
#endif
#endif
