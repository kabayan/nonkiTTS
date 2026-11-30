/* nonki_f0store.h の実装（ESP-IDF の NVS）。 */
#include "nonki_f0store.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>

#include "esp_log.h"
#include "nvs.h"
#include "nvs_flash.h"

static const char *TAG = "nonki_f0store";
#define NS "saanf0"

static bool g_ok;

bool nonki_f0store_init(void) {
    esp_err_t e = nvs_flash_init();
    if (e == ESP_ERR_NVS_NO_FREE_PAGES || e == ESP_ERR_NVS_NEW_VERSION_FOUND) {
        /* nvs パーティションには F0 の k しか入れない。壊れていたら消して作り直す */
        ESP_LOGW(TAG, "nvs_flash_init: %s → nvs パーティションを消して作り直す", esp_err_to_name(e));
        if (nvs_flash_erase() == ESP_OK) e = nvs_flash_init();
    }
    if (e != ESP_OK) {
        ESP_LOGE(TAG, "nvs_flash_init に失敗: %s。k の保存と読み出しは使えない（ビルド時の値で動く）", esp_err_to_name(e));
        g_ok = false;
        return false;
    }
    g_ok = true;
    return true;
}

static bool key_of(int slot, char *key, size_t n) {
    if (slot < 0 || slot > 8) return false;
    snprintf(key, n, "f0k%d", slot + 1);
    return true;
}

bool nonki_f0store_get(int slot, double *k) {
    char key[8];
    if (!g_ok || !key_of(slot, key, sizeof key)) return false;
    nvs_handle_t h;
    if (nvs_open(NS, NVS_READONLY, &h) != ESP_OK) return false;     /* 名前空間がまだ無い = 一度も保存していない */
    uint32_t milli = 0;
    const esp_err_t e = nvs_get_u32(h, key, &milli);
    nvs_close(h);
    if (e != ESP_OK) return false;
    *k = (double)milli / 1000.0;
    return true;
}

bool nonki_f0store_set(int slot, double k) {
    char key[8];
    if (!g_ok || !key_of(slot, key, sizeof key) || !(k >= 0.0 && k < 4294967.0)) return false;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) { ESP_LOGE(TAG, "nvs_open: %s", esp_err_to_name(e)); return false; }
    e = nvs_set_u32(h, key, (uint32_t)lround(k * 1000.0));
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    if (e != ESP_OK) ESP_LOGE(TAG, "%s の保存に失敗: %s", key, esp_err_to_name(e));
    return e == ESP_OK;
}

bool nonki_f0store_clear(int slot) {
    char key[8];
    if (!g_ok || !key_of(slot, key, sizeof key)) return false;
    nvs_handle_t h;
    esp_err_t e = nvs_open(NS, NVS_READWRITE, &h);
    if (e != ESP_OK) return false;
    e = nvs_erase_key(h, key);
    if (e == ESP_ERR_NVS_NOT_FOUND) e = ESP_OK;
    if (e == ESP_OK) e = nvs_commit(h);
    nvs_close(h);
    return e == ESP_OK;
}
