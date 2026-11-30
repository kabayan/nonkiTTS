# ⚠️ **REQUIRES に存在しないコンポーネント名を書くと IDF はエラーで止まる。**
#    「どちらでも通るように両方書く」は効かない。
#
#    `driver` は v5.x を通してある傘コンポーネントで、v5.3 以降では
#    分割後の `esp_driver_i2s` などに依存する形で残っている（はず）。
#    したがって **`driver` 1 本にしてある**のが保守的。
#    ✅ **v5.5 でビルドが通ることを実測した**（2026-08-30）。
set(NONKI_MAIN_K "")
# --- DLS-205: hout を 2 コアで割る（既定は無効）。idf.py -DNONKI_DUALCORE=1 build
if(NONKI_DUALCORE)
    list(APPEND NONKI_MAIN_K "nonki_dualcore.c")
endif()
if(NONKI_KANJI)
    list(APPEND NONKI_MAIN_K "nonki_dict.c" "nonki_kanji.c")
endif()

# --- 重みの置き場（2 つ。nonki_model.h の nonki_model_open() の実装を切り替える）-------
#
#     idf.py -DNONKI_MODEL_RODATA=1 build
#
#   既定 0 … nonki_model.c        flash の `model` パーティションを esp_partition_mmap
#   1      … nonki_model_rodata.c  scripts/blob_to_header.py が ${NONKI_MODEL_BLOB} を
#                                 const uint8_t[]（aligned(16)）のヘッダにして .rodata に埋める
#
# ⚠️ **M5 構成（boards/m5unified）は 1 にしてある。**
#    ~~PSRAM を有効にした板は 1 にする（CONFIG_SPIRAM=y だと esp_partition_mmap が
#    ESP_ERR_NO_MEM で落ちる）~~ → **原因は PSRAM ではなかった**（M-90。esp32/README.md §1 で撤回）。
#    `CONFIG_SPI_FLASH_ROM_IMPL=y` の板では spi_flash_mmap が ROM 実装になり、
#    IDF が渡すプールが 128 ページ = 8 MB しか無いのが理由。重み 654,032 B はこの上限に
#    当たらないが、M5 側はパーティション表に `model` 行を持たないので .rodata に置く。
#    （辞書 13.7 MB = 211 ページの方は esp_mmu_map で貼っている。nonki_dict.c）
# ⚠️ 1 のとき app は blob ぶん（643,936 B）大きくなり、モデルだけの差し替えはできない。
if(NONKI_MODEL_RODATA)
    set(NONKI_MODEL_SRC "nonki_model_rodata.c")
else()
    set(NONKI_MODEL_SRC "nonki_model.c")
endif()

idf_component_register(
    SRCS "main.c" ${NONKI_MODEL_SRC} "nonki_i2s.c" "nonki_pcm.c" "nonki_ui_null.c"
         "nonki_console.c" ${NONKI_MAIN_K}
    INCLUDE_DIRS "."
    # ⚠️ `esp_mm` は nonki_dict.c の **もう一方の経路**（esp_mmu_map）のため。
    #    DevKit は CONFIG_SPI_FLASH_ROM_IMPL=n なので既定では esp_partition_mmap の
    #    ままだが、`-DNONKI_DICT_MMU=1` で切り替えられるようにここに置いておく
    #    （REQUIRES を書かないと include が見つからず、切り替えた瞬間に落ちる）。
    # ⚠️ `mbedtls` は**測定専用**（残タスク 8 の SHA-256）。常に並べてあるが、
    #    `NONKI_DICT_INTEGRITY_PROBE=0`（既定）ならコードが 1 行も入らないので
    #    リンクされない。⚠️ **M5 側は別の CMakeLists** で、そちらは条件つきにしてある。
    REQUIRES nonkitts_core driver esp_partition esp_mm esp_timer mbedtls
)

if(NONKI_MODEL_RODATA)
    # blob → ヘッダの生成は esp32/cmake/nonki_model_rodata.cmake（boards/ の main と共有）
    include("${CMAKE_CURRENT_LIST_DIR}/../cmake/nonki_model_rodata.cmake")
    nonki_model_rodata_header(${COMPONENT_LIB} "${NONKI_MODEL_BLOB}"
                             "${CMAKE_CURRENT_LIST_DIR}/../../scripts/blob_to_header.py")
endif()

# ⚠️ **コア component と同じ条件で main 側にも渡す。** main.c の
#    「漢字モードのプロンプト」がこれを見る。片方だけだとプロンプトが出ない。
if(NONKI_KANJI)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_KANJI=1 CHARSET_UTF_8)
endif()

# --- QEMU 用: I2S ペリフェラルへの書き込みだけを外す -------------------------
#
#     idf.py -DNONKI_QEMU=1 build
#
# ⚠️ **音は一切出ない。実機ではこれを付けないこと。**
# QEMU の esp32s3 マシンは I2S DMA を捌かないので `i2s_channel_write` が返らず、
# **プリロール完了後に停止する**（実測）。float→int16 変換は通したままなので、
# `nonki_pcm_checksum()` をホスト（esp32/host_stub）と突き合わせられる。
# ⚠️ **コア component と同じ条件で main 側にも渡す。** main.c の
#    「fp32 blob なのに W8A8 有効」ガードがこれを見る。片方だけ定義すると
#    ガードが黙って消えて、**効いていないのに気づけない**構成に戻る。
# ⚠️ D-048: ESP32-S3 では既定で有効（コア component の CMakeLists.txt が NONKI_ENABLE_PIE を立てる）。
# main 側は arena の見積り（W8A8 の scratch）に使うだけなので、同じ既定をここでも組む。
if(NOT DEFINED NONKI_ENABLE_PIE)
    idf_build_get_property(_nonki_main_target IDF_TARGET)
    if(_nonki_main_target STREQUAL "esp32s3")
        set(NONKI_ENABLE_PIE 1)
    endif()
endif()
if(NONKI_ENABLE_PIE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_INT8_ACT=1)
endif()

# ⚠️ **コア component と同じ条件で main 側にも渡す。** main.c の表の出力がこれを見る。
if(NONKI_PROFILE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_PROFILE=1)
endif()

# ⚠️ **測定専用**（残タスク 8 の材料）。13.7 MB の完全性検査に何 ms かかるかを
#    起動時に 3 通り（読むだけ / CRC32 / SHA-256）測って出す。
#    **既定は 0 で、出荷物には 1 バイトも入らない。**
if(NONKI_DICT_INTEGRITY_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_DICT_INTEGRITY_PROBE=1)
endif()

# --- arena をヒープ（PSRAM 優先）から取る ---------------------------------------
#
#     idf.py -DNONKI_ARENA_HEAP=1 build
#
# 既定は .bss に静的確保（208 KB。速度に直結するので内部 DRAM）。**ESP32（S3 でない）は
# dram0_0_seg が小さく静的 208 KB が入らない**（M5Stack Core2 で 65,368 B 溢れた）ので、
# その板では 1 にして PSRAM から取る。⚠️ PSRAM の arena は**遅い**（未測定）。速度の測定には使わない。
if(NONKI_ARENA_HEAP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ARENA_HEAP=1)
    message(STATUS "nonkiTTS: arena はヒープ（PSRAM 優先）。**速度の測定には使わない**")
endif()

# --- 再生方式（既定はストリーミング = xRT 測定用）------------------------------
#
#     idf.py -DNONKI_BUFFERED=1 build    1 発話ぶんを貯めてから鳴らす（途切れない。待ちは合成時間）
if(NONKI_BUFFERED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_BUFFERED=1)
    message(STATUS "nonkiTTS: 再生 = 貯めてから鳴らす（途切れない。xRT は測れる）")
endif()

# ⚠️ **I2S を切る。** QEMU では必須（I2S の実体が無い）だが、
#    **実機でも DAC の付いていない板で速度と checksum だけ測りたいことがある**
#    （例: CoreS3 に DevKit 構成の 8 MB ファームを焼いて Viterbi の速度を測る。M-105）。
#    そのため `-DNONKI_SKIP_I2S=1` で単独でも立てられるようにしてある。
#    ⚠️ **音は出ない。** 途切れ・音量・実サンプルレートは**この構成では測れない**。
if(NONKI_QEMU OR NONKI_SKIP_I2S)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_SKIP_I2S=1)
    if(NONKI_QEMU)
        message(STATUS "nonkiTTS: NONKI_SKIP_I2S=1（QEMU 用。**音は出ない**）")
    else()
        message(STATUS "nonkiTTS: NONKI_SKIP_I2S=1（明示。**実機でも音は出ない** — 速度と checksum 専用）")
    endif()
endif()

# --- 起動時に 1 文喋る（既定は喋らない）-------------------------------------
#
#     idf.py -DNONKI_BOOT_SPEAK=1 build
#
# 対話入力が入ったので、既定では起動時に喋らない（`かな>` に 1 行打てば同じ列になる。
# **bit 単位で同じ**ことは M-63 の T1 で確認済み）。
# ⚠️ **コンソールに触れない環境で測りたいとき**や、`idf.py qemu` をそのまま流して
#    checksum を突き合わせる回帰確認のためにフラグを残してある。
if(NONKI_BOOT_SPEAK)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_BOOT_SPEAK=1)
    message(STATUS "nonkiTTS: 起動時に 1 文喋る（突き合わせ用）")
endif()

# --- D-063: 辞書の SHA-256 を焼く ---------------------------------------------
# ⚠️ **`REQUIRES` を `if()` の中に書くと届かない**（IDF の早期展開。実際に踏んだ）。
#    `mbedtls` は上の REQUIRES 行に直接並べてある。
# ⚠️ 空文字なら nonki_dict.c は照合を飛ばす（辞書を渡さないビルドのため）。
if(NONKI_KANJI AND NONKI_DICT_BLOB_SHA256)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE
                               NONKI_DICT_SHA256="${NONKI_DICT_BLOB_SHA256}")
    message(STATUS "nonkiTTS: 起動時に辞書の SHA-256 を照合する（D-063）")
endif()

# --- DLS-205: hout を 2 コアで割る -------------------------------------------------
#
#     idf.py -DNONKI_DUALCORE=1 build
#
# 合成タスクをコア 0、作業タスクをコア 1 に固定し、hout の出力チャネルを半分ずつ計算する
# （main/nonki_dualcore.c）。⚠️ CONFIG_FREERTOS_UNICORE=y のビルドでは使えない。
# ⚠️ 速度は未測定（QEMU のサイクルは根拠にならない）。出力は 1 コアと bit 一致するはず
# （ホストでは csrc/oc_split_test.c が確認済み）。
if(NONKI_DUALCORE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_DUALCORE=1)
    message(STATUS "nonkiTTS: hout を 2 コアで計算する（NONKI_DUALCORE=1。コア 0 + コア 1）")
endif()

# --- GD の焼き込み版（DLS-249）------------------------------------------------------
#
#     idf.py ... -DNONKI_BAKED_BF=1 -DNONKI_BAKED_BF_HEADER=<nonki_baked_bf.h のあるディレクトリ（絶対パス）> build
#
# 決まった文の音素ごとの 48 次元ベクトルを .rodata に埋め込み、ids が完全一致した文にだけ渡す（main.c の baked_lookup）。
# ヘッダは scripts/gd_bake_fixture.py が作る。既定は無効で、コードもデータも入らない。
# ⚠️ **esp32/boards/m5unified/main/CMakeLists.txt と 2 か所ある**（この板独自の main を使うため）。
# ⚠️ GD の blob（acoustic.g.*）でないと意味が無い。
if(NONKI_BAKED_BF)
    if(NOT NONKI_BAKED_BF_HEADER)
        message(FATAL_ERROR "NONKI_BAKED_BF requires -DNONKI_BAKED_BF_HEADER=<dir containing nonki_baked_bf.h>")
    endif()
    if(NOT EXISTS "${NONKI_BAKED_BF_HEADER}/nonki_baked_bf.h")
        message(FATAL_ERROR "nonki_baked_bf.h not found in ${NONKI_BAKED_BF_HEADER}")
    endif()
    target_include_directories(${COMPONENT_LIB} PRIVATE "${NONKI_BAKED_BF_HEADER}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_BAKED_BF=1)
    message(STATUS "nonkiTTS: GD の焼き込み版（bf を ${NONKI_BAKED_BF_HEADER}/nonki_baked_bf.h から）")
endif()

# --- 発話前フィラー（DLS-249 の続き）--------------------------------------------------
#
#     idf.py ... -DNONKI_FILLER_HEADER=<nonki_filler_pcm.h のあるディレクトリ（絶対パス）> [-DNONKI_FILLER=0] build
#
# female1 の教師で作った 5 語（各 0.70 s の int16）を .rodata に埋め込み、発話の前に 1 つ鳴らす（main.c の filler_start）。
# ヘッダは scripts/filler_make.py が作る（生成物。リポジトリには入れない）。既定は無効で、コードもデータも入らない。
# NONKI_FILLER=0 はボタンの 3 文（と @next）だけ鳴らさない（シリアルの `@filler ` は使えるので、ヘッダは入ったまま）。
# ⚠️ 実際に先積みできるのは M5（M5.Speaker）だけ。DevKit（nonki_i2s.c）は対応せず、積めなかった旨をログに出して続ける。
if(NONKI_FILLER_HEADER)
    if(NOT EXISTS "${NONKI_FILLER_HEADER}/nonki_filler_pcm.h")
        message(FATAL_ERROR "nonki_filler_pcm.h not found in ${NONKI_FILLER_HEADER}")
    endif()
    target_include_directories(${COMPONENT_LIB} PRIVATE "${NONKI_FILLER_HEADER}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_FILLER=1)
    message(STATUS "nonkiTTS: 発話前フィラー（${NONKI_FILLER_HEADER}/nonki_filler_pcm.h）")
endif()
if(DEFINED NONKI_FILLER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_FILLER=${NONKI_FILLER})
    message(STATUS "nonkiTTS: ボタンの 3 文のフィラー NONKI_FILLER=${NONKI_FILLER}")
endif()
