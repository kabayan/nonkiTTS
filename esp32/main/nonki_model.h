/* 重み blob の入手（flash → ポインタ 1 本）。
 *
 * **SRAM にコピーしない。** blob は 643,936 B（int8）〜 2,249,792 B（fp32）あり、
 * ESP32-S3 の内部 SRAM 512 KB には入らない。flash を mmap して
 * そのまま読む（コアは blob を書き換えないので read-only で足りる）。
 */
#ifndef NONKI_MODEL_H
#define NONKI_MODEL_H

#include <stdbool.h>
#include <stddef.h>

#include "nonkitts.h"

/* `model` パーティションを mmap して nonki_weights を開く。
 * 成功したら *w が使える。失敗したら false（理由は ESP_LOGE に出る）。
 *
 * ⚠️ **アライメントを assert する。** コアは payload を const float* に
 *    直接キャストする。Xtensa は非アラインの 4 バイトロードで例外になる。 */
bool nonki_model_open(nonki_weights *w);

#if defined(NONKI_MODEL_BLOB2_ENABLED)
/* 2 本目の blob（DLS-246。AtomS3R の 2 話者版だけ）。nonki_model_open と同じ検査をして開く。
 * 1 本目と同時に開いたままにできる（nonki_weights は別々）。 */
bool nonki_model_open2(nonki_weights *w);
#endif

#if defined(NONKI_MODEL_PSRAM_SWAP) && NONKI_MODEL_PSRAM_SWAP
/* 2 話者で PSRAM の写しを 1 本だけ持つ版（nonki_model_rodata.c）。合成の前に呼ぶ。
 * w の写しが入っていなければ写し直す（入っていれば何もしない）。 */
void nonki_model_activate(const nonki_weights *w);
#endif

/* mmap を解放する（雛形では呼ばない — 発話ごとに開き直す意味が無い） */
void nonki_model_close(void);

#endif /* NONKI_MODEL_H */
