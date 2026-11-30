/* ESP32 向けの配置属性（T5-G2）。
 *
 * csrc/nonkitts_internal.h が `-DNONKI_PORT_HEADER='"nonki_port_esp32.h"'`（CMakeLists.txt が注入）
 * で include する。**コアは移植可能 C99 のまま**で、ESP-IDF に触るのはこのファイルだけ。
 *
 *   NONKI_HOT_DATA … 内部 DRAM（.dram1.*）。flash の .rodata だと重みのストリームと D-cache を争う。
 *                    今の使い先は erf 表 1,032 B（csrc/erf_table.h）だけ。
 *   NONKI_HOT_CODE … 内部 IRAM（.iram1.*）。**今は使っていない**（定義だけ）。
 *
 * ⚠️ 配置が変わるだけで値は変わらない（bit 同一。QEMU の checksum で確認）。
 * ⚠️ .map で確認すること: kNonkiErfV / kNonkiErfDh が `.dram1.N` に入っているか
 *    （build ディレクトリの nonkitts.map を kNonkiErf で grep する）。
 *    ⚠️ コメント内に `*` と `/` を続けて書かない（コメントが閉じる。1 回踏んだ）。 */
#ifndef NONKI_PORT_ESP32_H
#define NONKI_PORT_ESP32_H

#include "esp_attr.h"

#define NONKI_HOT_DATA DRAM_ATTR
#define NONKI_HOT_CODE IRAM_ATTR

#endif /* NONKI_PORT_ESP32_H */
