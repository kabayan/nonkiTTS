/* ROM の spi_flash_check_and_flush_cache は、MMU の表を物理ページの番号だけで引く（PSRAM の印 bit 15 と無効の印 bit 14 を見ない）。
 * フラッシュのページ 0（NVS）へ書くと、PSRAM のページ 0 を無効化し、まだ書き戻していない変更を捨てる。
 * esp_flash の書き込みと消去の後に呼ばれるこの関数だけを置き換え、フラッシュを指す有効な項だけを無効化する。
 * ROM の同名の関数は PROVIDE なので、ここの定義が優先される。キャッシュが止まっている間に呼ばれるので IRAM に置く。 */
#include "sdkconfig.h"
#if CONFIG_SPI_FLASH_ROM_IMPL && CONFIG_SPIRAM && CONFIG_IDF_TARGET_ESP32S3
#include <stdint.h>
#include "esp_attr.h"
#include "esp_err.h"
#include "hal/spi_flash_types.h"
#include "soc/ext_mem_defs.h"
#include "soc/soc.h"
extern int Cache_Invalidate_Addr(uint32_t addr, uint32_t size);
esp_err_t IRAM_ATTR memspi_host_flush_cache(spi_flash_host_inst_t *host, uint32_t addr, uint32_t size) {
    (void)host;
    if (!size) return ESP_OK;
    volatile const uint32_t *mmu = (volatile const uint32_t *)DR_REG_MMU_TABLE;
    const uint32_t first = addr >> 16, last = (addr + size - 1) >> 16;
    for (uint32_t i = 0; i < SOC_MMU_ENTRY_NUM; i++) {
        const uint32_t v = mmu[i], page = v & SOC_MMU_VALID_VAL_MASK;
        if ((v & (SOC_MMU_INVALID | SOC_MMU_ACCESS_SPIRAM)) || page < first || page > last) continue;
        Cache_Invalidate_Addr(0x3c000000u + (i << 16), 0x10000);
        Cache_Invalidate_Addr(0x42000000u + (i << 16), 0x10000);
    }
    return ESP_OK;
}
void nonki_flush_keep(void) {}
#endif
