/* nonki_model.h の実装 2 — 重み blob を app の `.rodata`（flash）から読む。
 *
 * いつ使うか: **PSRAM を有効にした板**。M5Stack CoreS3 では CONFIG_SPIRAM=y にすると
 * 8 MB の PSRAM が flash の data mmap 用 vaddr を占有し、`esp_partition_mmap` が
 * ESP_ERR_NO_MEM で落ちた（第三者の実機報告。docs/measurements.md M-79。
 * ⚠️ 私は未再現）。ヘッダに埋めれば app の DROM として起動時にマップされるので踏まない。
 *
 * 代償: app が blob ぶん（654,032 B。v2）大きくなり、**モデルだけの差し替えができない**
 * （app ごと再ビルド・再フラッシュ）。DevKit の既定はパーティション mmap（nonki_model.c）のまま。
 *
 * 選び方: CMake の `-DNONKI_MODEL_RODATA=1`（esp32/main/CMakeLists.txt が SRCS を切り替え、
 * scripts/blob_to_header.py で ${NONKI_MODEL_BLOB} → nonki_model_blob.h を生成する）。
 *
 * ⚠️ **`nonki_model_blob.h` を include するのはこの翻訳単位だけ。** 配列の定義を持つので、
 *    2 箇所から include するとリンク時に重複定義で落ちる（黙って flash が 2 倍にはならない）。
 * ⚠️ **`const` を外さないこと。** const → .rodata → flash（SRAM 消費 0）。
 *    非 const → .data → DIRAM 654,032 B で即リンク不能。
 *
 * 出所: 方式は nnn112358/SanoTTS-jp-M5StackCoreS3（MIT）の main/nonki_model.c と同じ。 */
#include "nonki_model.h"

#include <inttypes.h>
#include <stdint.h>

#include "esp_log.h"

#include "nonki_model_blob.h"
#if defined(NONKI_MODEL_BLOB2_ENABLED)
#include "nonki_model_blob2.h"   /* 2 本目（DLS-246）。マクロは NONKI_MODEL_BLOB2_*、配列は g_nonki_model_blob2 */
#endif

static const char *TAG = "nonki_model";

/* --- 重みを PSRAM に写してから読む（`-DNONKI_MODEL_PSRAM=1`。既定 0 = flash の .rodata をそのまま読む）---
 * 実機 AtomS3R（G87 全体 W8A8・2 コア）の段別で、hout（cin 512 × cout 1,539 = 788 KB）の積和が
 * 3.69 cyc/MAC と PIE の計算量の 10 倍かかり、重みの読み出し（flash QIO 80 MHz）で律速していた。
 * 起動時に blob を Octal PSRAM（80 MHz DDR）へ写し、以後はそちらを読む。値は同じバイト列なので
 * PCM は変わらない（写した直後に memcmp で照合する）。
 * ヘッダ（テンソル表）は flash のまま読み、payload だけを `nonki_weights_set_alt` で PSRAM に向ける。
 *
 * - `-DNONKI_MODEL_PSRAM_FROM=<テンソル名>`: そのテンソルの位置から blob の末尾までだけを写す
 *   （既定 "" = blob 全体）。blob は duration → acoustic → decoder → hdown → hout の順に並ぶので、
 *   `decoder.hout.weight` なら hout（重み + scale + bias = 800,288 B）だけになる。
 * - `-DNONKI_MODEL_PSRAM_SWAP=1`（2 話者版）: PSRAM の写しを 1 本だけ持ち、合成する声が替わったときに
 *   `nonki_model_activate` が写し直す（その時間をログに出す）。使っていない声は flash から読む状態に戻す。
 * ⚠️ 確保に失敗したら flash のまま続ける（ログに出す）。 */
#ifndef NONKI_MODEL_PSRAM
#define NONKI_MODEL_PSRAM 0
#endif
#ifndef NONKI_MODEL_PSRAM_SWAP
#define NONKI_MODEL_PSRAM_SWAP 0
#endif
#if NONKI_MODEL_PSRAM
#include <string.h>
#include "esp_heap_caps.h"
#include "esp_timer.h"
#ifndef NONKI_MODEL_PSRAM_FROM
#define NONKI_MODEL_PSRAM_FROM ""
#endif
/* 写し始めるオフセット（blob 先頭から）。名前が引けなければ size（= 何も写さない） */
static uint64_t psram_from(const nonki_weights *w) {
    if (NONKI_MODEL_PSRAM_FROM[0] == '\0') return 0;
    const void *p = nonki_tensor(w, NONKI_MODEL_PSRAM_FROM, NULL, NULL, NULL);
    if (!p) {
        ESP_LOGW(TAG, "PSRAM: テンソル %s が blob に無い。flash のまま読む", NONKI_MODEL_PSRAM_FROM);
        return w->size;
    }
    return (uint64_t)((const uint8_t *)p - w->base);
}
static void *psram_alloc(const char *tag, size_t n) {
    void *dst = heap_caps_aligned_alloc(16, n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!dst) ESP_LOGW(TAG, "%s: PSRAM に %u B を確保できない。flash のまま読む", tag, (unsigned)n);
    return dst;
}
/* w の [off, size) を dst に写して照合し、payload の読み先を dst に向ける */
static bool psram_attach(const char *tag, nonki_weights *w, void *dst, uint64_t off) {
    const size_t n = (size_t)(w->size - off);
    memcpy(dst, w->base + off, n);
    if (memcmp(dst, w->base + off, n) != 0) {
        ESP_LOGE(TAG, "%s: PSRAM の写しが flash と一致しない。flash のまま読む", tag);
        return false;
    }
    if (nonki_weights_set_alt(w, dst, off) != NONKI_OK) {
        ESP_LOGE(TAG, "%s: 写しの境界が 16 B に揃っていない（off %u）。flash のまま読む", tag, (unsigned)off);
        return false;
    }
    ESP_LOGI(TAG, "%s: blob の [%u, %u) = %u B を PSRAM (%p) に写した（以後こちらを読む）", tag,
             (unsigned)off, (unsigned)w->size, (unsigned)n, dst);
    return true;
}
#if !NONKI_MODEL_PSRAM_SWAP
static void nonki_model_to_psram(const char *tag, nonki_weights *w) {
    const uint64_t off = psram_from(w);
    if (off >= w->size) return;
    void *dst = psram_alloc(tag, (size_t)(w->size - off));
    if (dst && !psram_attach(tag, w, dst, off)) heap_caps_free(dst);
}
#else
/* 2 話者で 1 本の写しを共有する。g_owner = いま写しが入っている声 */
static nonki_weights *g_reg[2];
static uint64_t g_off[2];
static uint8_t *g_buf;
static size_t g_buf_n;
static nonki_weights *g_owner;
static void nonki_model_to_psram(const char *tag, nonki_weights *w) {
    const int slot = g_reg[0] ? 1 : 0;
    g_reg[slot] = w;
    g_off[slot] = psram_from(w);
    if (g_off[slot] >= w->size) return;
    const size_t n = (size_t)(w->size - g_off[slot]);
    if (n > g_buf_n) {                       /* 2 本のうち長い方の末尾に合わせる */
        if (g_buf) { heap_caps_free(g_buf); g_buf = NULL; g_buf_n = 0; }
        for (int i = 0; i < 2; ++i) if (g_reg[i]) nonki_weights_set_alt(g_reg[i], NULL, 0);
        g_owner = NULL;
        g_buf = (uint8_t *)psram_alloc(tag, n);
        if (!g_buf) return;
        g_buf_n = n;
    }
    if (psram_attach(tag, w, g_buf, g_off[slot])) {
        if (g_owner && g_owner != w) nonki_weights_set_alt(g_owner, NULL, 0);
        g_owner = w;
    }
}
void nonki_model_activate(const nonki_weights *w) {
    if (!g_buf || (const nonki_weights *)g_owner == w) return;
    for (int i = 0; i < 2; ++i) {
        if ((const nonki_weights *)g_reg[i] != w) continue;
        if (g_off[i] >= w->size) return;
        const int64_t t0 = esp_timer_get_time();
        if (g_owner) nonki_weights_set_alt(g_owner, NULL, 0);
        g_owner = NULL;
        memcpy(g_buf, w->base + g_off[i], (size_t)(w->size - g_off[i]));
        nonki_weights_set_alt(g_reg[i], g_buf, g_off[i]);
        g_owner = g_reg[i];
        ESP_LOGI(TAG, "PSRAM の写しを声 %d に入れ替えた: %u B / %.2f ms", i + 1,
                 (unsigned)(w->size - g_off[i]), (double)(esp_timer_get_time() - t0) / 1000.0);
        return;
    }
}
#endif
#endif

bool nonki_model_open(nonki_weights *w) {
    ESP_LOGI(TAG, "重み: ヘッダ埋め込み (.rodata = flash) %u B / dtype %s",
             (unsigned)NONKI_MODEL_BLOB_BYTES, NONKI_MODEL_BLOB_DTYPE);
    ESP_LOGI(TAG, "  sha256 %s", NONKI_MODEL_BLOB_SHA256);

    const void *ptr = (const void *)g_nonki_model_blob;

    /* ⚠️ **ここで落とす。** 非アラインのまま走らせると、落ちるのはずっと後の
     * conv の中（LoadStoreAlignmentCause）で原因が分からなくなる。
     * 生成ヘッダが `__attribute__((aligned(16)))` を付けているので必ず通るが、
     * **属性を消したときに気づけるようにチェックは残す**。 */
    if (((uintptr_t)ptr & 15u) != 0u) {
        ESP_LOGE(TAG, "blob が 16 バイト境界に無い (ptr=%p)。"
                      "scripts/blob_to_header.py の aligned(16) が消えている", ptr);
        return false;
    }

    nonki_status s = nonki_weights_open(w, ptr, NONKI_MODEL_BLOB_BYTES);
    if (s != NONKI_OK) {
        ESP_LOGE(TAG, "nonki_weights_open: %s (ヘッダの中身が blob でない)", nonki_strerror(s));
        return false;
    }
    ESP_LOGI(TAG, "重み OK: %" PRIu32 " tensors / base %p", w->n_tensors, (const void *)w->base);
#if NONKI_MODEL_PSRAM
    nonki_model_to_psram("重み", w);
#endif
    return true;
}

#if defined(NONKI_MODEL_BLOB2_ENABLED)
/* 2 本目（DLS-246）。nonki_model_open と同じ検査。ログに SHA-256 を出す。 */
bool nonki_model_open2(nonki_weights *w) {
    ESP_LOGI(TAG, "重み2: ヘッダ埋め込み (.rodata = flash) %u B / dtype %s",
             (unsigned)NONKI_MODEL_BLOB2_BYTES, NONKI_MODEL_BLOB2_DTYPE);
    ESP_LOGI(TAG, "  sha256(2) %s", NONKI_MODEL_BLOB2_SHA256);

    const void *ptr = (const void *)g_nonki_model_blob2;
    if (((uintptr_t)ptr & 15u) != 0u) {
        ESP_LOGE(TAG, "blob2 が 16 バイト境界に無い (ptr=%p)。"
                      "scripts/blob_to_header.py の aligned(16) が消えている", ptr);
        return false;
    }
    nonki_status s = nonki_weights_open(w, ptr, NONKI_MODEL_BLOB2_BYTES);
    if (s != NONKI_OK) {
        ESP_LOGE(TAG, "nonki_weights_open(2): %s (ヘッダの中身が blob でない)", nonki_strerror(s));
        return false;
    }
    ESP_LOGI(TAG, "重み2 OK: %" PRIu32 " tensors / base %p", w->n_tensors, (const void *)w->base);
#if NONKI_MODEL_PSRAM
    nonki_model_to_psram("重み2", w);
#endif
    return true;
}
#endif

void nonki_model_close(void) { /* .rodata なので何もしない */ }
