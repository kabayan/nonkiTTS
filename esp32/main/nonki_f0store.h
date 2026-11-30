/* nonki_f0store.h — 声の高さの整形 k の NVS 保存（`@f0` で変えた値を再起動後も使う）。
 *
 * 名前空間 "saanf0"、キー "f0k1" / "f0k2"（声 1 / 声 2）、値は uint32 = round(k × 1000)（ミリ k）。
 * ⚠️ **flash に書くのは `@f0` を打ったときだけ**（発話中は呼ばない。呼び出し側が idle のときに呼ぶ）。
 * ⚠️ sdkconfig.defaults は「実行時に flash へ書かない」前提で FreeRTOS などを flash に置いている。
 *    NVS の書き込みはそれを破る最初の操作なので、実機で確かめるまで「安全」と書かないこと。 */
#ifndef NONKI_F0STORE_H
#define NONKI_F0STORE_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* NVS を開く（起動時に 1 回）。false = 使えない（以降の get は false、set は false を返す）。 */
bool nonki_f0store_init(void);
/* 保存されていれば *k に入れて true（slot は 0 始まり）。無ければ false で *k は変えない */
bool nonki_f0store_get(int slot, double *k);
/* 保存する。成功なら true */
bool nonki_f0store_set(int slot, double k);
/* 保存を消す（ビルド時の既定に戻す）。キーが無くても true */
bool nonki_f0store_clear(int slot);

#ifdef __cplusplus
}
#endif
#endif
