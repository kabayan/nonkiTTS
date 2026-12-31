# ファーム本体は ../../../main のもの（コピーしない）。差し替えるのは音声出力と画面だけ。
#   nonki_audio_m5.cpp … nonki_audio.h の M5.Speaker 実装（nonki_i2s.c の代わり）
#   nonki_ui_m5.cpp    … nonki_ui.h の M5GFX 実装（nonki_ui_null.c の代わり）
#   nonki_model_rodata.c … 重みは .rodata（nonki_model.c の代わり）
#
# ⚠️ `driver`（傘）は要らない。コンソールが使うのは usb_serial_jtag と uart だけ。
#    傘を書くと全 esp_driver_* が IRAM を食う。
get_filename_component(NONKI_MAIN "${CMAKE_CURRENT_LIST_DIR}/../../../main" ABSOLUTE)

option(NONKI_ATOMS3R_NONKI_CYCLE "Cycle three Japanese messages on AtomS3R BtnA" OFF)

# --- K-7（漢字）: 辞書リーダと端末側 G2P の呼び出し口 ------------------------
# ⚠️ **../../../main のものをそのまま使う**（DevKit と同じ .c）。ここでコピーを
#    作ると「どちらが動いているか」が分からなくなる。
# ⚠️ `esp_partition` は nonki_dict.c がパーティションを**探す**のに要る。
#    実際の貼り付けは esp_mmu_map（component `esp_mm`）で、こちらは
#    CONFIG_SPI_FLASH_ROM_IMPL=y でも 128 ページ制限に当たらない。
set(NONKI_MAIN_K "")
# --- DLS-205: hout を 2 コアで割る（既定は無効。idf.py -DNONKI_DUALCORE=1）
# ⚠️ **../../../main のものをそのまま使う**（DevKit と同じ nonki_dualcore.c）。
if(NONKI_DUALCORE)
    list(APPEND NONKI_MAIN_K "${NONKI_MAIN}/nonki_dualcore.c")
endif()
set(NONKI_REQ_K "")
if(NONKI_KANJI)
    list(APPEND NONKI_MAIN_K "${NONKI_MAIN}/nonki_dict.c" "${NONKI_MAIN}/nonki_kanji.c")
    set(NONKI_REQ_K esp_partition esp_mm)
endif()

# --- 声の高さの整形（V4）の NVS 保存（-DNONKI_F0_V1_* を渡したときだけ。下の「声の高さの整形」節）------------
# ⚠️ **REQUIRES は NONKI_REQ_K 経由で渡す**（`if()` の中に REQUIRES を書くと届かない）。渡さなければ何も入らない。
if(DEFINED NONKI_F0_V1_K OR DEFINED NONKI_F0_V1_CENTER_HZ)
    list(APPEND NONKI_MAIN_K "${NONKI_MAIN}/nonki_f0store.c")
    list(APPEND NONKI_REQ_K nvs_flash)
endif()

# 声を model 区画から読む（アプリは全部の声で共通）。渡さなければ重みは .rodata に埋め込む
if(NONKI_MODEL_PARTITION)
    set(NONKI_MODEL_SRC "${NONKI_MAIN}/nonki_model_part.c")
else()
    set(NONKI_MODEL_SRC "${NONKI_MAIN}/nonki_model_rodata.c")
endif()
# 英語の声（重みの語彙 85）
if(NONKI_ENGLISH)
    list(APPEND NONKI_MAIN_K "${NONKI_MAIN}/nonki_en.c" "${NONKI_MAIN}/../../csrc/en_front.c")
endif()

idf_component_register(
    SRCS "${NONKI_MAIN}/main.c"
         "${NONKI_MAIN}/nonki_ble.c"
         "${NONKI_MAIN}/nonki_flush.c"
         "${NONKI_MAIN}/nonki_console.c"
         "${NONKI_MAIN}/nonki_pcm.c"
         "${NONKI_MODEL_SRC}"
         "nonki_audio_m5.cpp"
         "nonki_ui_m5.cpp"
         ${NONKI_MAIN_K}
    INCLUDE_DIRS "." "${NONKI_MAIN}"
    # ⚠️ `mbedtls` は**測定専用**（残タスク 8 の SHA-256）。
    #    ⚠️ **`if()` で条件つきにすると届かない** — IDF の早期展開で
    #    `NONKI_REQ_K` に足しても REQUIRES に反映されなかった（実際に踏んだ）。
    #    コードは `#if NONKI_DICT_INTEGRITY_PROBE` で囲ってあるので、
    #    **既定ビルドには 1 行も入らない**（リンクもされない）。
    REQUIRES nonkitts_core bt nvs_flash esp_timer esp_driver_usb_serial_jtag esp_driver_uart
             esp_driver_gpio mbedtls ${NONKI_REQ_K}
)

if(NONKI_ATOMS3R_NONKI_CYCLE)
    if(NOT NONKI_KANJI)
        message(FATAL_ERROR "NONKI_ATOMS3R_NONKI_CYCLE requires NONKI_KANJI=1")
    endif()
    if(NONKI_BOOT_SPEAK)
        message(FATAL_ERROR "NONKI_ATOMS3R_NONKI_CYCLE requires NONKI_BOOT_SPEAK=0")
    endif()
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ATOMS3R_NONKI_CYCLE=1)
    message(STATUS "nonkiTTS: AtomS3R BtnA cycles three nonki messages")
    # 3 文の差し替え（既定は nonki の 3 文）。-DNONKI_MESSAGES_HEADER=<nonki_messages.h のあるディレクトリ（絶対パス）>
    if(NONKI_MESSAGES_HEADER)
        if(NOT EXISTS "${NONKI_MESSAGES_HEADER}/nonki_messages.h")
            message(FATAL_ERROR "nonki_messages.h not found in ${NONKI_MESSAGES_HEADER}")
        endif()
        target_include_directories(${COMPONENT_LIB} PRIVATE "${NONKI_MESSAGES_HEADER}")
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_MESSAGES_CUSTOM=1)
        message(STATUS "nonkiTTS: BtnA の 3 文を差し替え（${NONKI_MESSAGES_HEADER}/nonki_messages.h）")
    endif()
endif()

# ⚠️ **コア component と同じ条件で main 側にも渡す。** main.c の
#    「漢字モードのプロンプト」と nonki_kanji.c がこれを見る。片方だけだと
#    プロンプトが出ない / 取り込んだ Open JTalk が `#error CHARSET` で落ちる。
if(NONKI_KANJI)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_KANJI=1 CHARSET_UTF_8)
endif()

if(NONKI_ENGLISH)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ENGLISH=1 EN_FRONT_WORK_EXTERN=1)
endif()

include("${CMAKE_CURRENT_LIST_DIR}/../../../cmake/nonki_model_rodata.cmake")
if(NOT NONKI_MODEL_PARTITION)
    nonki_model_rodata_header(${COMPONENT_LIB} "${NONKI_MODEL_BLOB}"
                             "${CMAKE_CURRENT_LIST_DIR}/../../../../scripts/blob_to_header.py")
endif()

# --- 2 話者版（DLS-246）: 2 本目の blob を別シンボルで .rodata に入れる -------------
#   -DNONKI_MODEL_BLOB2=<絶対パス> を渡したときだけ有効。**既定のビルドは変わらない。**
#   1 本目（NONKI_MODEL_BLOB）= female1、2 本目 = man1。巡回は female1 ① → man1 ① → …
#   ⚠️ 相対パスは esp32/boards/m5unified から解決される。絶対パスで渡すこと。
if(NONKI_MODEL_BLOB2)
    if(NOT NONKI_ATOMS3R_NONKI_CYCLE)
        message(FATAL_ERROR "NONKI_MODEL_BLOB2 requires NONKI_ATOMS3R_NONKI_CYCLE=ON")
    endif()
    get_filename_component(NONKI_MODEL_BLOB2 "${NONKI_MODEL_BLOB2}" ABSOLUTE)
    nonki_model_rodata_header2(${COMPONENT_LIB} "${NONKI_MODEL_BLOB2}"
                              "${CMAKE_CURRENT_LIST_DIR}/../../../../scripts/blob_to_header.py")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ATOMS3R_TWO_VOICES=1)
endif()

# ⚠️ **コア component と同じ条件で main 側にも渡す。** main.c の
#    「fp32 blob なのに W8A8 有効」ガードがこれを見る。片方だけ定義すると
#    ガードが黙って消えて、効いていないのに気づけない構成に戻る。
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
if(NONKI_BOOT_SPEAK)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_BOOT_SPEAK=1)
    message(STATUS "nonkiTTS: 起動時に 1 文喋る（画面に出す文と同じ。突き合わせ用）")
endif()
if(NONKI_BUFFERED)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_BUFFERED=1)
    message(STATUS "nonkiTTS: 再生 = 貯めてから鳴らす（途切れない。待ちは合成時間）")
endif()
if(NONKI_PROFILE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_PROFILE=1)
endif()

# ⚠️ **測定専用**（残タスク 8 の材料）。既定は 0 で出荷物には入らない。
# ⚠️ **`esp32/main/CMakeLists.txt` と 2 か所ある** — M5 構成はこの板独自の main を使う。
#    片方だけ足すと**フラグが黙って無視される**（実際に踏んだ）。
if(NONKI_DICT_INTEGRITY_PROBE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_DICT_INTEGRITY_PROBE=1)
endif()

# --- ESP32（Core2 / Basic）は arena をヒープ（PSRAM）から取る --------------------
# ⚠️ dram0_0_seg が S3 より小さく、静的 208 KB が **65,368 B 溢れる**（Core2 で実測。
#    M5Unified + M5GFX 込み）。PSRAM の arena は遅い（未測定）。この板は「喋る」確認まで。
#
# ⚠️ **S3 でも `-DNONKI_ARENA_HEAP=1` で明示的に選べる。**
#    以前はこの分岐が `IDF_TARGET=esp32` だけを見ていたので、S3 で渡しても
#    **黙って無視された**（`esp32/main/CMakeLists.txt` の側は honor していたので、
#    板によって同じフラグの効き方が違う = いちばん気づけない壊れ方）。
#    内部 DRAM を arena ぶん（漢字構成で 139,264 B）空けたい統合先（他のアプリと同居する板）向け。
#    ⚠️ **180,224 B と書いてあったのは v1.1.0 の値**（M-140 / M-142 / M-144 / M-145 で下がった）。
# --- arena の大きさを外から詰める（-DNONKI_ARENA_BYTES=<B>）---------------------
# ⚠️ 下限は main.c のコメントを読むこと。足りないと実行時に NONKI_ERR_ARENA。
if(NONKI_ARENA_BYTES)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ARENA_BYTES=${NONKI_ARENA_BYTES})
    message(STATUS "nonkiTTS: arena を ${NONKI_ARENA_BYTES} B に上書き")
endif()

idf_build_get_property(_nonki_target IDF_TARGET)
if(NONKI_ARENA_HEAP)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ARENA_HEAP=1)
    message(STATUS "nonkiTTS: -DNONKI_ARENA_HEAP=1 → arena はヒープ（PSRAM 優先）")
elseif(_nonki_target STREQUAL "esp32")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_ARENA_HEAP=1)
    message(STATUS "nonkiTTS: IDF_TARGET=esp32 → arena はヒープ（PSRAM 優先）。速度の測定には使わない")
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

# --- AtomS3R + Atomic Voice Base（ES8311）で鳴らす ----------------------------------
#
#     idf.py ... -DNONKI_M5_ATOMIC_ECHO=1 build
#
# M5Unified の `cfg.external_speaker.atomic_echo = true`（M5Unified 0.2.25 の M5Unified.inl:2903-2948）。
# ⚠️ **ビルドオプションにした理由**: (1) `M5.getBoard()` は `M5.begin()` の後でないと分からず、
#    atomic_echo は begin の cfg に要る。(2) Voice Base の有無は実行時に判別できない
#    （付いていない AtomS3R も board_M5AtomS3R と報告される）。(3) 既定 0 なので CoreS3 / Core2 の
#    ビルドは 1 バイトも変わらない（M5Unified は AtomS3 系の case の中でしか atomic_echo を見ない）。
# ⚠️ **nonki_audio_m5.cpp のコンパイルに効く**。コア component ではなく main 側にだけ渡す。
if(NONKI_M5_ATOMIC_ECHO)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_M5_ATOMIC_ECHO=1)
    message(STATUS "nonkiTTS: M5Unified の external_speaker.atomic_echo を有効（AtomS3R + Atomic Voice Base）")
endif()

# --- DLS-205: hout を 2 コアで割る -----------------------------------------------------
#
#     idf.py ... -DNONKI_DUALCORE=1 build
#
# 合成タスクをコア 0、作業タスク（nonki_hout）をコア 1 に固定する（esp32/main/nonki_dualcore.c）。
# ⚠️ **esp32/main/CMakeLists.txt と 2 か所ある**（この板独自の main を使うため）。
# ⚠️ M5Unified の Speaker タスクとの関係は esp32/boards/m5unified/README.md の「2 コア」節。
if(NONKI_DUALCORE)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_DUALCORE=1)
    message(STATUS "nonkiTTS: hout を 2 コアで計算する（NONKI_DUALCORE=1。コア 0 + コア 1）")
endif()

# --- 重み blob を起動時に PSRAM へ写して読む（既定は無効 = flash の .rodata を直接読む）-------
#
#     idf.py ... -DNONKI_MODEL_PSRAM=1 build
#
# hout（788 KB）が flash の読み出しで律速していたため（nonki_model_rodata.c の注記）。PSRAM を blob 1 本ぶん使う。
#     idf.py ... -DNONKI_MODEL_PSRAM=1 -DNONKI_MODEL_PSRAM_FROM=decoder.hout.weight build   # hout から末尾だけ
#     idf.py ... -DNONKI_MODEL_PSRAM=1 -DNONKI_MODEL_PSRAM_SWAP=1 build   # 2 話者で写しを 1 本だけ持つ
if(NONKI_MODEL_PSRAM)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_MODEL_PSRAM=1)
    message(STATUS "nonkiTTS: 重み blob を PSRAM に写して読む（NONKI_MODEL_PSRAM=1）")
    if(NONKI_MODEL_PSRAM_FROM)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_MODEL_PSRAM_FROM="${NONKI_MODEL_PSRAM_FROM}")
        message(STATUS "nonkiTTS: PSRAM に写すのは ${NONKI_MODEL_PSRAM_FROM} から blob の末尾まで")
    endif()
    if(NONKI_MODEL_PSRAM_SWAP)
        target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_MODEL_PSRAM_SWAP=1)
        message(STATUS "nonkiTTS: PSRAM の写しは 1 本。声が替わるたびに写し直す（NONKI_MODEL_PSRAM_SWAP=1）")
    endif()
endif()

# --- スピーカー音量（0-255。既定 128 は nonki_audio_m5.cpp の #ifndef）--------------------
#
#     idf.py ... -DNONKI_SPK_VOLUME=64 build
#
# ⚠️ 定義したときだけ渡す。PCM の checksum には影響しない（M5.Speaker.setVolume で出力側が決まる）。
if(DEFINED NONKI_SPK_VOLUME)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_SPK_VOLUME=${NONKI_SPK_VOLUME})
    message(STATUS "nonkiTTS: スピーカー音量 ${NONKI_SPK_VOLUME}（既定 128）")
endif()

# --- GD の焼き込み版（DLS-249）------------------------------------------------------
#
#     idf.py ... -DNONKI_BAKED_BF=1 -DNONKI_BAKED_BF_HEADER=<nonki_baked_bf.h のあるディレクトリ（絶対パス）> build
#
# 決まった文の音素ごとの 48 次元ベクトルを .rodata に埋め込み、ids が完全一致した文にだけ渡す（main.c の baked_lookup）。
# ヘッダは scripts/gd_bake_fixture.py が作る。既定は無効で、コードもデータも入らない。
# 2 話者版（NONKI_MODEL_BLOB2）とは併用できる（bf は GD を持つ 1 本目にだけ渡す。2 本目は GD 無しの blob）。⚠️ 1 本目は GD の blob（acoustic.g.*）でないと意味が無い。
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
# 2 話者版の man1 用の表（filler_make.py --speaker man1 が nonki_filler_pcm2.h を作る）。NONKI_FILLER_HEADER と 2 話者版が前提。
if(NONKI_FILLER2_HEADER)
    if(NOT NONKI_FILLER_HEADER OR NOT NONKI_MODEL_BLOB2)
        message(FATAL_ERROR "NONKI_FILLER2_HEADER requires NONKI_FILLER_HEADER and NONKI_MODEL_BLOB2")
    endif()
    if(NOT EXISTS "${NONKI_FILLER2_HEADER}/nonki_filler_pcm2.h")
        message(FATAL_ERROR "nonki_filler_pcm2.h not found in ${NONKI_FILLER2_HEADER}")
    endif()
    target_include_directories(${COMPONENT_LIB} PRIVATE "${NONKI_FILLER2_HEADER}")
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_FILLER2=1)
    message(STATUS "nonkiTTS: man1 用の発話前フィラー（${NONKI_FILLER2_HEADER}/nonki_filler_pcm2.h）")
endif()
if(DEFINED NONKI_FILLER)
    target_compile_definitions(${COMPONENT_LIB} PRIVATE NONKI_FILLER=${NONKI_FILLER})
    message(STATUS "nonkiTTS: ボタンの 3 文のフィラー NONKI_FILLER=${NONKI_FILLER}")
endif()

# --- 声の高さの整形（V4。C コアの nonki_stream_set_f0shape。倍音励起つきの G = -DNONKI_G_EXCITE=1 が前提）-------------
#
#     idf.py ... -DNONKI_F0_V1_K=1.5 -DNONKI_F0_V1_CENTER_HZ=402.6174 -DNONKI_F0_V1_LO_HZ=232.97919617 -DNONKI_F0_V1_HI_HZ=661.40134277 \
#                [-DNONKI_F0_V2_K=2.0 -DNONKI_F0_V2_CENTER_HZ=186.97574 -DNONKI_F0_V2_LO_HZ=125.46680695 -DNONKI_F0_V2_HI_HZ=304.51810974] \
#                [-DNONKI_F0_TAU_MS=75] build
#
# V1 = 1 本目の声（NONKI_MODEL_BLOB）/ V2 = 2 本目の声（NONKI_MODEL_BLOB2。2 声ファームでは必須）。k はビルド時の初期値で、
# シリアルの `@f0 <声> <k>` で実行中に変え、NVS（nonki_f0store.c）に保存する。起動ログに声ごとの k・中心・範囲を出す。
# 有声区間の雑音比（励起つきの G を学習したときの spec.gExcite.noise）は声ごとに `-DNONKI_EXC_VNOISE_V1=0.3f [-DNONKI_EXC_VNOISE_V2=0.2f]`
# （C の float リテラルで渡す。渡さない声は C コアの既定 0.03f。main.c の vnoise_apply が発話ごとに nonki_stream_set_vnoise する）。
# 声の高さ（`###<話速><高さ>`。DLS-393）の声ごとの値: `-DNONKI_VOICE_F0SD_V1=0.3543f`（モーラ F0 予測の sd）と `-DNONKI_VOICE_GAIN_V1=1.12f`（出力の倍率）。V2 = 2 本目。渡さなければ高さは変えられず倍率 1.0（= 今の音）。
# 疑問文の文末の上がり（DLS-533〜537）: 倍音励起つきの G では既定で有効（+4 半音、文末 +7 dB）。声ごとに `-DNONKI_VOICE_QRISE_V1=…f`、止めるなら 0.0f。
# ⚠️ 4 つ（K / CENTER_HZ / LO_HZ / HI_HZ）は全部いっしょに渡すこと（main.c が #error で止める）。渡さなければ既定のビルドは変わらない。
# ⚠️ NVS は flash に書く。sdkconfig.defaults は「実行時に flash へ書かない」前提の設定なので、実機で確かめるまで安全と書かない。
foreach(_nonki_f0_var NONKI_F0_V1_K NONKI_F0_V1_CENTER_HZ NONKI_F0_V1_LO_HZ NONKI_F0_V1_HI_HZ
                     NONKI_F0_V2_K NONKI_F0_V2_CENTER_HZ NONKI_F0_V2_LO_HZ NONKI_F0_V2_HI_HZ NONKI_F0_TAU_MS
                     NONKI_EXC_VNOISE_V1 NONKI_EXC_VNOISE_V2
                     NONKI_VOICE_F0SD_V1 NONKI_VOICE_F0SD_V2 NONKI_VOICE_GAIN_V1 NONKI_VOICE_GAIN_V2
                     NONKI_VOICE_QRISE_V1 NONKI_VOICE_QRISE_V2 NONKI_VOICE_QBOOST_V1 NONKI_VOICE_QBOOST_V2)
    if(DEFINED ${_nonki_f0_var})
        target_compile_definitions(${COMPONENT_LIB} PRIVATE ${_nonki_f0_var}=${${_nonki_f0_var}})
    endif()
endforeach()
if(DEFINED NONKI_F0_V1_K OR DEFINED NONKI_F0_V1_CENTER_HZ)
    message(STATUS "nonkiTTS: 声の高さの整形（V4）。声1 k=${NONKI_F0_V1_K} 中心 ${NONKI_F0_V1_CENTER_HZ} Hz / 声2 k=${NONKI_F0_V2_K}（@f0 で変更・NVS 保存）")
endif()

target_link_options(${COMPONENT_LIB} INTERFACE "-Wl,-u,nonki_flush_keep")
