/* nonkiTTS browser controls. Synthesis and I2C run on the TTS task. */
#include "nonki_ble.h"
#include <string.h>
#include <stdatomic.h>
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"

/* b7a60000-8e0d-4d87-a3b5-50ad1562c12f, characteristics 0001..0003 */
#define UUID_BYTES(kind) 0x2f,0xc1,0x62,0x15,0xad,0x50,0xb5,0xa3,0x87,0x4d,0x0d,0x8e,kind,0x00,0xa6,0xb7
static const ble_uuid128_t service_uuid = BLE_UUID128_INIT(UUID_BYTES(0));
static const ble_uuid128_t say_uuid = BLE_UUID128_INIT(UUID_BYTES(1));
static const ble_uuid128_t status_uuid = BLE_UUID128_INIT(UUID_BYTES(2));
static const ble_uuid128_t volume_uuid = BLE_UUID128_INIT(UUID_BYTES(3));
typedef struct { int volume; char text[127]; } command_t;
static QueueHandle_t commands;
static uint8_t address_type;
static uint16_t status_handle, volume_handle;
#ifndef NONKI_SPK_VOLUME
#define NONKI_SPK_VOLUME 128   /* nonki_audio.h の既定と同じ */
#endif
static atomic_uchar state, volume_now = NONKI_SPK_VOLUME;
static void advertise(void);

static int access_control(uint16_t conn, uint16_t attr, struct ble_gatt_access_ctxt *ctx, void *arg) {
    (void)conn; (void)attr;
    const int kind = (int)(intptr_t)arg;
    if (ctx->op == BLE_GATT_ACCESS_OP_READ_CHR) {
        if (kind == 2) {
            static const char *const names[] = {"ready", "queued", "speaking", "done", "error"};
            const char *name = names[atomic_load(&state)];
            return os_mbuf_append(ctx->om, name, strlen(name)) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
        }
        const uint8_t value = atomic_load(&volume_now);
        return os_mbuf_append(ctx->om, &value, 1) ? BLE_ATT_ERR_INSUFFICIENT_RES : 0;
    }
    const unsigned length = OS_MBUF_PKTLEN(ctx->om);
    command_t command = {.volume = -1};
    if (kind == 1) {
        if (!length || length > 126 || os_mbuf_copydata(ctx->om, 0, length, command.text))
            return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        if (memchr(command.text, 0, length)) return BLE_ATT_ERR_UNLIKELY;
        command.text[length] = 0;
    } else if (kind == 3) {
        uint8_t value;
        if (length != 1 || os_mbuf_copydata(ctx->om, 0, 1, &value)) return BLE_ATT_ERR_INVALID_ATTR_VALUE_LEN;
        command.volume = value;
    } else return BLE_ATT_ERR_WRITE_NOT_PERMITTED;
    if (!commands || xQueueSend(commands, &command, 0) != pdTRUE) return BLE_ATT_ERR_INSUFFICIENT_RES;
    atomic_store(&state, 1);
    ble_gatts_chr_updated(status_handle);
    return 0;
}

static const struct ble_gatt_svc_def services[] = {
    {.type = BLE_GATT_SVC_TYPE_PRIMARY, .uuid = &service_uuid.u,
     .characteristics = (struct ble_gatt_chr_def[]) {
         {.uuid=&say_uuid.u, .access_cb=access_control, .arg=(void *)1, .flags=BLE_GATT_CHR_F_WRITE},
         {.uuid=&status_uuid.u, .access_cb=access_control, .arg=(void *)2, .val_handle=&status_handle,
          .flags=BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_NOTIFY},
         {.uuid=&volume_uuid.u, .access_cb=access_control, .arg=(void *)3, .val_handle=&volume_handle,
          .flags=BLE_GATT_CHR_F_READ | BLE_GATT_CHR_F_WRITE | BLE_GATT_CHR_F_NOTIFY},
         {0}
     }},
    {0}
};

static int gap_event(struct ble_gap_event *event, void *arg) {
    (void)arg;
    if ((event->type == BLE_GAP_EVENT_CONNECT && event->connect.status) ||
        event->type == BLE_GAP_EVENT_DISCONNECT || event->type == BLE_GAP_EVENT_ADV_COMPLETE) advertise();
    return 0;
}
static void advertise(void) {
    struct ble_hs_adv_fields fields = {0};
    const char *name = "nonkitts-v5";
    fields.flags = BLE_HS_ADV_F_DISC_GEN | BLE_HS_ADV_F_BREDR_UNSUP;

    fields.uuids128 = (ble_uuid128_t *)&service_uuid; fields.num_uuids128 = 1; fields.uuids128_is_complete = 1;
    int rc = ble_gap_adv_set_fields(&fields);
    struct ble_hs_adv_fields response = {0};
    response.name = (const uint8_t *)name; response.name_len = strlen(name); response.name_is_complete = 1;
    if (!rc) rc = ble_gap_adv_rsp_set_fields(&response);
    struct ble_gap_adv_params params = {.conn_mode=BLE_GAP_CONN_MODE_UND, .disc_mode=BLE_GAP_DISC_MODE_GEN};
    if (!rc) rc = ble_gap_adv_start(address_type, NULL, BLE_HS_FOREVER, &params, gap_event, NULL);
    ESP_LOGI("nonki_ble", "advertising rc=%d", rc);
}
static void synced(void) {
    if (!ble_hs_id_infer_auto(0, &address_type)) advertise();
}
static void host_task(void *arg) {
    (void)arg; nimble_port_run(); nimble_port_freertos_deinit();
}
bool nonki_ble_start(void) {
    commands = xQueueCreate(2, sizeof(command_t));
    if (!commands || nvs_flash_init() != ESP_OK || nimble_port_init() != ESP_OK) return false;
    ble_svc_gap_init(); ble_svc_gatt_init();
    if (ble_svc_gap_device_name_set("nonkitts-v5") || ble_gatts_count_cfg(services) || ble_gatts_add_svcs(services)) return false;
    ble_hs_cfg.sync_cb = synced;
    nimble_port_freertos_init(host_task);
    return true;
}
bool nonki_ble_take(char *text, size_t capacity, int *volume) {
    command_t command;
    if (!commands || capacity < sizeof(command.text) || xQueueReceive(commands, &command, 0) != pdTRUE) return false;
    memcpy(text, command.text, sizeof(command.text)); *volume = command.volume;
    return true;
}
void nonki_ble_speaking(void) { atomic_store(&state, 2); ble_gatts_chr_updated(status_handle); }
void nonki_ble_complete(bool ok) { atomic_store(&state, ok ? 3 : 4); ble_gatts_chr_updated(status_handle); }
void nonki_ble_volume_applied(unsigned volume) {
    atomic_store(&volume_now, (uint8_t)volume); ble_gatts_chr_updated(volume_handle); nonki_ble_complete(true);
}
