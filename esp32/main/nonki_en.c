/* 英語の dict 区画のイメージ（assets/en-dict.bin。リトルエンディアン）:
 *   +0 "NKEN"  +4 版 u16 = 1  +6 見出しの大きさ u16 = 128
 *   +8 辞書の位置 u32 / 長さ u32 / SHA-256 32 B   +48 G2P の位置 u32 / 長さ u32 / SHA-256 32 B */
#include "nonki_en.h"

#include <inttypes.h>
#include <string.h>

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "mbedtls/sha256.h"

#include "en_front.h"
#include "nonki_dict.h"

#ifndef EN_FRONT_WORK_EXTERN
#error "en_front.c は EN_FRONT_WORK_EXTERN で組む（G2P の作業領域を内部 SRAM の .bss に置かない）"
#endif

static const char *TAG = "nonki_en";
static en_dict_t s_dict;
static en_g2p_t s_g2p;
static bool s_ok;

static uint32_t rd32(const uint8_t *p) { uint32_t v; memcpy(&v, p, 4); return v; }

static const uint8_t *blob_at(const uint8_t *img, size_t size, unsigned at, const char *name, size_t *n) {
    const uint32_t off = rd32(img + at), len = rd32(img + at + 4);
    if (off < 128 || (off & 15u) || !len || off > size || len > size - off) {
        ESP_LOGE(TAG, "%s の位置 %" PRIu32 " / 長さ %" PRIu32 " が区画の外", name, off, len);
        return NULL;
    }
    uint8_t dig[32];
    if (mbedtls_sha256(img + off, len, dig, 0) != 0 || memcmp(dig, img + at + 8, 32) != 0) {
        ESP_LOGE(TAG, "%s の SHA-256 が見出しと合わない。全体を書き直すこと", name);
        return NULL;
    }
    *n = len;
    return img + off;
}

bool nonki_en_open(void) {
    size_t size = 0;
    const uint8_t *img = (const uint8_t *)nonki_dict_map(&size);
    if (!img) return false;
    if (memcmp(img, "NKEN\x01\x00\x80\x00", 8) != 0) {
        ESP_LOGE(TAG, "dict 区画が英語用でない。英語の声には英語の辞書を書くこと");
        return false;
    }
    size_t dn = 0, gn = 0;
    const uint8_t *db = blob_at(img, size, 8, "英語の辞書", &dn), *gb = blob_at(img, size, 48, "G2P", &gn);
    if (!db || !gb) return false;
    if (en_dict_open(&s_dict, db, dn) != EN_FRONT_OK || en_g2p_open(&s_g2p, gb, gn) != EN_FRONT_OK) {
        ESP_LOGE(TAG, "英語の辞書か G2P の形が違う");
        return false;
    }
    float *work = (float *)heap_caps_aligned_alloc(16, sizeof(float) * EN_FRONT_WORK_FLOATS, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!work) { ESP_LOGE(TAG, "G2P の作業領域を PSRAM に確保できない"); return false; }
    en_front_set_work(work);
    ESP_LOGI(TAG, "英語の前処理 OK: 辞書 %" PRIu32 " 語", s_dict.n_words);
    s_ok = true;
    return true;
}

int nonki_en_to_ids(const char *text, size_t n, int32_t *ids, int32_t cap, int32_t *n_ids, int *n_g2p) {
    if (!s_ok) return EN_FRONT_ERR_ARG;
    return (int)en_text_to_ids(&s_dict, &s_g2p, text, n, ids, cap, n_ids, n_g2p);
}
