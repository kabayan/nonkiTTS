/* 英語の声（重みの語彙 85）の前処理。`dict` 区画に置いた英語の辞書 + G2P のイメージ（"NKEN"）を開いて使う。 */
#ifndef NONKI_EN_H
#define NONKI_EN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* dict 区画を貼り、見出しの SHA-256 を照らして開く。失敗の理由はログに出す。 */
bool nonki_en_open(void);
/* 英文 → ids。戻り値 0 = 成功（en_front_status）。n_g2p = 辞書に無く G2P で読んだ語の数 */
int nonki_en_to_ids(const char *text, size_t n, int32_t *ids, int32_t cap, int32_t *n_ids, int *n_g2p);

#endif
