/* 画面とタッチの抽象 API。
 *
 * 実装は 2 つ:
 *   nonki_ui_null.c                        何もしない（DevKit / QEMU / ホスト stub）
 *   boards/m5unified/main/nonki_ui_m5.cpp  M5GFX（上段: 文 / 中段: かな / 下段: ステータス）
 *
 * main.c は実装を知らずにこの 4 関数を呼ぶ。**無くても喋る**（画面は補助）。
 * ⚠️ M5 実装では描画も M5.update() も**合成タスクからだけ**呼ぶこと。タッチ (I2C) と
 *    スピーカーの AW88298 (I2C) が同じバスなので、別タスクから触らない。 */
#ifndef NONKI_UI_H
#define NONKI_UI_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* nonki_audio_setup() の**後**に呼ぶ（M5 実装は M5.begin() 済みを前提にする） */
bool nonki_ui_init(void);

/* AtomS3R-specific controls used by the opt-in three-message mode. */
bool nonki_ui_is_atom_s3r(void);
/* 3 文巡回モードの画面: **次にボタンを押したときに鳴る文**（next_text, UTF-8）を折り返して出す。
 * 再生の開始で次の文に更新する。エラー行（nonki_ui_cycle_error）は画面の最下段に別に出る。 */
void nonki_ui_cycle_state(const char *next_text);
void nonki_ui_cycle_error(const char *message);

/* 文（title。NULL 可）と かな中間表現を表示する */
void nonki_ui_show(const char *title, const char *kana);

/* ステータス行を書き直す（printf 書式） */
void nonki_ui_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* 押された**瞬間**があれば true。押しっぱなしでは繰り返さない */
bool nonki_ui_poll_touch(void);

#ifdef __cplusplus
}
#endif
#endif /* NONKI_UI_H */
