/* nonki_ui.h の「何もしない」実装。DevKit（画面が無い）/ QEMU / ホスト stub 用。 */
#include "nonki_ui.h"

bool nonki_ui_init(void) { return true; }
bool nonki_ui_is_atom_s3r(void) { return false; }
void nonki_ui_cycle_state(const char *next_text) { (void)next_text; }
void nonki_ui_cycle_error(const char *message) { (void)message; }
void nonki_ui_show(const char *title, const char *kana) { (void)title; (void)kana; }
void nonki_ui_status(const char *fmt, ...) { (void)fmt; }
bool nonki_ui_poll_touch(void) { return false; }
