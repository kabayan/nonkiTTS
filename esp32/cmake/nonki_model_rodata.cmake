# 重み blob → `const uint8_t[]` ヘッダ（.rodata 埋め込み）の生成。
#
# esp32/main/CMakeLists.txt と esp32/boards/*/main/CMakeLists.txt が共有する。
# **2 か所に同じ add_custom_command を書かない**ため（片方だけ直すとヘッダの形がずれる）。
#
#   nonki_model_rodata_header(<component lib> <blob の絶対パス> <blob_to_header.py の絶対パス>)
#
# ⚠️ **生成物はビルドディレクトリに置く。** 4 MB のテキストをソースに置かない。
# ⚠️ **blob を差し替えたら自動で作り直る**（DEPENDS に blob とスクリプト）。手作業に
#    すると、古いヘッダのまま焼いて「差し替えたのに変わらない」という気づけない事故になる。
# ⚠️ fp32 blob はスクリプトが dtype を見て**ビルド時に拒否する**（W8A8/PIE が効かないため）。
function(nonki_model_rodata_header TARGET BLOB SCRIPT)
    if(NOT EXISTS "${BLOB}")
        message(FATAL_ERROR "nonki_model_rodata_header: blob が無い: '${BLOB}'"
                            "（NONKI_MODEL_BLOB を project() より前に CACHE で決めること）")
    endif()
    set(_hdr "${CMAKE_CURRENT_BINARY_DIR}/nonki_model_blob.h")
    if(NOT DEFINED NONKI_PYTHON)
        set(NONKI_PYTHON uv run --no-project python)   # stdlib だけなので --no-project
    endif()
    add_custom_command(
        OUTPUT "${_hdr}"
        COMMAND ${NONKI_PYTHON} "${SCRIPT}" --blob "${BLOB}" --out "${_hdr}"
        DEPENDS "${BLOB}" "${SCRIPT}"
        COMMENT "nonkiTTS: ${BLOB} → nonki_model_blob.h (.rodata)"
        VERBATIM)
    add_custom_target(nonki_blob_header DEPENDS "${_hdr}")
    add_dependencies(${TARGET} nonki_blob_header)
    target_include_directories(${TARGET} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    target_compile_definitions(${TARGET} PRIVATE NONKI_MODEL_RODATA=1)
    message(STATUS "nonkiTTS: 重みは **.rodata 埋め込み**（${BLOB}）。model パーティションは焼かない")
endfunction()

# 2 本目の重み blob（DLS-246。AtomS3R の 2 話者版だけ）。
#
#   nonki_model_rodata_header2(<component lib> <blob の絶対パス> <blob_to_header.py の絶対パス>)
#
# ⚠️ 1 本目と別のシンボル（g_nonki_model_blob2）・別のマクロ接頭辞（NONKI_MODEL_BLOB2）・別のヘッダ
#    （nonki_model_blob2.h）にする。呼ばなければ 1 本目のビルドは 1 バイトも変わらない。
# ⚠️ include してよいのは nonki_model_rodata.c だけ（1 本目と同じ理由）。
function(nonki_model_rodata_header2 TARGET BLOB SCRIPT)
    if(NOT EXISTS "${BLOB}")
        message(FATAL_ERROR "nonki_model_rodata_header2: 2 本目の blob が無い: '${BLOB}'")
    endif()
    set(_hdr "${CMAKE_CURRENT_BINARY_DIR}/nonki_model_blob2.h")
    if(NOT DEFINED NONKI_PYTHON)
        set(NONKI_PYTHON uv run --no-project python)
    endif()
    add_custom_command(
        OUTPUT "${_hdr}"
        COMMAND ${NONKI_PYTHON} "${SCRIPT}" --blob "${BLOB}" --out "${_hdr}"
                --symbol g_nonki_model_blob2 --macro-prefix NONKI_MODEL_BLOB2
        DEPENDS "${BLOB}" "${SCRIPT}"
        COMMENT "nonkiTTS: ${BLOB} → nonki_model_blob2.h (.rodata, 2 本目)"
        VERBATIM)
    add_custom_target(nonki_blob2_header DEPENDS "${_hdr}")
    add_dependencies(${TARGET} nonki_blob2_header)
    target_compile_definitions(${TARGET} PRIVATE NONKI_MODEL_BLOB2_ENABLED=1)
    message(STATUS "nonkiTTS: 2 本目の重みも **.rodata 埋め込み**（${BLOB}）")
endfunction()
