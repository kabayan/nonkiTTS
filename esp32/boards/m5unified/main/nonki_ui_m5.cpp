/* nonki_ui.h の M5GFX 実装。設計は nonki_ui.h を読むこと。
 *
 * 出所: nnn112358/SanoTTS-jp-M5StackCoreS3（MIT, Copyright (c) 2026 nnn112358）の
 *       main/nonki_ui.cpp を、本リポジトリの nonki_ui.h に合わせて取り込んだ。
 *
 * 画面の割り当て（320 x 240 横）:
 *   上段  … 文（漢字。シリアル入力のときは無し）
 *   中段  … かな中間表現（合成に使った列そのもの）+ 出典
 *   下段  … ステータス（合成中 / xRT と途切れ回数）
 *
 * フォントは M5GFX 同梱の lgfxJapanGothic_20（IPA ゴシック由来、U8g2 形式）。
 * ⚠️ **フォントは flash (.rodata) に置かれる。** サイズごとに別の配列なので、
 *    使うサイズを増やすとそのぶん app が太る。1 サイズで済ませる。
 * ⚠️ **描画も M5.update() も合成タスクからだけ呼ぶ。** タッチ (I2C) と
 *    スピーカーの AW88298 (I2C) が同じバスなので、別タスクから触らない。 */
#include <M5Unified.h>

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "esp_log.h"

#include "nonki_ui.h"

static const char *TAG = "nonki_ui";

/* 出典を常時表示する（モデルの出典の要約） */
#define NONKI_UI_ORIGIN "model: nonkiTTS v5 int8  https://github.com/kabayan/nonkiTTS"

static bool s_ready;
static bool s_cycle_mode;

/* 下段の開始 y。240 px のうち下 52 px をステータスに使う（2 行） */
#define UI_STATUS_Y 188
#define UI_MARGIN_X 4

static const lgfx::IFont *ui_font(void) { return &fonts::lgfxJapanGothic_20; }

extern "C" {

bool nonki_ui_init(void) {
    if (M5.getBoard() == m5::board_t::board_unknown) {
        ESP_LOGE(TAG, "M5.begin() がまだ。nonki_audio_setup() の後に呼ぶこと");
        return false;
    }
    auto &d = M5.Display;
    if (d.width() == 0) {
        /* 画面の無い板（Atom など）。UI 無しで続ける = 何もしない実装と同じ挙動 */
        ESP_LOGW(TAG, "画面が無い板。表示とタッチは使わない");
        s_ready = false;
        return true;
    }
    d.fillScreen(TFT_BLACK);
    d.setFont(ui_font());
    d.setTextSize(1);
    d.setTextWrap(true, false);
    s_ready = true;
    ESP_LOGI(TAG, "画面 %d x %d / フォント lgfxJapanGothic_20", (int)d.width(), (int)d.height());
    return true;
}

bool nonki_ui_is_atom_s3r(void) {
    return M5.getBoard() == m5::board_t::board_M5AtomS3R;
}

/* 3 文巡回モード（AtomS3R, 128 x 128）の画面: 次にボタンを押したときに鳴る文を折り返して出す。
 * 折り返しは文字単位（UTF-8 を 1 文字ずつ切り、d.textWidth() で幅を測る）。M5GFX の
 * setTextWrap に任せないのは、行数を描く前に数えて、全文が収まる文字サイズを選ぶため。
 * 下端 UI_CYCLE_ERR_H px はエラー行（nonki_ui_cycle_error）の専用帯で、文は食い込まない。 */
#define UI_CYCLE_ERR_H 18
#define UI_CYCLE_MAX_LINES 24

static int utf8_len(unsigned char c) {
    if (c < 0x80) return 1;
    if ((c & 0xE0) == 0xC0) return 2;
    if ((c & 0xF0) == 0xE0) return 3;
    if ((c & 0xF8) == 0xF0) return 4;
    return 1;
}

/* text を avail_w px に折り返し、各行の先頭オフセットを starts[] に入れる（行の終わりは次の行頭）。
 * 返り値 = 行数（UI_CYCLE_MAX_LINES で打ち切る） */
static int wrap_lines(lgfx::LovyanGFX &d, const char *text, int avail_w, int *starts) {
    int n = 0, cur_w = 0;
    starts[n++] = 0;
    for (int i = 0; text[i];) {
        int l = utf8_len((unsigned char)text[i]);
        char ch[8];
        int k = 0;
        for (; k < l && text[i + k]; k++) ch[k] = text[i + k];
        ch[k] = 0;
        l = k;
        int w = d.textWidth(ch);
        if (cur_w > 0 && cur_w + w > avail_w) {
            if (n >= UI_CYCLE_MAX_LINES) return n;
            starts[n++] = i;
            cur_w = 0;
        }
        cur_w += w;
        i += l;
    }
    return n;
}

void nonki_ui_cycle_state(const char *next_text) {
    if (!s_ready || !nonki_ui_is_atom_s3r()) return;
    s_cycle_mode = true;

    auto &d = M5.Display;
    d.fillScreen(TFT_BLACK);
    d.setFont(ui_font());
    d.setTextWrap(false, false);
    d.setTextColor(TFT_WHITE, TFT_BLACK);
    if (next_text == NULL) next_text = "";

    const int x0 = 4, y0 = 2;
    const int avail_w = d.width() - 2 * x0;
    const int avail_h = d.height() - UI_CYCLE_ERR_H - y0;
    static const float kScales[] = {0.8f, 0.7f, 0.6f, 0.5f};
    int starts[UI_CYCLE_MAX_LINES + 1];
    int nl = 0;
    int line_h = 0;
    for (size_t s = 0; s < sizeof kScales / sizeof kScales[0]; s++) {
        d.setTextSize(kScales[s]);
        nl = wrap_lines(d, next_text, avail_w, starts);
        line_h = d.fontHeight();
        if (nl * line_h <= avail_h) break;      /* 全文が収まる最大のサイズ。最後まで収まらなければ最小サイズで切れる */
    }
    ESP_LOGI(TAG, "次の文: %d 行 / 行高 %d px / 画面 %d x %d", nl, line_h, (int)d.width(), (int)d.height());
    const int len = (int)strlen(next_text);
    for (int r = 0; r < nl; r++) {
        const int y = y0 + r * line_h;
        if (y + line_h > d.height() - UI_CYCLE_ERR_H) break;
        const int b = starts[r];
        const int e = (r + 1 < nl) ? starts[r + 1] : len;
        char buf[160];
        int n = e - b;
        if (n > (int)sizeof buf - 1) n = (int)sizeof buf - 1;
        memcpy(buf, next_text + b, (size_t)n);
        buf[n] = 0;
        d.setCursor(x0, y);
        d.print(buf);
    }
    d.setTextSize(1);
}

void nonki_ui_cycle_error(const char *message) {
    if (!s_ready || !s_cycle_mode) return;
    auto &d = M5.Display;
    const int y = d.height() - UI_CYCLE_ERR_H;
    d.fillRect(0, y, d.width(), UI_CYCLE_ERR_H, TFT_BLACK);
    d.setFont(ui_font());
    d.setTextSize(0.6f);
    d.setTextWrap(false, false);
    d.setTextColor(TFT_RED, TFT_BLACK);
    d.setCursor(4, y + 2);
    d.print(message);
    d.setTextSize(1);
}

void nonki_ui_show(const char *title, const char *kana) {
    if (s_cycle_mode) return;
    if (!s_ready) return;
    auto &d = M5.Display;
    d.fillRect(0, 0, d.width(), UI_STATUS_Y, TFT_BLACK);
    d.setFont(ui_font());
    d.setTextWrap(true, false);

    d.setCursor(UI_MARGIN_X, 6);
    if (title != NULL && title[0] != '\0') {
        d.setTextColor(TFT_WHITE, TFT_BLACK);
        d.print(title);
        d.print("\n");
        d.setCursor(UI_MARGIN_X, d.getCursorY() + 10);
    }
    d.setTextColor(TFT_CYAN, TFT_BLACK);
    if (kana != NULL) d.print(kana);

    /* Font0 は M5GFX 組み込みの 6x8 ASCII で、日本語フォントと違い flash を食わない */
    d.setFont(&fonts::Font0);
    d.setTextWrap(false, false);
    d.setTextColor(TFT_DARKGREY, TFT_BLACK);
    d.setCursor(UI_MARGIN_X, UI_STATUS_Y - 12);
    d.print(NONKI_UI_ORIGIN);
    d.setFont(ui_font());
}

void nonki_ui_status(const char *fmt, ...) {
    if (s_cycle_mode) return;
    if (!s_ready) return;
    char buf[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);

    auto &d = M5.Display;
    d.fillRect(0, UI_STATUS_Y, d.width(), d.height() - UI_STATUS_Y, TFT_BLACK);
    d.drawFastHLine(0, UI_STATUS_Y, d.width(), TFT_DARKGREY);
    d.setFont(ui_font());
    d.setTextWrap(true, false);
    d.setTextColor(TFT_YELLOW, TFT_BLACK);
    d.setCursor(UI_MARGIN_X, UI_STATUS_Y + 5);
    d.print(buf);
}

bool nonki_ui_poll_touch(void) {
    if (!s_ready) return false;
    M5.update();
    const auto n = M5.Touch.getCount();
    for (size_t i = 0; i < n; ++i) {
        const auto t = M5.Touch.getDetail(i);
        if (t.wasPressed()) {
            ESP_LOGI(TAG, "タッチ x=%d y=%d", (int)t.x, (int)t.y);
            return true;
        }
    }
    /* タッチの無い板（Basic）は物理ボタン A で代用 */
    if (M5.BtnA.wasPressed()) {
        ESP_LOGI(TAG, "ボタン A");
        return true;
    }
    return false;
}

} /* extern "C" */
