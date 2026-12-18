/* nonki_model.h の実装 3 — 重みを `model` パーティションから PSRAM へ読み込む（-DNONKI_MODEL_PARTITION=1）。
 *
 * アプリと声を別々に書けるようにするための形。アプリは全部の声で共通で、声を替えるときは model 区画だけが変わる。
 * flash を mmap せずに esp_partition_read で読むので、CONFIG_SPI_FLASH_ROM_IMPL=y の板でも
 * 辞書（nonki_dict.c の esp_mmu_map）と vaddr の割り当てがぶつからない。 */
#include "nonki_model.h"

#include <inttypes.h>
#include <stdint.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_partition.h"
#include "esp_timer.h"

static const char *TAG = "nonki_model";
static void *s_copy;

bool nonki_model_open(nonki_weights *w) {
    const esp_partition_t *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, 0x40, "model");
    if (!part) { ESP_LOGE(TAG, "パーティション 'model' が無い。区画表を含めて全体を書き直すこと"); return false; }
    /* 16 B 境界: コアは payload を const float* として直接読む */
    s_copy = heap_caps_aligned_alloc(16, part->size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!s_copy) { ESP_LOGE(TAG, "重みの置き場 %" PRIu32 " B を PSRAM に確保できない", (uint32_t)part->size); return false; }
    const int64_t t0 = esp_timer_get_time();
    const esp_err_t err = esp_partition_read(part, 0, s_copy, part->size);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "model 区画を読めない: %s", esp_err_to_name(err));
        nonki_model_close();
        return false;
    }
    const nonki_status s = nonki_weights_open(w, s_copy, part->size);
    if (s != NONKI_OK) {
        ESP_LOGE(TAG, "nonki_weights_open: %s（声を書いていないか、別のファイルを書いた）", nonki_strerror(s));
        nonki_model_close();
        return false;
    }
    ESP_LOGI(TAG, "重み OK: %" PRIu32 " tensors / 語彙 %d / PSRAM %p へ %.0f ms", w->n_tensors,
             (int)nonki_weights_vocab(w), s_copy, (double)(esp_timer_get_time() - t0) / 1000.0);
    return true;
}

void nonki_model_close(void) { heap_caps_free(s_copy); s_copy = NULL; }
