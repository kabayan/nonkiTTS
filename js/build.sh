#!/usr/bin/env bash
# web-v5/nonki_web5.c と C99 コア・漢字経路を WebAssembly に落とす（v5 の声のデモ。DLS-409）。
#
#   source ~/emsdk/emsdk_env.sh && bash web-v5/build.sh
#
# 出るもの（web-v5/build/）:  nonki_web5.mjs / nonki_web5.wasm   （W8A8 の 1 本。声は実行時に切り替える）
# ⚠️ 出力先を dist にしない: dist は web_v5_bundle.py が許可リストどおりに組む（ここは中間物）。
# ⚠️ ENVIRONMENT は web,node（node は検査 check_web_v5.sh が出荷物そのものを回すため）。
set -eu

HERE="$(cd -- "$(dirname -- "$0")" && pwd)"
ROOT="$(cd -- "$HERE/.." && pwd)"
OUT="${OUT:-$HERE}"

EMCC="${EMCC:-emcc}"
if ! command -v "$EMCC" >/dev/null 2>&1 && [ ! -x "$EMCC" ]; then
    echo "emcc が見つからない: $EMCC" >&2
    echo "  例: source \$HOME/emsdk/emsdk_env.sh && bash web-v5/build.sh" >&2
    exit 1
fi
EMCC_WANT="${EMCC_WANT:-6.0.9}"
EMCC_VER="$("$EMCC" --version 2>/dev/null | head -1 | sed -n 's/.*replacement + linker emulating GNU ld) \([0-9][0-9.]*\).*/\1/p')"
if [ -z "$EMCC_VER" ]; then
    echo "⚠️ emcc の版を読み取れなかった" >&2
elif [ "$EMCC_VER" != "$EMCC_WANT" ]; then
    echo "⚠️ emcc $EMCC_VER で作る。実測は $EMCC_WANT で取った" >&2
else
    echo "emcc $EMCC_VER"
fi

# shellcheck source=v5_defs.sh
. "$HERE/v5_defs.sh"

SRC="
$HERE/nonki_web5.c
$ROOT/csrc/nonkitts.c
$ROOT/csrc/nonkitts_stream.c
$ROOT/csrc/nonkitts_int8.c
$ROOT/csrc/mora_f0.c
$ROOT/csrc/pred_feats.c
$ROOT/csrc/fft.c
$ROOT/csrc/g2p.c
$ROOT/csrc/jdict.c
$ROOT/csrc/accent.c
$ROOT/csrc/njd_rules.c
$ROOT/csrc/label_ids.c
$ROOT/csrc/en_front.c
$ROOT/csrc/nk_sing.c
$ROOT/esp32/main/nonki_kanji.c
$ROOT/esp32/main/nonki_pcm.c
"
for f in "$ROOT"/csrc/openjtalk/*.c; do SRC="$SRC $f"; done

# -std=c99 にしない（clock_gettime / strdup が隠れて Open JTalk がリンクできない）。-DCHARSET_UTF_8 が要る。
# -ffile-prefix-map: __FILE__（assert 等）に手元の絶対パス（リポジトリ名・ユーザー名）を焼き込まない（G-V6）
CFLAGS="-O2 -std=gnu17 -Wall -Wextra -msimd128 -DCHARSET_UTF_8 -ffile-prefix-map=$ROOT/=./"
INC="-I $ROOT/csrc -I $ROOT/csrc/openjtalk -I $ROOT/esp32/main"

# SharedArrayBuffer / -pthread は使えない（Pages は COOP/COEP を張れない）。FS は使わない。
LDFLAGS="
-sMODULARIZE=1
-sEXPORT_ES6=1
-sENVIRONMENT=web,node
-sFILESYSTEM=0
-sALLOW_MEMORY_GROWTH=1
-sEXPORTED_RUNTIME_METHODS=HEAPU8,HEAPF32,HEAP32,UTF8ToString,stringToUTF8,lengthBytesUTF8
-sSTACK_SIZE=4194304
"

mkdir -p "$OUT"
echo "--- nonki_web5 (W8A8 / v5) ---"
# shellcheck disable=SC2086
"$EMCC" $CFLAGS $V5_DEFS $INC $SRC $LDFLAGS -o "$OUT/nonki_web5.mjs"

echo
echo "--- 出来たもの（バイト）---"
for f in "$OUT"/nonki_web5.mjs "$OUT"/nonki_web5.wasm; do
    printf '%12d  %s\n' "$(wc -c < "$f")" "${f#"$ROOT"/}"
done
