/* 英語の前処理（DLS-515・516・517）: 本文 → 生徒の ids（語彙 85）。
 *
 * 辞書（en_dict.bin, "END1"）と G2P（en_g2p.bin, "EG2P"）は scripts/v5/en_front.py build が組む。
 * 端末では dict 区画を mmap した先頭からそのまま読む（コピーしない）。blob の先頭は 4 バイト境界に置くこと。
 * ids は日本語と同じ intersperse PAD（^ PAD t PAD … $）。規則は scripts/v5/en_front.py の docstring が単一の仕様。Python の参照実装と全語で同じ ids を出す（DLS-517#a2）。 */
#ifndef NONKI_EN_FRONT_H
#define NONKI_EN_FRONT_H

#include <stddef.h>
#include <stdint.h>

#define EN_FRONT_VOCAB    85
#define EN_FRONT_STRESS1  82
#define EN_FRONT_STRESS2  83
#define EN_FRONT_WB       84
#define EN_FRONT_MAX_WORD 63
#define EN_FRONT_G2P_MAX  20

typedef enum {
    EN_FRONT_OK = 0,
    EN_FRONT_ERR_BLOB = -1,      /* blob の形が違う */
    EN_FRONT_ERR_OVERFLOW = -2,  /* ids の受け皿が足りない */
    EN_FRONT_ERR_ARG = -3,
} en_front_status;

typedef struct {
    const uint8_t *blob; size_t n;
    uint32_t n_words, n_blocks; uint16_t block;
    const uint8_t *index, *wbase, *pbase;
} en_dict_t;

typedef struct {
    int hid, n_graph, n_phon;
    const int8_t *q[12]; const float *s[12]; const float *b[12];  /* G2P_ORDER の順。1 次元は b に入る */
} en_g2p_t;

int en_dict_open(en_dict_t *d, const uint8_t *blob, size_t n);
/* 語（小文字、NUL 終端なし）を引き、ARPA の符号（en_front.c の表、1 始まり）を codes に写す。無ければ -1、あれば音素の数 */
int en_dict_lookup(const en_dict_t *d, const char *w, size_t wn, uint8_t *codes, int cap);

int en_g2p_open(en_g2p_t *g, const uint8_t *blob, size_t n);
/* 語 → g2p_en の音素の index（4 以上）の列。戻り値は音素の数 */
int en_g2p_predict(const en_g2p_t *g, const char *w, size_t wn, uint8_t *ph, int cap);

/* 本文 → ids。n_g2p_words に G2P で読んだ語の数（NULL 可） */
en_front_status en_text_to_ids(const en_dict_t *d, const en_g2p_t *g, const char *text, size_t n,
                               int32_t *ids, int32_t cap, int32_t *n_ids, int *n_g2p_words);

/* g2p_en の音素 index → ARPA の名前（"AA1" など） */
const char *en_g2p_phoneme_name(int idx);
/* G2P の作業領域を呼び手が渡す（DLS-597）。EN_FRONT_WORK_EXTERN を定義したビルドだけ。float を EN_FRONT_WORK_FLOATS 個（4 B 境界）。
 * 8 * 256（隠れ層の上限）+ 74（音素の数）。en_front.c の _Static_assert が中の大きさと照らす */
#define EN_FRONT_WORK_FLOATS (8 * 256 + 74)
#ifdef EN_FRONT_WORK_EXTERN
void en_front_set_work(float *work);
#endif

/* 英語の歌の譜の記号。表は上の ARPA の表 1 つ（記号 ↔ 生徒の id の写しをほかに持たない）。
 *   en_symbol_ids: 記号 1 つ（"AE1" / "AE0" / "D"。母音は強勢の数字 0〜2 が要り、子音には付けない）→ 生徒の id。
 *                  母音の強勢 1・2 は強勢の記号を前に置いて 2 つ（82 68 など）、ほかは 1 つ。読めなければ 0 を返す
 *   en_id_symbol:  生徒の id（英語の音素の 22〜81 のうち ARPA のもの）→ 強勢の数字なしの名前（"AE" / "D"）。無ければ NULL */
int en_symbol_ids(const char *s, size_t n, int32_t out[2]);
const char *en_id_symbol(int32_t id);

#endif
