/* K-7: 辞書パーティションを mmap して K-1 の blob を開く。
 *
 * ⚠️ **`model` と同じ理由で 64 KB 境界が要る**（partitions_16mb.csv）。
 * ⚠️ 辞書は 12 MB 以上ある。**RAM には読み込まない** — flash から直接引く。
 */
#ifndef NONKI_DICT_H
#define NONKI_DICT_H

#include <stdbool.h>
#include "jdict.h"

/* dict パーティションを mmap して開く。失敗したら false。 */
bool nonki_dict_open(jdict_t *d);
void nonki_dict_close(void);
/* dict 区画を貼って先頭を返す（中身は見ない。英語の声の nonki_en.c が使う）。nonki_dict_open とは同時に使わない。失敗は NULL */
const void *nonki_dict_map(size_t *size);
/* 開いたユーザー辞書が関西弁か（nonki_userdict_open の後に使う） */
bool nonki_userdict_kansai(void);

/* DLS-308: ユーザー辞書（パーティション `userdict`、subtype 0x42）を貼って開く。
 * 領域は先頭 64 B のヘッダ（"SUD1" / blob 長 u32 LE / SHA-256 32 B / 喋り方の id 24 B）+ K1D1 の blob。
 * 開けたら true。**失敗してもユーザー辞書だけを使わないだけ**で、理由をログに出して false を返す
 * （本辞書・漢字経路には影響しない）。main_d は開いていること。 */
bool nonki_userdict_open(jdict_t *u, const jdict_t *main_d);

#endif /* NONKI_DICT_H */
